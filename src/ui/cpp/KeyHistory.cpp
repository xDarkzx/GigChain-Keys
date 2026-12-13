#include "KeyHistory.h"

#include "DocumentController.h"

#include "gigchain/core/Chords.h"
#include "gigchain/core/Limits.h"
#include "gigchain/engine/IEngine.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSettings>
#include <QStandardPaths>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <exception>
#include <map>
#include <ranges>
#include <utility>

Q_DECLARE_LOGGING_CATEGORY(lcUi)

using namespace Qt::StringLiterals;

namespace gigchain::ui {
namespace {

const QString kRecordKey = u"History/record"_s;
const QString kKeepDaysKey = u"History/keepDays"_s;
const QString kKeys = u"keys"_s;
const QString kLog = u"log"_s;
constexpr int kPlayChannel = 1;
constexpr int kSustain = 64;
constexpr int64_t kNsPerMs = 1'000'000;
constexpr double kLowestTempo = 20.0;
constexpr int64_t kLongestDayMs = int64_t{24} * 3600 * 1000; // (no phrase is longer)

QString dayOf(qint64 ms)
{
    return QDateTime::fromMSecsSinceEpoch(ms).date().toString(Qt::ISODate); // (the player's own day)
}

// A day as kept ("2026-12-11"), and nothing else: never a path.
bool isDay(const QString& day)
{
    return day.size() == 10 && QDate::fromString(day, Qt::ISODate).isValid();
}

bool isPress(engine::PlayedKey::Kind kind)
{
    return kind == engine::PlayedKey::Down || kind == engine::PlayedKey::PedalDown;
}

// A MIDI file's variable-length number.
void appendVarLength(QByteArray& out, uint32_t value)
{
    std::array<uint8_t, 5> bytes{};
    std::size_t count = 0;
    bytes.at(count++) = static_cast<uint8_t>(value & 0x7F);
    while ((value >>= 7) != 0) bytes.at(count++) = static_cast<uint8_t>((value & 0x7F) | 0x80);
    while (count > 0) out.append(static_cast<char>(bytes.at(--count)));
}

void appendBigEndian(QByteArray& out, uint32_t value, int bytes)
{
    for (int shift = (bytes - 1) * 8; shift >= 0; shift -= 8) out.append(static_cast<char>((value >> shift) & 0xFF));
}

} // namespace

KeyHistory::KeyHistory(engine::IEngine& engine, DocumentController& document, QSettings& settings, QString folder,
                       Clocks clocks, QObject* parent)
    : QObject(parent), m_engine(engine), m_document(document), m_settings(settings), m_folder(std::move(folder)),
      m_clocks(std::move(clocks))
{
    if (!m_clocks.steadyNs) {
        m_clocks.steadyNs = [] {
            return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
        };
    }
    if (!m_clocks.wallMs) m_clocks.wallMs = [] { return QDateTime::currentMSecsSinceEpoch(); };
    m_recording = m_settings.value(kRecordKey, true).toBool();
    m_keepDays = std::clamp(m_settings.value(kKeepDaysKey, kDefaultKeepDays).toInt(), 0, 3650);
    if (!QDir().mkpath(m_folder)) fail(tr("The history folder could not be made: %1").arg(QDir::toNativeSeparators(m_folder)));
    prune();
    m_playTimer.setSingleShot(true);
    m_playTimer.setTimerType(Qt::PreciseTimer);
    connect(&m_playTimer, &QTimer::timeout, this, &KeyHistory::playNext);
    // The gig log: the songs and sounds switched to, and the warnings and errors shown.
    connect(&m_document, &DocumentController::currentChanged, this, &KeyHistory::logSwitch);
    connect(m_document.notifications(), &Notifications::posted, this, [this](const QString& message, Notifications::Level level) {
        if (level != Notifications::Info) logEvent(message, level);
    });
}

KeyHistory::~KeyHistory()
{
    // The app is quitting: what was being played is kept. A destructor must
    // not throw (the app would be ended on the spot): a failure is logged.
    try {
        stopPlayBack();
        endPhrase();
    } catch (const std::exception& e) {
        qCWarning(lcUi).noquote() << "History: the last phrase could not be kept on quitting:" << e.what();
    } catch (...) {
        qCWarning(lcUi).noquote() << "History: the last phrase could not be kept on quitting (unknown error)";
    }
}

void KeyHistory::setRecording(bool on)
{
    if (on == m_recording) return;
    if (!on) endPhrase(); // (what was played so far is kept)
    m_recording = on;
    m_settings.setValue(kRecordKey, on);
    qCInfo(lcUi) << "History:" << (on ? "keeping what is played" : "keeping nothing played");
    emit settingsChanged();
}

void KeyHistory::setKeepDays(int count)
{
    count = std::clamp(count, 0, 3650);
    if (count == m_keepDays) return;
    m_keepDays = count;
    m_settings.setValue(kKeepDaysKey, count);
    emit settingsChanged();
    prune();
    emit changed();
}

QStringList KeyHistory::days() const
{
    QStringList found;
    for (const QString& name : QDir(m_folder).entryList({u"*.jsonl"_s}, QDir::Files)) {
        const QString day = name.left(10);
        if (QDate::fromString(day, Qt::ISODate).isValid() && !found.contains(day)) found << day;
    }
    std::ranges::sort(found, std::greater<>());
    return found;
}

void KeyHistory::poll()
{
    consume(m_recording && !playing()); // (played along with a phrase played back, or not kept: none of it goes in)
    if (m_now && pauseEnds(m_clocks.steadyNs() - m_now->lastNs)) endPhraseAt(m_now->lastNs);
}

void KeyHistory::consume(bool keeping)
{
    using Kind = engine::PlayedKey::Kind;
    for (const engine::PlayedKey& key : m_engine.takePlayedKeys()) {
        // The pedal as it is, kept or not (a phrase starting with it down says so).
        const bool pedalWasDown = !m_pedalsDown.empty();
        if (key.kind == Kind::PedalDown) m_pedalsDown.insert(holderOf(key));
        if (key.kind == Kind::PedalUp) m_pedalsDown.erase(holderOf(key));
        if (!keeping) continue;
        // Taken late (the screen was busy): a pause between two of them still ends the phrase there.
        if (m_now && pauseEnds(key.timeNs - m_now->lastNs)) endPhraseAt(m_now->lastNs);
        take(key, pedalWasDown);
    }
}

bool KeyHistory::pauseEnds(int64_t quietNs) const
{
    if (!m_now) return false;
    const bool noKeyHeld = m_now->held.empty();
    // A pause ends it: no key held, the pedal up (or down, a longer pause: a
    // player who keeps it down all night still gets phrases); or a key whose let-go was lost.
    return (noKeyHeld && !m_now->pedal && quietNs >= kPhraseGapMs * kNsPerMs) || (noKeyHeld && quietNs >= kPedalGapMs * kNsPerMs) ||
           quietNs >= kStuckKeyMs * kNsPerMs;
}

uint32_t KeyHistory::holderOf(const engine::PlayedKey& played)
{
    return (static_cast<uint32_t>(played.source) << 4U) | (played.channel & 0x0FU);
}

qint64 KeyHistory::wallAt(int64_t steadyNs) const
{
    return m_clocks.wallMs() - ((m_clocks.steadyNs() - steadyNs) / kNsPerMs);
}

void KeyHistory::take(const engine::PlayedKey& played, bool pedalWasDown)
{
    using Kind = engine::PlayedKey::Kind;
    if (m_now && m_now->held.empty() && isPress(played.kind) && (played.timeNs - m_now->startNs) >= kLongestPhraseMs * kNsPerMs) {
        endPhraseAt(m_now->lastNs); // long enough: the next phrase starts here
    }
    if (!m_now) {
        if (!isPress(played.kind)) return; // let go of a key pressed before it was kept
        Recording started;
        started.phrase.startMs = wallAt(played.timeNs);
        started.phrase.song = m_document.currentSongName();
        started.phrase.sound = m_document.currentPatchName();
        // The song's tempo; none set: the tempo playing (the toolbar's).
        const double songTempo = m_document.songTempo();
        started.phrase.tempo = songTempo > 0.0 ? songTempo : m_engine.tempo();
        started.startNs = played.timeNs;
        started.lastNs = played.timeNs;
        if (played.kind == Kind::Down && pedalWasDown) { // (the pedal still down from before: down from the start)
            started.pedal = true;
            started.phrase.keys.push_back({.timeMs = 0, .kind = Kind::PedalDown, .note = kSustain, .velocity = 0});
        }
        m_now = std::move(started);
    }
    Recording& now = *m_now;
    const int64_t at = std::max<int64_t>(0, (played.timeNs - now.startNs) / kNsPerMs);
    now.lastNs = std::max(now.lastNs, played.timeNs);
    switch (played.kind) {
    case Kind::Down: {
        std::set<uint32_t>& holders = now.held[played.note];
        // Already sounding (held on another keyboard, or struck again): it sounds again from here.
        if (!holders.empty()) now.phrase.keys.push_back({.timeMs = at, .kind = Kind::Up, .note = played.note, .velocity = 0});
        holders.insert(holderOf(played));
        now.phrase.keys.push_back({.timeMs = at, .kind = Kind::Down, .note = played.note, .velocity = played.velocity});
        // The chord the keys held make now, as the top bar names it (once while it lasts).
        std::vector<int> keys;
        keys.reserve(now.held.size());
        for (const auto& [note, by] : now.held) keys.push_back(note);
        const QString chord = core::nameChord(keys);
        if (!chord.isEmpty() && (now.phrase.chords.isEmpty() || now.phrase.chords.constLast() != chord)) now.phrase.chords << chord;
        break;
    }
    case Kind::Up: {
        const auto sounding = now.held.find(played.note);
        if (sounding == now.held.end() || sounding->second.erase(holderOf(played)) == 0) return; // (pressed before this phrase)
        if (!sounding->second.empty()) return; // (still held on another keyboard: it sounds on)
        now.held.erase(sounding);
        now.phrase.keys.push_back({.timeMs = at, .kind = Kind::Up, .note = played.note, .velocity = 0});
        break;
    }
    case Kind::PedalDown:
    case Kind::PedalUp: {
        const bool down = !m_pedalsDown.empty(); // (any keyboard's: consume has followed this one)
        if (now.pedal == down) return;
        now.pedal = down;
        now.phrase.keys.push_back({.timeMs = at, .kind = down ? Kind::PedalDown : Kind::PedalUp, .note = kSustain, .velocity = 0});
        break;
    }
    }
    if (std::cmp_greater_equal(now.phrase.keys.size(), kMostKeys)) endPhraseAt(now.lastNs); // (played on and on: kept, the next goes on)
}

void KeyHistory::endPhrase()
{
    consume(m_recording && !playing()); // (what came in since the last poll: a release, the last notes)
    endPhraseAt(m_clocks.steadyNs());
}

void KeyHistory::endPhraseAt(int64_t closeNs)
{
    if (!m_now) return;
    Recording ended = std::move(*m_now);
    m_now.reset();
    // Still held (kept no longer, quitting, a let-go lost): let go at `closeNs`, its length kept.
    const int64_t end = std::max<int64_t>(0, (std::max(ended.lastNs, closeNs) - ended.startNs) / kNsPerMs);
    for (const auto& [note, by] : ended.held) ended.phrase.keys.push_back({.timeMs = end, .kind = engine::PlayedKey::Up, .note = note, .velocity = 0});
    if (ended.pedal) ended.phrase.keys.push_back({.timeMs = end, .kind = engine::PlayedKey::PedalUp, .note = kSustain, .velocity = 0});
    keep(ended.phrase);
}

void KeyHistory::keep(const Phrase& played)
{
    if (std::ranges::none_of(played.keys, [](const Key& k) { return k.kind == engine::PlayedKey::Down; })) return; // (the pedal alone)
    QJsonArray keys;
    for (const Key& key : played.keys) keys.append(QJsonArray{static_cast<qint64>(key.timeMs), static_cast<int>(key.kind), key.note, key.velocity});
    const QJsonObject line{{u"start"_s, played.startMs}, {u"song"_s, played.song}, {u"sound"_s, played.sound},
                           {u"tempo"_s, played.tempo}, {u"chords"_s, QJsonArray::fromStringList(played.chords)}, {u"keys"_s, keys}};
    if (append(fileOf(dayOf(played.startMs), kKeys), QJsonDocument(line).toJson(QJsonDocument::Compact))) emit changed();
}

void KeyHistory::logEvent(const QString& text, Notifications::Level level)
{
    if (!m_recording || text.isEmpty()) return;
    const qint64 now = m_clocks.wallMs();
    const QJsonObject line{{u"time"_s, now}, {u"text"_s, text}, {u"level"_s, static_cast<int>(level)}};
    if (append(fileOf(dayOf(now), kLog), QJsonDocument(line).toJson(QJsonDocument::Compact))) emit changed();
}

void KeyHistory::logSwitch()
{
    if (!m_document.hasPatch()) return;
    const QString song = m_document.currentSongName();
    const QString switched = song.isEmpty() ? tr("Sound: %1").arg(m_document.currentPatchName())
                                            : tr("Song: %1, sound: %2").arg(song, m_document.currentPatchName());
    if (switched == m_lastSwitch) return;
    m_lastSwitch = switched;
    logEvent(switched, Notifications::Info);
}

QString KeyHistory::fileOf(const QString& day, const QString& kind) const
{
    if (!isDay(day)) return {}; // (asked for something not a day: no file at all)
    return QDir(m_folder).filePath(u"%1.%2.jsonl"_s.arg(day, kind));
}

core::Result<void> KeyHistory::append(const QString& file, const QByteArray& line)
{
    QFile out(file);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Append) || out.write(line + '\n') != line.size() + 1 || !out.flush()) {
        const QString why = tr("The history could not be written to %1: %2").arg(QDir::toNativeSeparators(file), out.errorString());
        fail(why);
        return core::fail(core::ErrorCode::FileWriteFailed, why);
    }
    if (!m_problem.isEmpty()) {
        m_problem.clear();
        emit problemChanged();
    }
    return {};
}

void KeyHistory::fail(const QString& why)
{
    // (Never a notification: that would be logged here, and fail again.)
    qCWarning(lcUi).noquote() << "History:" << why;
    if (why == m_problem) return;
    m_problem = why;
    emit problemChanged();
}

core::Result<std::vector<KeyHistory::Kept>> KeyHistory::read(const QString& day)
{
    std::vector<Kept> kept;
    if (!isDay(day)) return kept; // (no day asked: nothing kept for it)
    QFile in(fileOf(day, kKeys));
    if (!in.exists()) return kept;
    if (!in.open(QIODevice::ReadOnly)) {
        const QString why = tr("The history of %1 could not be read: %2").arg(day, in.errorString());
        fail(why);
        return core::fail(core::ErrorCode::FileReadFailed, why);
    }
    int line = -1;
    int unreadable = 0;
    while (!in.atEnd()) {
        ++line;
        const QByteArray text = in.readLine().trimmed();
        if (text.isEmpty()) continue;
        const QJsonObject object = QJsonDocument::fromJson(text).object();
        if (object.isEmpty()) {
            ++unreadable;
            continue;
        }
        Phrase played;
        played.startMs = object.value(u"start"_s).toInteger();
        played.song = object.value(u"song"_s).toString();
        played.sound = object.value(u"sound"_s).toString();
        // (A file changed by hand: a tempo and times within sense, or the MIDI file and the drawing would not be.)
        const double tempo = object.value(u"tempo"_s).toDouble(120.0);
        played.tempo = std::isfinite(tempo) && tempo > 0 ? std::clamp(tempo, kLowestTempo, core::limits::kMaxTempo) : 120.0;
        for (const auto& chord : object.value(u"chords"_s).toArray()) played.chords << chord.toString();
        bool inOrder = true; // (kept in time order; out of order, a let-go would come before its press)
        for (const auto& value : object.value(u"keys"_s).toArray()) {
            const QJsonArray key = value.toArray();
            const int kind = key.at(1).toInt(-1);
            if (key.size() != 4 || kind < engine::PlayedKey::Down || kind > engine::PlayedKey::PedalUp) continue;
            const int64_t at = std::clamp<int64_t>(key.at(0).toInteger(), 0, kLongestDayMs);
            if (!played.keys.empty() && at < played.keys.back().timeMs) {
                inOrder = false;
                break;
            }
            played.keys.push_back({.timeMs = at, .kind = static_cast<engine::PlayedKey::Kind>(kind),
                                   .note = std::clamp(key.at(2).toInt(), 0, 127), .velocity = std::clamp(key.at(3).toInt(), 0, 127)});
        }
        if (!inOrder) { // (changed by hand, or damaged: never drawn, played or exported with lengths below nothing)
            ++unreadable;
            continue;
        }
        kept.push_back({.line = line, .phrase = std::move(played)});
    }
    if (unreadable > 0) {
        fail(tr("%n phrase(s) of %1 could not be read (the file was changed or cut short)", nullptr, unreadable).arg(day));
    }
    return kept;
}

core::Result<std::optional<KeyHistory::Phrase>> KeyHistory::phraseAt(const QString& day, int index)
{
    core::Result<std::vector<Kept>> kept = read(day);
    if (!kept) return tl::unexpected(kept.error());
    const auto found = std::ranges::find(*kept, index, &Kept::line);
    if (found == kept->end()) return std::optional<Phrase>();
    return std::optional<Phrase>(std::move(found->phrase));
}

QVariantList KeyHistory::phrases(const QString& day, const QString& search)
{
    QVariantList list;
    const core::Result<std::vector<Kept>> kept = read(day);
    if (!kept) return list; // (the problem is shown: History says it)
    for (const Kept& entry : std::views::reverse(*kept)) {
        const Phrase& played = entry.phrase;
        const QString chords = played.chords.join(u' ');
        if (!search.isEmpty() && !played.song.contains(search, Qt::CaseInsensitive) &&
            !played.sound.contains(search, Qt::CaseInsensitive) && !chords.contains(search, Qt::CaseInsensitive)) {
            continue;
        }
        const auto notes = std::ranges::count_if(played.keys, [](const Key& k) { return k.kind == engine::PlayedKey::Down; });
        const int64_t length = played.keys.empty() ? 0 : played.keys.back().timeMs;
        list << QVariantMap{{u"index"_s, entry.line},       {u"start"_s, played.startMs}, {u"song"_s, played.song},
                            {u"sound"_s, played.sound},     {u"tempo"_s, played.tempo},   {u"chords"_s, chords},
                            {u"notes"_s, static_cast<int>(notes)}, {u"seconds"_s, static_cast<double>(length) / 1000.0}};
    }
    return list;
}

QVariantMap KeyHistory::phrase(const QString& day, int index)
{
    const core::Result<std::optional<Phrase>> stored = phraseAt(day, index);
    if (!stored || !*stored) return {}; // (unreadable: the problem is shown; gone: nothing to draw)
    const std::optional<Phrase>& found = *stored;
    QVariantList notes;
    QVariantList pedals;
    std::map<int, Key> down; // each key held: its press
    int64_t pedalFrom = -1;
    int lowest = 127;
    int highest = 0;
    int64_t length = 0;
    for (const Key& key : found->keys) {
        length = std::max(length, key.timeMs);
        switch (key.kind) {
        case engine::PlayedKey::Down:
            down[key.note] = key;
            lowest = std::min(lowest, key.note);
            highest = std::max(highest, key.note);
            break;
        case engine::PlayedKey::Up:
            if (const auto pressed = down.find(key.note); pressed != down.end()) {
                notes << QVariantMap{{u"note"_s, key.note}, {u"velocity"_s, pressed->second.velocity},
                                     {u"start"_s, static_cast<double>(pressed->second.timeMs)},
                                     {u"length"_s, static_cast<double>(key.timeMs - pressed->second.timeMs)}};
                down.erase(pressed);
            }
            break;
        case engine::PlayedKey::PedalDown: pedalFrom = key.timeMs; break;
        case engine::PlayedKey::PedalUp:
            if (pedalFrom >= 0) pedals << QVariantMap{{u"start"_s, static_cast<double>(pedalFrom)}, {u"length"_s, static_cast<double>(key.timeMs - pedalFrom)}};
            pedalFrom = -1;
            break;
        }
    }
    if (lowest > highest) lowest = highest = 60; // (no key in it: a range to draw nothing in)
    return {{u"notes"_s, notes}, {u"pedals"_s, pedals}, {u"length"_s, static_cast<double>(length)},
            {u"lowest"_s, lowest}, {u"highest"_s, highest}, {u"chords"_s, found->chords}};
}

QVariantList KeyHistory::gigLog(const QString& day)
{
    QVariantList list;
    if (!isDay(day)) return list;
    QFile in(fileOf(day, kLog));
    if (!in.exists()) return list;
    if (!in.open(QIODevice::ReadOnly)) {
        fail(tr("The gig log of %1 could not be read: %2").arg(day, in.errorString()));
        return list;
    }
    while (!in.atEnd()) {
        const QJsonObject object = QJsonDocument::fromJson(in.readLine().trimmed()).object();
        if (object.isEmpty()) continue; // (a line cut short: the rest still shows)
        list.prepend(QVariantMap{{u"time"_s, object.value(u"time"_s).toInteger()}, {u"text"_s, object.value(u"text"_s).toString()},
                                 {u"level"_s, object.value(u"level"_s).toInt()}});
    }
    return list;
}

QByteArray KeyHistory::midiFile(const Phrase& played)
{
    constexpr int kTicksPerQuarter = 480;
    const double tempo = played.tempo > 0 && std::isfinite(played.tempo) ? played.tempo : 120.0;
    const auto ticksOf = [tempo](int64_t ms) {
        return static_cast<uint32_t>(std::llround(static_cast<double>(ms) * kTicksPerQuarter * tempo / 60000.0));
    };
    QByteArray track;
    // Its tempo, and its name (the song, the sound).
    appendVarLength(track, 0);
    track.append("\xFF\x51\x03", 3);
    appendBigEndian(track, static_cast<uint32_t>(std::llround(60'000'000.0 / tempo)), 3);
    const QByteArray name = QStringList{played.song, played.sound}.filter(QRegularExpression(u"\\S"_s)).join(u" - "_s).toUtf8().left(127);
    if (!name.isEmpty()) {
        appendVarLength(track, 0);
        track.append("\xFF\x03", 2);
        appendVarLength(track, static_cast<uint32_t>(name.size()));
        track.append(name);
    }
    uint32_t last = 0;
    for (const Key& key : played.keys) {
        const uint32_t at = std::max(last, ticksOf(key.timeMs));
        appendVarLength(track, at - last);
        last = at;
        switch (key.kind) {
        case engine::PlayedKey::Down:
            track.append(static_cast<char>(0x90));
            track.append(static_cast<char>(key.note));
            track.append(static_cast<char>(std::clamp(key.velocity, 1, 127)));
            break;
        case engine::PlayedKey::Up:
            track.append(static_cast<char>(0x80));
            track.append(static_cast<char>(key.note));
            track.append(static_cast<char>(64));
            break;
        case engine::PlayedKey::PedalDown:
        case engine::PlayedKey::PedalUp:
            track.append(static_cast<char>(0xB0));
            track.append(static_cast<char>(kSustain));
            track.append(static_cast<char>(key.kind == engine::PlayedKey::PedalDown ? 127 : 0));
            break;
        }
    }
    appendVarLength(track, 0);
    track.append("\xFF\x2F\x00", 3); // the end of the track

    QByteArray file("MThd", 4);
    appendBigEndian(file, 6, 4);
    appendBigEndian(file, 0, 2); // type 0: one track
    appendBigEndian(file, 1, 2);
    appendBigEndian(file, kTicksPerQuarter, 2);
    file.append("MTrk", 4);
    appendBigEndian(file, static_cast<uint32_t>(track.size()), 4);
    file.append(track);
    return file;
}

QUrl KeyHistory::suggestedMidiFile(const QString& day, int index)
{
    const QString folder = QStandardPaths::writableLocation(QStandardPaths::MusicLocation);
    const core::Result<std::optional<Phrase>> stored = phraseAt(day, index);
    if (!stored || !*stored) return QUrl::fromLocalFile(QDir(folder).filePath(u"keys.mid"_s)); // (a name all the same)
    const std::optional<Phrase>& found = *stored;
    QString title = !found->song.isEmpty() ? found->song : !found->sound.isEmpty() ? found->sound : tr("Keys");
    title.replace(QRegularExpression(uR"([\\/:*?"<>|])"_s), u"-"_s);
    const QString name = u"%1 %2.mid"_s.arg(QDateTime::fromMSecsSinceEpoch(found->startMs).toString(u"yyyy-MM-dd HH-mm"_s), title.trimmed());
    return QUrl::fromLocalFile(QDir(folder).filePath(name));
}

QString KeyHistory::exportMidi(const QString& day, int index, const QUrl& file)
{
    const core::Result<std::optional<Phrase>> stored = phraseAt(day, index);
    if (!stored) return stored.error().message;
    if (!*stored) return tr("That phrase is no longer kept");
    const Phrase& found = **stored;
    const QString path = file.isLocalFile() ? file.toLocalFile() : file.toString();
    QSaveFile out(path);
    const QByteArray bytes = midiFile(found);
    if (!out.open(QIODevice::WriteOnly) || out.write(bytes) != bytes.size() || !out.commit()) {
        const QString why = tr("The MIDI file could not be written to %1: %2").arg(QDir::toNativeSeparators(path), out.errorString());
        qCWarning(lcUi).noquote() << "History:" << why;
        return why;
    }
    qCInfo(lcUi).noquote() << "History: a phrase of" << day << "written as MIDI to" << QDir::toNativeSeparators(path);
    return {};
}

void KeyHistory::playBack(const QString& day, int index)
{
    stopPlayBack();
    core::Result<std::optional<Phrase>> stored = phraseAt(day, index);
    if (!stored) return; // (unreadable: the problem is shown)
    std::optional<Phrase>& found = *stored;
    if (!found.has_value() || found->keys.empty()) return; // (gone, or nothing in it to play)
    endPhrase(); // (what the player was playing is kept first)
    m_playKeys = std::move(found->keys);
    m_playNext = 0;
    m_playClock.start();
    m_playTimer.start(0);
    emit playingChanged();
}

void KeyHistory::playNext()
{
    const int64_t elapsed = m_playClock.elapsed();
    while (m_playNext < m_playKeys.size() && m_playKeys.at(m_playNext).timeMs <= elapsed) {
        const Key& key = m_playKeys.at(m_playNext++);
        switch (key.kind) {
        case engine::PlayedKey::Down:
            m_engine.injectNote(kPlayChannel, key.note, std::clamp(key.velocity, 1, 127));
            m_playHeld.insert(key.note);
            break;
        case engine::PlayedKey::Up:
            m_engine.injectNote(kPlayChannel, key.note, 0);
            m_playHeld.erase(key.note);
            break;
        case engine::PlayedKey::PedalDown:
        case engine::PlayedKey::PedalUp:
            m_playPedal = key.kind == engine::PlayedKey::PedalDown;
            m_engine.injectController(kPlayChannel, kSustain, m_playPedal ? 127 : 0);
            break;
        }
    }
    if (m_playNext >= m_playKeys.size()) {
        stopPlayBack();
        return;
    }
    m_playTimer.start(static_cast<int>(std::max<int64_t>(0, m_playKeys.at(m_playNext).timeMs - elapsed)));
}

void KeyHistory::stopPlayBack()
{
    const bool wasPlaying = !m_playKeys.empty();
    m_playTimer.stop();
    for (const int note : m_playHeld) m_engine.injectNote(kPlayChannel, note, 0); // (nothing left sounding)
    m_playHeld.clear();
    if (m_playPedal) m_engine.injectController(kPlayChannel, kSustain, 0);
    m_playPedal = false;
    m_playKeys.clear();
    m_playNext = 0;
    if (!wasPlaying) return;
    consume(false); // (played along with it: not kept, the pedal still followed)
    emit playingChanged();
}

bool KeyHistory::removePhrase(const QString& day, int index, qint64 start)
{
    if (!isDay(day)) return false;
    const QString path = fileOf(day, kKeys);
    QFile in(path);
    if (!in.open(QIODevice::ReadOnly)) {
        fail(tr("The history of %1 could not be read: %2").arg(day, in.errorString()));
        return false;
    }
    QList<QByteArray> lines = in.readAll().split('\n');
    in.close();
    if (!lines.isEmpty() && lines.constLast().isEmpty()) lines.removeLast();
    if (index < 0 || index >= lines.size()) return false;
    if (QJsonDocument::fromJson(lines.at(index).trimmed()).object().value(u"start"_s).toInteger(-1) != start) {
        qCInfo(lcUi).noquote() << "History: not removed: line" << index << "of" << day << "is no longer the phrase shown";
        return false;
    }
    lines.removeAt(index);
    QSaveFile out(path);
    const QByteArray bytes = lines.isEmpty() ? QByteArray() : lines.join('\n') + '\n';
    if (!out.open(QIODevice::WriteOnly) || out.write(bytes) != bytes.size() || !out.commit()) {
        fail(tr("The history could not be written to %1: %2").arg(QDir::toNativeSeparators(path), out.errorString()));
        return false;
    }
    qCInfo(lcUi).noquote() << "History: a phrase of" << day << "removed";
    emit changed();
    return true;
}

void KeyHistory::clearAll()
{
    stopPlayBack();
    m_now.reset();
    consume(false); // (nothing waiting is kept: the pedal still followed)
    const QDir dir(m_folder);
    for (const QString& name : dir.entryList({u"*.keys.jsonl"_s, u"*.log.jsonl"_s}, QDir::Files)) {
        if (!QFile::remove(dir.filePath(name))) fail(tr("%1 could not be removed").arg(QDir::toNativeSeparators(dir.filePath(name))));
    }
    qCInfo(lcUi) << "History: cleared";
    emit changed();
}

void KeyHistory::prune()
{
    if (m_keepDays <= 0) return;
    const QDate oldest = QDateTime::fromMSecsSinceEpoch(m_clocks.wallMs()).date().addDays(-(m_keepDays - 1));
    const QDir dir(m_folder);
    for (const QString& name : dir.entryList({u"*.keys.jsonl"_s, u"*.log.jsonl"_s}, QDir::Files)) {
        const QDate day = QDate::fromString(name.left(10), Qt::ISODate);
        if (!day.isValid() || day >= oldest) continue;
        if (QFile::remove(dir.filePath(name))) {
            qCInfo(lcUi).noquote() << "History: older than" << m_keepDays << "days, removed:" << name;
        } else {
            fail(tr("%1 could not be removed").arg(QDir::toNativeSeparators(dir.filePath(name))));
        }
    }
}

} // namespace gigchain::ui
