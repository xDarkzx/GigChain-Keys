#include "DocumentController.h"
#include "FreezeWatchdog.h"

#include "gigchain/core/Branding.h"
#include "gigchain/core/ChannelGroups.h"
#include "gigchain/core/Chart.h"
#include "gigchain/core/ChartEdit.h"
#include "gigchain/core/Checks.h"
#include "gigchain/core/Chords.h"
#include "gigchain/core/KnobPickup.h"
#include "gigchain/core/MidiEffects.h"
#include "gigchain/core/PluginSharing.h"
#include "gigchain/core/Practice.h"
#include "gigchain/core/SongMap.h"

#include <QStringDecoder>

#include <QClipboard>
#include <QCryptographicHash>
#include <QDateTime>
#include <QElapsedTimer>
#include <QFile>
#include <QGuiApplication>
#include <QRegularExpression>

#include "gigchain/core/Editing.h"
#include "gigchain/core/Limits.h"
#include "gigchain/core/Sections.h"
#include "gigchain/core/SetlistFile.h"
#include "gigchain/engine/IEngine.h"
#include "gigchain/engine/PluginIdentity.h"
#include "gigchain/platform/PluginFolders.h"

#include <QDir>
#include <QFileInfo>
#include <QLoggingCategory>
#include <QScopedValueRollback>
#include <QSettings>
#include <QStandardPaths>

#include <algorithm>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <utility>

using namespace Qt::StringLiterals;

Q_LOGGING_CATEGORY(lcUi, "gigchain.ui")

namespace gigchain::ui {
namespace {

constexpr auto kLastFileKey = "session/lastFile"_L1;
// Where the player is (#131): the setlist file, its sound and strip (ids).
constexpr auto kPlaceFileKey = "session/placeFile"_L1;
constexpr auto kPlacePatchKey = "session/placePatch"_L1;
constexpr auto kPlaceChannelKey = "session/placeChannel"_L1;
const QString kRecentKey = u"session/recentFiles"_s;
const QString kRecentDetailsKey = u"session/recentDetails"_s; // path -> {songs, opened}
constexpr int kMaxRecent = 5; // setlists in File > Recent
// The library's groups of instruments (#127): one file each.
constexpr auto kGroupSuffix = ".gigchain-group"_L1;
constexpr qsizetype kMaxGroupFiles = 500; // read at most (a folder filled by mistake)

// A new group's file: named by its name (in any case) as a hash, so no name
// can steer where it is written ("../", ":", a device name).
QString newGroupFile(const QString& name)
{
    const QByteArray hash = QCryptographicHash::hash(name.toCaseFolded().toUtf8(), QCryptographicHash::Sha256).toHex().left(32);
    return DocumentController::instrumentGroupsFolder() + u'/' + QString::fromLatin1(hash) + kGroupSuffix;
}

} // namespace

DocumentController::DocumentController(engine::IEngine& engine, QSettings& settings, QObject* parent)
    : QObject(parent), m_engine(engine), m_settings(settings), m_cursor(core::firstPatch(m_setlist))
{
    // A different current song (or setlist) means a different chart.
    connect(this, &DocumentController::currentChanged, this, &DocumentController::chartChanged);
    connect(this, &DocumentController::currentChanged, this, &DocumentController::chordInversionsChanged);
    connect(this, &DocumentController::currentChanged, this, &DocumentController::playModeChanged);
    // Which songs share the selected instrument follows the selection and the channels.
    for (const auto changed : {&DocumentController::currentChanged, &DocumentController::structureChanged,
                               &DocumentController::channelsChanged, &DocumentController::selectedChannelChanged}) {
        connect(this, changed, this, &DocumentController::sharingChanged);
    }
    connect(this, &DocumentController::channelUpdated, this, &DocumentController::sharingChanged);
    connect(&m_autosaveTimer, &QTimer::timeout, this, &DocumentController::autosave);
    resetSelectedChannel();
    applyCurrentPatchToEngine();
}

const core::Patch* DocumentController::currentPatch() const
{
    return core::patchAt(m_setlist, m_cursor);
}

QString DocumentController::currentSongName() const
{
    return hasPatch() ? m_setlist.songs.at(static_cast<std::size_t>(m_cursor.song)).name : QString();
}

QString DocumentController::currentPatchName() const
{
    const core::Patch* patch = currentPatch();
    return patch != nullptr ? patch->name : QString();
}

QString DocumentController::nextPatchLabel() const
{
    const core::Cursor next = core::nextPatch(m_setlist, m_cursor);
    const core::Patch* patch = core::patchAt(m_setlist, next);
    if (patch == nullptr || next == m_cursor) return {};
    if (next.song == m_cursor.song) return patch->name;
    return u"%1 — %2"_s.arg(m_setlist.songs.at(static_cast<std::size_t>(next.song)).name, patch->name);
}

void DocumentController::setSelectedChannel(int index)
{
    const core::Patch* patch = currentPatch();
    const int count = patch != nullptr ? static_cast<int>(patch->channels.size()) : 0;
    const int clamped = (index >= 0 && index < count) ? index : -1;
    if (clamped == m_selectedChannel) return;
    m_selectedChannel = clamped;
    rememberPlace();
    emit selectedChannelChanged();
    // The keyboard's knobs the app has not learned reach the selected channel
    // only (#108). One at a time: the selected instrument is also the one that
    // plays, at once (held notes of the last one ring on).
    m_engine.setSongSections(songSections());
    if (patch != nullptr && patch->playMode == core::PlayMode::Selected) emit sectionsChanged();
}

QString DocumentController::displayName() const
{
    return m_filePath.isEmpty() ? tr("Untitled") : QFileInfo(m_filePath).fileName();
}

// ---------------------------------------------------------------- navigation

void DocumentController::nextPatch()
{
    setCursor(core::nextPatch(m_setlist, m_cursor));
}

void DocumentController::previousPatch()
{
    setCursor(core::previousPatch(m_setlist, m_cursor));
}

void DocumentController::nextSong()
{
    setCursor(core::nextSong(m_setlist, m_cursor));
}

void DocumentController::previousSong()
{
    setCursor(core::previousSong(m_setlist, m_cursor));
}

bool DocumentController::selectPatch(int song, int patch)
{
    const core::Cursor target{song, patch};
    if (core::patchAt(m_setlist, target) == nullptr) {
        return report(core::Error{core::ErrorCode::OutOfRange, tr("That patch does not exist")});
    }
    setCursor(target);
    return true;
}

bool DocumentController::selectProgram(int program)
{
    if (!m_hasSetlist) {
        qCInfo(lcUi) << "Program change" << program + 1 << "ignored: no setlist is open";
        return false;
    }
    const core::Cursor target(m_cursor.song, program);
    if (program < 0 || core::patchAt(m_setlist, target) == nullptr) {
        const core::Song* song = m_cursor.song >= 0 && static_cast<std::size_t>(m_cursor.song) < m_setlist.songs.size()
                                     ? &m_setlist.songs.at(static_cast<std::size_t>(m_cursor.song))
                                     : nullptr;
        const QString text = tr("Program %1: %2 has %3 patches")
                                 .arg(program + 1)
                                 .arg(song != nullptr ? song->name : tr("this song"))
                                 .arg(song != nullptr ? song->patches.size() : 0);
        qCInfo(lcUi).noquote() << text;
        reportMessage(text, Notifications::Warning);
        return false;
    }
    setCursor(target);
    return true;
}

// ---------------------------------------------------------------- structure

bool DocumentController::addSong()
{
    if (!m_hasSetlist) newSetlist();
    const auto current = currentPatchId();
    const auto index = core::addSong(m_setlist, tr("Song %1").arg(m_setlist.songs.size() + 1));
    if (!index) return report(index.error());
    commitStructure(core::Cursor{*index, 0}, current);
    return true;
}

bool DocumentController::addPatch(int song)
{
    const bool validSong = song >= 0 && static_cast<std::size_t>(song) < m_setlist.songs.size();
    const auto count = validSong ? m_setlist.songs.at(static_cast<std::size_t>(song)).patches.size() : 0;
    const auto current = currentPatchId();
    const auto index = core::addPatch(m_setlist, song, tr("Sound %1").arg(count + 1));
    if (!index) return report(index.error());
    commitStructure(core::Cursor{song, *index}, current);
    return true;
}

bool DocumentController::renameSong(int song, const QString& name)
{
    if (auto r = core::renameSong(m_setlist, song, name); !r) return report(r.error());
    commitRename();
    return true;
}

QString DocumentController::currentChart() const
{
    const int song = songIndex();
    return song >= 0 && static_cast<std::size_t>(song) < m_setlist.songs.size()
               ? m_setlist.songs.at(static_cast<std::size_t>(song)).chart
               : QString();
}

bool DocumentController::setSongChart(int song, const QString& chordPro)
{
    if (auto r = core::setSongChart(m_setlist, song, chordPro); !r) return report(r.error());
    m_coalesceKey = u"chart:%1"_s.arg(song);
    setDirty(true);
    if (song == m_cursor.song) applySectionsToEngine(); // its sections come from the chart
    emit chartChanged();
    return true;
}

QString DocumentController::songKey(int song) const
{
    if (song < 0 || std::cmp_greater_equal(song, m_setlist.songs.size())) return {};
    return m_setlist.songs.at(static_cast<std::size_t>(song)).id.value();
}

int DocumentController::songIndexOfKey(const QString& key) const
{
    if (key.isEmpty()) return -1;
    const auto found = std::ranges::find_if(m_setlist.songs, [&key](const core::Song& s) { return s.id.value() == key; });
    return found == m_setlist.songs.end() ? -1 : static_cast<int>(found - m_setlist.songs.begin());
}

bool DocumentController::applyChartEdit(const core::Result<QString>& edited, const QString& coalesceKey)
{
    if (!edited) return report(edited.error());
    // Nothing changed (a chord dropped back where it was): no undo step, nothing unsaved.
    if (*edited == currentChart()) return true;
    const int song = m_cursor.song;
    if (auto r = core::setSongChart(m_setlist, song, *edited); !r) return report(r.error());
    m_coalesceKey = coalesceKey; // empty: a step of its own
    setDirty(true);
    applySectionsToEngine(); // its sections come from the chart
    emit chartChanged();
    return true;
}

bool DocumentController::placeChordAt(int line, int at, const QString& chord)
{
    return applyChartEdit(core::placeChord(currentChart(), line, at, chord), {});
}

bool DocumentController::renameChordAt(int line, int chord, const QString& name)
{
    return applyChartEdit(core::changeChord(currentChart(), line, chord, name), {});
}

bool DocumentController::moveChordTo(int line, int chord, int toLine, int toAt)
{
    return applyChartEdit(core::moveChord(currentChart(), line, chord, toLine, toAt), {});
}

bool DocumentController::placeChordInRow(int line, int index, const QString& name)
{
    return applyChartEdit(core::placeChordInRow(currentChart(), line, index, name), {});
}

bool DocumentController::moveChordInRow(int line, int chord, int toLine, int toIndex)
{
    return applyChartEdit(core::moveChordInRow(currentChart(), line, chord, toLine, toIndex), {});
}

bool DocumentController::addChordRow(int before, const QString& name)
{
    return applyChartEdit(core::insertChordRow(currentChart(), before, name), {});
}

bool DocumentController::moveChordToNewRow(int line, int chord, int before)
{
    return applyChartEdit(core::moveChordToNewRow(currentChart(), line, chord, before), {});
}

bool DocumentController::setRowChordLength(int line, int chord, int halfBars)
{
    return applyChartEdit(core::setRowChordLength(currentChart(), line, chord, halfBars), {});
}

bool DocumentController::deleteChartLine(int line)
{
    return applyChartEdit(core::deleteLine(currentChart(), line), {});
}

bool DocumentController::setLineLyrics(int line, const QString& lyrics)
{
    // Typing a line: one undo step, not one per letter.
    return applyChartEdit(core::editLyrics(currentChart(), line, lyrics), u"lyrics:%1:%2"_s.arg(m_cursor.song).arg(line));
}

bool DocumentController::splitChartLine(int line, int at)
{
    return applyChartEdit(core::splitLyricLine(currentChart(), line, at), {});
}

QVariantMap DocumentController::currentChordInversions() const
{
    QVariantMap map;
    const int song = songIndex();
    if (song < 0 || static_cast<std::size_t>(song) >= m_setlist.songs.size()) return map;
    for (const auto& [chord, inversion] : m_setlist.songs.at(static_cast<std::size_t>(song)).chordInversions) map.insert(chord, inversion);
    return map;
}

std::vector<core::SectionRef> DocumentController::currentSongFlow() const
{
    const int song = songIndex();
    if (song < 0 || static_cast<std::size_t>(song) >= m_setlist.songs.size()) return {};
    return m_setlist.songs.at(static_cast<std::size_t>(song)).flow;
}

bool DocumentController::songFlowSet() const
{
    return !currentSongFlow().empty();
}

QVariantList DocumentController::chartParts() const
{
    const std::vector<core::ChartSection> sections = core::chartSections(core::parseChordPro(currentChart()));
    std::vector<core::SectionRef> parts;
    parts.reserve(sections.size());
    std::ranges::transform(sections, std::back_inserter(parts),
                           [](const core::ChartSection& s) { return core::SectionRef{.name = s.name, .occurrence = s.occurrence}; });
    return partsList(parts, sections);
}

QVariantList DocumentController::songFlow() const
{
    const std::vector<core::ChartSection> sections = core::chartSections(core::parseChordPro(currentChart()));
    const std::vector<core::SectionRef> flow = currentSongFlow();
    return flow.empty() ? chartParts() : partsList(flow, sections);
}

QVariantList DocumentController::partsList(const std::vector<core::SectionRef>& flow, const std::vector<core::ChartSection>& sections)
{
    QVariantList list;
    for (const core::SectionRef& part : flow) {
        const int s = core::sectionIndexOf(sections, part);
        // How the chart names it ("Chorus"; the second of two alike: "Chorus (2)").
        const bool alike = std::ranges::count_if(sections, [&part](const core::ChartSection& c) {
                               return c.name.compare(part.name, Qt::CaseInsensitive) == 0;
                           }) > 1;
        const QString label = s >= 0 ? sections.at(static_cast<std::size_t>(s)).name : part.name;
        list << QVariantMap{{u"name"_s, part.name},
                            {u"occurrence"_s, part.occurrence},
                            {u"section"_s, s},
                            {u"label"_s, alike ? u"%1 (%2)"_s.arg(label).arg(part.occurrence) : label}};
    }
    return list;
}

bool DocumentController::setSongFlow(const QVariantList& flow)
{
    const int song = songIndex();
    const std::vector<core::ChartSection> sections = core::chartSections(core::parseChordPro(currentChart()));
    std::vector<core::SectionRef> parts;
    for (const QVariant& item : flow) {
        const QVariantMap map = item.toMap();
        const core::SectionRef part{.name = map.value(u"name"_s).toString().trimmed(),
                                    .occurrence = std::max(1, map.value(u"occurrence"_s, 1).toInt())};
        if (core::sectionIndexOf(sections, part) < 0) {
            return report(core::Error{core::ErrorCode::InvalidData,
                                      tr("The chart has no section \"%1\" to put in the song's flow").arg(part.name)});
        }
        parts.push_back(part);
    }
    if (auto r = core::setSongFlow(m_setlist, song, parts); !r) return report(r.error());
    // The chart reads in the flow's order too (a part dragged: its section
    // moves in the chart). Refused: the flow stands, the chart as it was, said.
    if (auto r = core::arrangeSongChart(m_setlist, song); !r) report(r.error());
    setDirty(true);
    applySectionsToEngine(); // the timeline keeps to the new flow
    emit sectionsChanged();
    emit chartChanged(); // (the chords light along it)
    return true;
}

QString DocumentController::copiedSection() const
{
    return m_sectionCopy.has_value() ? m_sectionCopy->label : QString();
}

bool DocumentController::copySection(int section)
{
    auto copy = core::copySongSection(m_setlist, songIndex(), section);
    if (!copy) return report(copy.error());
    m_sectionCopy = std::move(*copy);
    const QString message = tr("%1 copied: paste it into another song from its flow (right-click a part, or +)").arg(m_sectionCopy->label);
    qCInfo(lcUi).noquote() << message;
    reportMessage(message, Notifications::Info);
    emit copiedSectionChanged();
    return true;
}

bool DocumentController::pasteSection(int at)
{
    if (!m_sectionCopy.has_value()) {
        return report(core::Error{core::ErrorCode::InvalidData, tr("Copy a section first (right-click a part of a song's flow)")});
    }
    if (auto r = core::pasteSongSection(m_setlist, songIndex(), *m_sectionCopy, at); !r) return report(r.error());
    qCInfo(lcUi).noquote() << "Pasted section" << m_sectionCopy->label << "at place" << at;
    m_coalesceKey.clear(); // a step of its own
    setDirty(true);
    applySectionsToEngine(); // (and sectionsChanged)
    emit chartChanged();
    return true;
}

QVariantMap DocumentController::chordDiagram(const QString& name, int inversion) const
{
    const auto shape = core::parseChordName(name);
    QVariantMap diagram{{u"name"_s, name}, {u"understood"_s, shape.has_value()}};
    if (!shape) return diagram;
    const QVariantMap chosenAll = currentChordInversions();
    const int chosen = chosenAll.contains(name) ? chosenAll.value(name).toInt() : -1;
    const int count = core::inversionCount(*shape);
    int shown = inversion >= 0 ? inversion : std::max(chosen, 0);
    if (shown >= count) shown = 0;
    // Note names in the chord's own spelling: flats for a flat chord.
    static const QStringList kSharps{u"C"_s, u"C#"_s, u"D"_s, u"D#"_s, u"E"_s, u"F"_s, u"F#"_s, u"G"_s, u"G#"_s, u"A"_s, u"A#"_s, u"B"_s};
    static const QStringList kFlats{u"C"_s, u"Db"_s, u"D"_s, u"Eb"_s, u"E"_s, u"F"_s, u"Gb"_s, u"G"_s, u"Ab"_s, u"A"_s, u"Bb"_s, u"B"_s};
    const bool flat = name.size() > 1 && name.at(1) == u'b';
    const auto names = [&](const std::vector<int>& notes) {
        QStringList list;
        for (const int n : notes) list << (flat ? kFlats : kSharps).at(n % 12);
        return list.join(u' ');
    };
    const auto asList = [](const std::vector<int>& notes) {
        QVariantList list;
        for (const int n : notes) list << n;
        return list;
    };
    QStringList inversions;
    for (int i = 0; i < count; ++i) inversions << core::inversionName(i);
    const std::vector<int> left = core::leftHandNotes(*shape, core::LeftHand::Bass);
    const std::vector<int> right = core::chordInversion(*shape, shown);
    diagram.insert(u"inversion"_s, shown);
    diagram.insert(u"chosen"_s, chosen);
    diagram.insert(u"inversions"_s, inversions);
    diagram.insert(u"left"_s, asList(left));
    diagram.insert(u"right"_s, asList(right));
    diagram.insert(u"leftNames"_s, names(left));
    diagram.insert(u"rightNames"_s, names(right));
    return diagram;
}

bool DocumentController::setChordInversion(const QString& name, int inversion)
{
    const auto shape = core::parseChordName(name);
    if (!shape) return report(core::Error{core::ErrorCode::InvalidData, tr("\"%1\" is not a chord this app knows").arg(name)});
    if (inversion >= core::inversionCount(*shape)) {
        return report(core::Error{core::ErrorCode::OutOfRange,
                                  tr("%1 has %2 inversions: there is no inversion %3").arg(name).arg(core::inversionCount(*shape)).arg(inversion)});
    }
    if (auto r = core::setChordInversion(m_setlist, songIndex(), name, inversion); !r) return report(r.error());
    setDirty(true);
    emit chordInversionsChanged();
    return true;
}

bool DocumentController::editLineAndSplit(int line, const QString& lyrics, int at)
{
    const auto edited = core::editLyrics(currentChart(), line, lyrics);
    if (!edited) return report(edited.error());
    return applyChartEdit(core::splitLyricLine(*edited, line, at), {});
}

bool DocumentController::joinChartLine(int line)
{
    return applyChartEdit(core::joinWithPrevious(currentChart(), line), {});
}

bool DocumentController::renameChartSection(int line, const QString& label)
{
    const auto edited = core::renameSection(currentChart(), line, label);
    if (!edited) return report(edited.error());
    // (Its place in the flow and its instruments go with it.)
    if (auto r = core::renameSongSection(m_setlist, m_cursor.song, *edited); !r) return report(r.error());
    m_coalesceKey.clear(); // a step of its own
    setDirty(true);
    applySectionsToEngine();
    emit chartChanged();
    return true;
}

bool DocumentController::removeChartSection(int line)
{
    // (The other sections keep their places in the flow and their
    // instruments under their new numbers; the one taken out leaves both.)
    if (auto r = core::removeSongSection(m_setlist, m_cursor.song, line); !r) return report(r.error());
    m_coalesceKey.clear(); // a step of its own
    setDirty(true);
    applySectionsToEngine(); // (and sectionsChanged)
    emit chartChanged();
    return true;
}

bool DocumentController::addChartSection(const QString& label)
{
    return applyChartEdit(core::appendSection(currentChart(), label), {});
}

QStringList DocumentController::currentChartChords() const
{
    QStringList chords;
    const core::Chart chart = core::parseChordPro(currentChart());
    for (const core::ChartLine& line : chart.lines) {
        for (const QString& chord : line.chords()) {
            if (!chords.contains(chord)) chords << chord;
        }
    }
    return chords;
}

namespace {

// A line of words as the chart editor's cells: [{at, text, space, chords:
// [{name, index, steps, understood}]}]. A cell is a word (`space`: a space
// after it), split where a chord sits inside it; a chord after the last
// word is a cell with no words. `segments` are chartLines()'s for the line.
QVariantList wordCells(const QString& lyrics, const QVariantList& segments)
{
    const int length = static_cast<int>(lyrics.size());
    std::map<int, QVariantList> chordsAt;
    for (const QVariant& s : segments) {
        const QVariantMap segment = s.toMap();
        if (segment.value(u"chord"_s).toString().isEmpty()) continue;
        chordsAt[segment.value(u"at"_s).toInt()] << QVariantMap{{u"name"_s, segment.value(u"chord"_s)},
                                                              {u"index"_s, segment.value(u"chordIndex"_s)},
                                                              {u"steps"_s, segment.value(u"steps"_s)},
                                                              {u"understood"_s, segment.value(u"understood"_s)}};
    }
    // Where cells start: each word, and each chord.
    std::set<int> starts;
    for (int c = 0; c < length; ++c) {
        if (!lyrics.at(c).isSpace() && (c == 0 || lyrics.at(c - 1).isSpace())) starts.insert(c);
    }
    for (const auto& [place, chords] : chordsAt) starts.insert(std::clamp(place, 0, length));
    if (!starts.empty() && *starts.begin() > 0) starts.insert(0); // (spaces before the first word)
    QVariantList cells;
    for (auto it = starts.begin(); it != starts.end(); ++it) {
        const int from = *it;
        const int to = std::next(it) == starts.end() ? length : *std::next(it);
        const QString piece = lyrics.mid(from, std::max(to - from, 0));
        const auto found = chordsAt.find(from);
        cells << QVariantMap{{u"at"_s, from},
                             {u"text"_s, piece.trimmed()},
                             {u"space"_s, !piece.isEmpty() && piece.back().isSpace()},
                             {u"chords"_s, found != chordsAt.end() ? found->second : QVariantList{}}};
    }
    return cells;
}

} // namespace

// Edits made while one lives are one undo step, recorded when it ends.
class DocumentController::OneUndoStep
{
public:
    explicit OneUndoStep(DocumentController& doc) : m_doc(doc) { ++m_doc.m_holdUndo; }
    OneUndoStep(const OneUndoStep&) = delete;
    OneUndoStep& operator=(const OneUndoStep&) = delete;
    OneUndoStep(OneUndoStep&&) = delete;
    OneUndoStep& operator=(OneUndoStep&&) = delete;
    ~OneUndoStep()
    {
        if (--m_doc.m_holdUndo != 0 || !m_doc.m_dirty) return;
        try {
            m_doc.recordEdit();
        } catch (const std::exception& e) { // (out of memory for the undo copy: the edit stands, said)
            qCCritical(lcUi) << "The edit could not be made an undo step:" << e.what();
        }
    }

private:
    DocumentController& m_doc;
};

bool DocumentController::pasteChart(int song, const QString& pasted)
{
    if (pasted.trimmed().isEmpty()) {
        return report(core::Error{core::ErrorCode::InvalidData, tr("There is no text to paste")});
    }
    // Before reading it: a whole book would freeze the app for seconds.
    if (pasted.size() > core::limits::kMaxChartSourceLength) {
        return report(core::Error{core::ErrorCode::LimitExceeded,
                                  tr("That text is too long for a chart (%1 characters; a song is at most %2)")
                                      .arg(pasted.size())
                                      .arg(core::limits::kMaxChartSourceLength)});
    }
    const core::ImportedSheet sheet = core::importChordSheet(pasted);
    const OneUndoStep oneStep(*this); // the chart, name, key, tempo and time: one Ctrl+Z
    if (song < 0 || static_cast<std::size_t>(song) >= m_setlist.songs.size()) {
        // No song to paste into (an empty setlist): the paste makes one.
        if (!m_hasSetlist) newSetlist();
        const QString name = sheet.title.isEmpty() ? tr("Song %1").arg(m_setlist.songs.size() + 1) : sheet.title;
        const auto current = currentPatchId();
        const auto index = core::addSong(m_setlist, name);
        if (!index) return report(index.error());
        commitStructure(core::Cursor{*index, 0}, current);
        song = *index;
    }
    const core::Song& before = m_setlist.songs.at(static_cast<std::size_t>(song));
    if (!setSongChart(song, sheet.chart)) return false; // reported
    // A placeholder name ("Song 3") takes the sheet's title; a name the user
    // chose stays.
    static const QRegularExpression kPlaceholder(uR"(^Song \d+$)"_s);
    if (!sheet.title.isEmpty() && kPlaceholder.match(before.name).hasMatch()) {
        if (auto r = core::renameSong(m_setlist, song, sheet.title); !r) return report(r.error());
        commitRename();
    }
    const core::Song& now = m_setlist.songs.at(static_cast<std::size_t>(song));
    const QString key = now.key.isEmpty() ? sheet.key : now.key;
    const double tempo = now.tempo > 0.0 ? now.tempo : sheet.tempo;
    const bool tempoTaken = tempo != now.tempo;
    const bool keyTaken = key != now.key; // (Sustain Pads follow it)
    if (keyTaken || tempoTaken) {
        if (auto r = core::setSongKeyAndTempo(m_setlist, song, key, tempo); !r) return report(r.error());
    }
    // A time signature from the chart, when the song has the default (4/4).
    const core::Song& updated = m_setlist.songs.at(static_cast<std::size_t>(song));
    const bool timeTaken = sheet.timeNumerator > 0 && updated.timeNumerator == 4 && updated.timeDenominator == 4 &&
                           (sheet.timeNumerator != 4 || sheet.timeDenominator != 4);
    if (timeTaken) {
        if (auto r = core::setSongTimeSignature(m_setlist, song, sheet.timeNumerator, sheet.timeDenominator); !r) {
            return report(r.error());
        }
    }
    const auto tell = [this](const QString& message) {
        qCInfo(lcUi).noquote() << message;
        reportMessage(message, Notifications::Info);
    };
    if (tempoTaken) tell(tr("Tempo %1 BPM taken from the chart").arg(tempo));
    if (timeTaken) tell(tr("Time signature %1/%2 taken from the chart").arg(sheet.timeNumerator).arg(sheet.timeDenominator));
    if (tempoTaken || timeTaken || keyTaken) {
        setDirty(true);
        if (song == m_cursor.song) {
            applyCurrentSongToEngine();
            applySectionsToEngine();
        }
        emit songChanged();
    }
    return true;
}

QStringList DocumentController::recentFiles() const
{
    return m_settings.value(kRecentKey).toStringList();
}

QVariantList DocumentController::recentSetlists() const
{
    const QVariantMap details = m_settings.value(kRecentDetailsKey).toMap();
    QVariantList list;
    for (const QString& path : recentFiles()) {
        QString name = QFileInfo(path).fileName();
        if (name.endsWith(branding::setlistSuffix(), Qt::CaseInsensitive)) {
            name.chop(branding::setlistSuffix().size());
        } else if (name.endsWith(branding::jsonSetlistSuffix(), Qt::CaseInsensitive)) {
            name.chop(branding::jsonSetlistSuffix().size());
        } else if (name.endsWith(u".json"_s, Qt::CaseInsensitive)) {
            name.chop(5);
        }
        const QVariantMap known = details.value(path).toMap();
        list.append(QVariantMap{
            {u"path"_s, path},
            {u"name"_s, name},
            {u"songs"_s, known.value(u"songs"_s, -1).toInt()},
            {u"opened"_s, known.value(u"opened"_s).toDateTime()},
            // Moved or deleted since (or on a drive not plugged in): shown as such, before anyone clicks it.
            {u"missing"_s, !QFileInfo::exists(path)},
        });
    }
    return list;
}

void DocumentController::rememberRecent(const QString& path)
{
    QStringList recent = recentFiles();
    recent.removeAll(path);
    recent.prepend(path);
    while (recent.size() > kMaxRecent) recent.removeLast();
    m_settings.setValue(kRecentKey, recent);

    // Details for the start screen; only for files still in the list.
    const QVariantMap stored = m_settings.value(kRecentDetailsKey).toMap();
    QVariantMap details;
    for (const QString& kept : recent) {
        if (stored.contains(kept)) details.insert(kept, stored.value(kept));
    }
    details.insert(path, QVariantMap{{u"songs"_s, static_cast<int>(m_setlist.songs.size())},
                                     {u"opened"_s, QDateTime::currentDateTime()}});
    m_settings.setValue(kRecentDetailsKey, details);
    emit recentFilesChanged();
}

void DocumentController::forgetRecent(const QString& path)
{
    QStringList recent = recentFiles();
    if (recent.removeAll(path) == 0) return;
    m_settings.setValue(kRecentKey, recent);
    QVariantMap details = m_settings.value(kRecentDetailsKey).toMap();
    details.remove(path);
    m_settings.setValue(kRecentDetailsKey, details);
    emit recentFilesChanged();
}

void DocumentController::setHasSetlist(bool has)
{
    if (m_hasSetlist == has) return;
    m_hasSetlist = has;
    emit hasSetlistChanged();
}

bool DocumentController::pasteChartFromClipboard(int song)
{
    const QClipboard* clipboard = QGuiApplication::clipboard();
    return pasteChart(song, clipboard != nullptr ? clipboard->text() : QString());
}

bool DocumentController::importChartFile(int song, const QUrl& file)
{
    const QString path = file.toLocalFile();
    const QString suffix = QFileInfo(path).suffix().toLower();
    static const QStringList kText{u"txt"_s, u"cho"_s, u"chopro"_s, u"chordpro"_s, u"crd"_s, u"pro"_s, u"onsong"_s};
    if (suffix == u"pdf"_s) {
        return report(core::Error{core::ErrorCode::InvalidData,
                                  tr("%1 is a PDF, which cannot be edited. Download the song as text or "
                                     "ChordPro instead, or copy its text and paste it.")
                                      .arg(QFileInfo(path).fileName())});
    }
    if (!kText.contains(suffix)) {
        return report(core::Error{core::ErrorCode::InvalidData,
                                  tr("%1 is not a chart file this version can read (text or ChordPro)")
                                      .arg(QFileInfo(path).fileName())});
    }
    QFile in(path);
    if (!in.open(QIODevice::ReadOnly)) {
        return report(core::Error{core::ErrorCode::FileReadFailed, tr("Could not open %1: %2").arg(path, in.errorString())});
    }
    constexpr qint64 kMaxChartFile = qint64{1024} * 1024; // a chart is a few KB
    if (in.size() > kMaxChartFile) {
        return report(core::Error{core::ErrorCode::FileTooLarge, tr("%1 is too large for a chart").arg(path)});
    }
    const QByteArray bytes = in.readAll();
    // UTF-8, else the Windows code page older chord files use.
    auto utf8 = QStringDecoder(QStringDecoder::Utf8);
    QString text = utf8.decode(bytes);
    if (utf8.hasError()) text = QString::fromLatin1(bytes);
    return pasteChart(song, text);
}

QVariantList DocumentController::chartLines(const QString& chordPro) const
{
    using Kind = core::ChartLine::Kind;
    QVariantList lines;
    const auto chart = core::parseChordPro(chordPro);
    // Which lines are section titles (they carry the section's instruments).
    std::map<int, int> sectionAt;
    const auto sections = core::chartSections(chart);
    for (std::size_t s = 0; s < sections.size(); ++s) sectionAt[sections.at(s).line] = static_cast<int>(s);
    // Which steps each chord is (lit as the timeline reaches it), along the song's flow.
    // (Numbered as m_songMap: the same chord twice is two steps.)
    const core::SongMap map = core::buildSongMap(chart, currentSongFlow(), false);
    std::map<std::pair<int, int>, QVariantList> stepsAt;
    for (std::size_t s = 0; s < map.steps.size(); ++s) {
        for (const auto& place : map.steps.at(s).places) stepsAt[place] << static_cast<int>(s);
    }
    for (std::size_t i = 0; i < chart.lines.size(); ++i) {
        const core::ChartLine& line = chart.lines.at(i);
        QString kind;
        switch (line.kind) {
        case Kind::Lyrics: kind = u"lyrics"_s; break;
        case Kind::Section: kind = u"section"_s; break;
        case Kind::Comment: kind = u"comment"_s; break;
        case Kind::Blank: kind = u"blank"_s; break;
        case Kind::SectionEnd:
        case Kind::Meta: continue; // not shown
        }
        QVariantList segments;
        int chordIndex = 0;
        int at = 0; // where the segment's words start in the line's words (for editing in place)
        for (const core::ChartSegment& segment : line.segments) {
            QVariantList steps;
            bool understood = true;
            int thisChord = -1;
            if (!segment.chord.isEmpty()) {
                thisChord = chordIndex;
                const auto found = stepsAt.find({static_cast<int>(i), chordIndex++});
                if (found != stepsAt.end()) steps = found->second;
                understood = core::parseChordName(segment.chord).has_value();
            }
            segments << QVariantMap{{u"chord"_s, segment.chord}, {u"text"_s, segment.text},
                                    {u"steps"_s, steps}, {u"understood"_s, understood},
                                    {u"at"_s, at}, {u"chordIndex"_s, thisChord}};
            at += static_cast<int>(segment.text.size());
        }
        const auto section = sectionAt.find(static_cast<int>(i));
        // A row of chords (no words): its chords in order, as chips.
        QVariantList rowChords;
        const bool row = core::isChordRow(line);
        if (row) {
            // How long each lasts when its bar lines say (bars; 0: not written).
            const std::vector<double> lengths = core::rowChordBars(line);
            for (const QVariant& s : segments) {
                const QVariantMap segment = s.toMap();
                if (segment.value(u"chord"_s).toString().isEmpty()) continue;
                const int index = segment.value(u"chordIndex"_s).toInt();
                rowChords << QVariantMap{{u"name"_s, segment.value(u"chord"_s)}, {u"index"_s, index},
                                         {u"steps"_s, segment.value(u"steps"_s)}, {u"understood"_s, segment.value(u"understood"_s)},
                                         {u"bars"_s, index >= 0 && std::cmp_less(index, lengths.size()) ? lengths.at(static_cast<std::size_t>(index)) : 0.0}};
            }
        }
        lines << QVariantMap{{u"kind"_s, kind},
                             {u"row"_s, row},
                             {u"rowChords"_s, rowChords},
                             {u"line"_s, static_cast<int>(i)},
                             {u"label"_s, line.label},
                             {u"lyrics"_s, line.lyrics()},
                             {u"segments"_s, segments},
                             {u"cells"_s, line.kind == Kind::Lyrics ? wordCells(line.lyrics(), segments) : QVariantList{}},
                             {u"sectionIndex"_s, section != sectionAt.end() ? section->second : -1}};
    }
    // No empty space after the last line (a chart usually ends with a newline).
    while (!lines.isEmpty() && lines.last().toMap().value(u"kind"_s).toString() == u"blank"_s) lines.removeLast();
    return lines;
}

QVariantList DocumentController::chartLinesInFlow(const QString& chordPro) const
{
    const QVariantList lines = chartLines(chordPro);
    const core::Chart chart = core::parseChordPro(chordPro);
    const std::vector<core::SectionRef> flow = currentSongFlow();
    const core::SongMap map = core::buildSongMap(chart, flow, false);
    // Each line's steps, kept to one time through (the part `part`; -1: all; -2: none).
    const auto only = [&map](const QVariantList& steps, int part) {
        QVariantList kept;
        for (const QVariant& s : steps) {
            const int step = s.toInt();
            if (part == -1 || (step >= 0 && std::cmp_less(step, map.steps.size()) && map.steps.at(static_cast<std::size_t>(step)).part == part)) kept << step;
        }
        return kept;
    };
    const auto copied = [&only](QVariantMap line, int part, int place) {
        QVariantList allSteps;
        QVariantList segments;
        for (const QVariant& s : line.value(u"segments"_s).toList()) {
            QVariantMap segment = s.toMap();
            const QVariantList steps = only(segment.value(u"steps"_s).toList(), part);
            segment.insert(u"steps"_s, steps);
            allSteps << steps;
            segments << segment;
        }
        line.insert(u"segments"_s, segments);
        QVariantList rowChords;
        for (const QVariant& c : line.value(u"rowChords"_s).toList()) {
            QVariantMap chord = c.toMap();
            chord.insert(u"steps"_s, only(chord.value(u"steps"_s).toList(), part));
            rowChords << chord;
        }
        line.insert(u"rowChords"_s, rowChords);
        // (The words' chords as the Chart tab draws them, each in its word's cell: the same.)
        QVariantList cells;
        for (const QVariant& c : line.value(u"cells"_s).toList()) {
            QVariantMap cell = c.toMap();
            QVariantList chords;
            for (const QVariant& ch : cell.value(u"chords"_s).toList()) {
                QVariantMap chord = ch.toMap();
                chord.insert(u"steps"_s, only(chord.value(u"steps"_s).toList(), part));
                chords << chord;
            }
            cell.insert(u"chords"_s, chords);
            cells << cell;
        }
        line.insert(u"cells"_s, cells);
        line.insert(u"steps"_s, allSteps);
        if (line.value(u"sectionIndex"_s).toInt() >= 0) line.insert(u"place"_s, place);
        return line;
    };
    // The chart's lines in blocks: before the first title, then one per section.
    QVariantList prelude;
    std::vector<QVariantList> blocks;
    for (const QVariant& l : lines) {
        const QVariantMap line = l.toMap();
        if (line.value(u"sectionIndex"_s).toInt() >= 0) blocks.emplace_back();
        if (blocks.empty()) prelude << line;
        else blocks.back() << line;
    }
    QVariantList shown;
    const int preludePart = !map.partFlow.empty() && map.partFlow.front() == -1 ? 0 : -1;
    for (const QVariant& line : prelude) shown << copied(line.toMap(), preludePart, -1);
    // The sections as played: the chart's order when no flow is set.
    const std::vector<core::ChartSection> sections = core::chartSections(chart);
    std::vector<int> order;
    if (flow.empty()) {
        for (int s = 0; std::cmp_less(s, sections.size()); ++s) order.push_back(s);
    } else {
        std::ranges::transform(flow, std::back_inserter(order), [&sections](const core::SectionRef& ref) { return core::sectionIndexOf(sections, ref); });
    }
    for (int place = 0; std::cmp_less(place, order.size()); ++place) {
        const int section = order.at(static_cast<std::size_t>(place));
        if (section < 0 || std::cmp_greater_equal(section, blocks.size())) continue; // (a part naming no section of the chart)
        const auto part = std::ranges::find(map.partFlow, place);
        const int partIndex = part != map.partFlow.end() ? static_cast<int>(part - map.partFlow.begin()) : -2; // (-2: no chords there)
        for (const QVariant& line : blocks.at(static_cast<std::size_t>(section))) shown << copied(line.toMap(), partIndex, place);
    }
    return shown;
}

QVariantList DocumentController::chartLinesToEdit(const QString& chordPro) const
{
    if (currentSongFlow().empty()) return chartLines(chordPro);
    QVariantList shown;
    std::map<int, int> times; // per section: how many times it is shown so far
    int copy = 0;             // the time the section the line is in is shown (0: the first)
    for (const QVariant& l : chartLinesInFlow(chordPro)) {
        QVariantMap line = l.toMap();
        const int section = line.value(u"sectionIndex"_s).toInt();
        if (section >= 0) {
            copy = times[section]++;
            if (copy > 0) line.insert(u"again"_s, true);
        }
        line.insert(u"copy"_s, copy);
        shown << line;
    }
    // The sections the flow leaves out, in the chart's order, after the rest.
    bool left = false;
    for (const QVariant& l : chartLines(chordPro)) {
        QVariantMap line = l.toMap();
        const int section = line.value(u"sectionIndex"_s).toInt();
        if (section >= 0) {
            left = !times.contains(section);
            if (left) line.insert(u"unplayed"_s, true);
        }
        if (!left) continue;
        line.insert(u"copy"_s, 0);
        shown << line;
    }
    return shown;
}

bool DocumentController::renamePatch(int song, int patch, const QString& name)
{
    if (auto r = core::renamePatch(m_setlist, core::Cursor{song, patch}, name); !r) return report(r.error());
    commitRename();
    return true;
}

bool DocumentController::duplicateSong(int song)
{
    const auto current = currentPatchId();
    // The copy starts with the plugins' settings as they are now, not as
    // they were last saved.
    if (song >= 0 && static_cast<std::size_t>(song) < m_setlist.songs.size()) {
        core::Setlist one;
        one.songs = {m_setlist.songs.at(static_cast<std::size_t>(song))};
        const std::vector<QString> problems = m_engine.storePluginStates(one); // each logged
        if (!problems.empty()) reportMessage(problems.back(), Notifications::Warning);
        m_setlist.songs.at(static_cast<std::size_t>(song)) = std::move(one.songs.front());
    }
    const auto index = core::duplicateSong(m_setlist, song);
    if (!index) return report(index.error());
    m_engine.relinkInstances(m_setlist); // the original's instruments, now shared: nothing reloads
    commitStructure(core::Cursor{*index, 0}, current);
    return true;
}

bool DocumentController::duplicatePatch(int song, int patch)
{
    const auto current = currentPatchId();
    const auto index = core::duplicatePatch(m_setlist, core::Cursor{song, patch});
    if (!index) return report(index.error());
    commitStructure(core::Cursor{song, *index}, current);
    return true;
}

bool DocumentController::removeSong(int song)
{
    const auto current = currentPatchId();
    if (auto r = core::removeSong(m_setlist, song); !r) return report(r.error());
    // If the current song went away, land on the song that took its place.
    commitStructure(follow(current, core::Cursor{song, 0}), current);
    return true;
}

bool DocumentController::removePatch(int song, int patch)
{
    const auto current = currentPatchId();
    if (auto r = core::removePatch(m_setlist, core::Cursor{song, patch}); !r) return report(r.error());
    commitStructure(follow(current, core::Cursor{song, patch}), current);
    return true;
}

bool DocumentController::moveSong(int from, int to)
{
    const auto current = currentPatchId();
    if (auto r = core::moveSong(m_setlist, from, to); !r) return report(r.error());
    commitStructure(follow(current, m_cursor), current);
    return true;
}

bool DocumentController::movePatch(int song, int from, int to)
{
    const auto current = currentPatchId();
    if (auto r = core::movePatch(m_setlist, song, from, to); !r) return report(r.error());
    commitStructure(follow(current, m_cursor), current);
    return true;
}

// ---------------------------------------------------------------- channels

bool DocumentController::addChannel(const QString& pluginId, const QString& name)
{
    // The first instrument, with nothing open yet, starts a setlist; the
    // first of an empty setlist starts its first song.
    if (!m_hasSetlist) newSetlist();
    const OneUndoStep oneStep(*this); // (after newSetlist, which clears the undo: the song made with it is one step)
    if (m_setlist.songs.empty() && !addSong()) return false;
    const auto index = core::addChannel(m_setlist, m_cursor, core::PluginSlot{.pluginId = pluginId, .displayName = name, .bypass = false, .state = {}});
    if (!index) return report(index.error());
    commitChannels(*index);
    emit channelAdded(*index);
    return true;
}

QString DocumentController::instrumentGroupsFolder()
{
    return QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + u"/groups"_s;
}

std::map<QString, QString> DocumentController::groupLibrary()
{
    GC_ONLY_MAIN_THREAD();
    std::map<QString, QString> found; // file -> name
    const QDir folder(instrumentGroupsFolder());
    if (!folder.exists()) return found;
    QFileInfoList files = folder.entryInfoList({u"*"_s + kGroupSuffix}, QDir::Files, QDir::Name);
    if (files.size() > kMaxGroupFiles) {
        if (m_groupProblemsSaid.insert(folder.absolutePath()).second) {
            reportMessage(tr("%1 holds more than %2 groups of instruments: only the first %2 are listed")
                              .arg(QDir::toNativeSeparators(folder.absolutePath()))
                              .arg(kMaxGroupFiles),
                          Notifications::Warning);
        }
        files.resize(kMaxGroupFiles);
    }
    std::map<QString, GroupName> known;
    for (const QFileInfo& info : files) {
        const QString path = info.absoluteFilePath();
        const GroupName stamp{.modified = info.lastModified(), .size = info.size(), .name = {}};
        if (const auto cached = m_groupNames.find(path);
            cached != m_groupNames.end() && cached->second.modified == stamp.modified && cached->second.size == stamp.size) {
            known.insert(*cached);
            found.emplace(path, cached->second.name);
            continue;
        }
        auto group = core::loadGroupFile(path);
        if (!group) {
            // Said once (not each time the menu opens); the others still listed.
            if (m_groupProblemsSaid.insert(path).second) (void)report(group.error());
            continue;
        }
        known.emplace(path, GroupName{.modified = stamp.modified, .size = stamp.size, .name = group->name});
        found.emplace(path, group->name);
    }
    m_groupNames = std::move(known); // (files gone since: forgotten)
    return found;
}

QString DocumentController::groupFileOf(const QString& name)
{
    for (const auto& [path, groupName] : groupLibrary()) {
        if (groupName.compare(name, Qt::CaseInsensitive) == 0) return path;
    }
    return {};
}

bool DocumentController::saveInstrumentGroup(const QString& name, const QVariantList& channels)
{
    GC_ONLY_MAIN_THREAD();
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty()) return report(core::Error{core::ErrorCode::InvalidData, tr("A group of instruments needs a name")});
    const core::Patch* patch = currentPatch();
    if (patch == nullptr || channels.isEmpty()) {
        return report(core::Error{core::ErrorCode::InvalidData, tr("Pick the instruments to keep in the group %1").arg(trimmed)});
    }
    std::vector<std::size_t> picked;
    for (const QVariant& value : channels) {
        bool isNumber = false;
        const int index = value.toInt(&isNumber);
        if (!isNumber || index < 0 || static_cast<std::size_t>(index) >= patch->channels.size()
            || std::ranges::find(picked, static_cast<std::size_t>(index)) != picked.end()) {
            return report(core::Error{core::ErrorCode::OutOfRange,
                                      tr("The group %1 was not saved: instrument %2 is not one of this sound's (or is picked twice)")
                                          .arg(trimmed, value.toString())});
        }
        picked.push_back(static_cast<std::size_t>(index));
    }
    // The plugins' settings as they play now: the picked strips' plugins
    // only (by their instances' keys, as the whole sound has them: one left
    // out never stops the group), and nothing is kept that they could not
    // give: the group would not sound as it does.
    core::Setlist now;
    now.songs.push_back(m_setlist.songs.at(static_cast<std::size_t>(m_cursor.song)));
    std::set<QString> pickedKeys;
    for (const core::PluginUse& use : core::pluginUses(now.songs.front().id, *patch)) {
        if (std::ranges::find(picked, static_cast<std::size_t>(use.channel)) != picked.end()) pickedKeys.insert(use.key);
    }
    if (const std::vector<QString> problems = m_engine.storePluginStatesOf(now, pickedKeys); !problems.empty()) {
        return report(core::Error{core::ErrorCode::FileWriteFailed, tr("The group %1 was not saved: %2").arg(trimmed, problems.front())});
    }
    (void)engine::stampClassIds(now, m_engine.availablePlugins()); // (found on another computer too)
    const core::Patch& playing = now.songs.front().patches.at(static_cast<std::size_t>(m_cursor.patch));
    core::ChannelGroup group{.name = trimmed, .channels = {}};
    for (const std::size_t index : picked) group.channels.push_back(playing.channels.at(index));

    const QString folder = instrumentGroupsFolder();
    if (!QDir().mkpath(folder)) {
        return report(core::Error{core::ErrorCode::FileWriteFailed,
                                  tr("The group %1 was not saved: the folder %2 could not be made").arg(trimmed, QDir::toNativeSeparators(folder))});
    }
    QString file = groupFileOf(trimmed); // the same name: replaced
    if (file.isEmpty()) {
        // A new one only while the library lists them all: never kept out of sight.
        if (QDir(folder).entryList({u"*"_s + kGroupSuffix}, QDir::Files).size() >= kMaxGroupFiles) {
            return report(core::Error{core::ErrorCode::LimitExceeded,
                                      tr("The group %1 was not saved: the library already holds %2 groups, the most it lists. Remove one first")
                                          .arg(trimmed)
                                          .arg(kMaxGroupFiles)});
        }
        file = newGroupFile(trimmed);
    }
    if (auto saved = core::saveGroupFile(group, file); !saved) return report(saved.error());
    m_groupProblemsSaid.erase(file);
    qCInfo(lcUi).noquote() << "Saved the group of instruments" << trimmed << "(" << group.channels.size() << "instruments ) to" << file;
    reportMessage(tr("Saved the group %1: add it to any sound with Group at the end of the mixer").arg(trimmed), Notifications::Info);
    return true;
}

bool DocumentController::addInstrumentGroup(const QString& name)
{
    GC_ONLY_MAIN_THREAD();
    const QString trimmed = name.trimmed();
    const QString file = groupFileOf(trimmed);
    if (file.isEmpty()) {
        return report(core::Error{core::ErrorCode::FileNotFound, tr("There is no group of instruments called %1 (any more)").arg(trimmed)});
    }
    auto group = core::loadGroupFile(file);
    if (!group) return report(group.error());
    // As addChannel: the first instruments, with nothing open yet, start a setlist.
    if (!m_hasSetlist) newSetlist();
    const OneUndoStep oneStep(*this); // (after newSetlist, which clears the undo: the song made with it is one step)
    if (m_setlist.songs.empty() && !addSong()) return false;
    const auto first = core::addChannels(m_setlist, m_cursor, group->channels);
    if (!first) return report(first.error());
    // Saved on another computer, where a plugin sits in another folder: the
    // same plugin (class id) installed here plays instead (#107).
    for (const engine::RelocatedPlugin& moved : engine::relocateByClassId(m_setlist, m_engine.availablePlugins())) {
        qCInfo(lcUi).noquote() << "Plugin" << moved.name << "is not at" << moved.from << "here: playing the same plugin from" << moved.to;
    }
    commitChannels(*first);
    qCInfo(lcUi).noquote() << "Added the group of instruments" << group->name << "(" << group->channels.size() << "instruments)";
    return true;
}

QStringList DocumentController::instrumentGroups()
{
    QStringList names;
    for (const auto& entry : groupLibrary()) names << entry.second;
    std::ranges::sort(names, [](const QString& a, const QString& b) { return QString::localeAwareCompare(a, b) < 0; });
    return names;
}

bool DocumentController::removeInstrumentGroup(const QString& name)
{
    GC_ONLY_MAIN_THREAD();
    const QString trimmed = name.trimmed();
    const QString file = groupFileOf(trimmed);
    if (file.isEmpty()) {
        return report(core::Error{core::ErrorCode::FileNotFound, tr("There is no group of instruments called %1 (any more)").arg(trimmed)});
    }
    QFile removed(file);
    if (!removed.remove()) {
        return report(core::Error{core::ErrorCode::FileWriteFailed,
                                  tr("The group %1 could not be taken out of the library: %2").arg(trimmed, removed.errorString())});
    }
    m_groupNames.erase(file);
    qCInfo(lcUi).noquote() << "Removed the group of instruments" << trimmed << "(" << file << ")";
    return true;
}

bool DocumentController::removeChannel(int channel)
{
    if (auto r = core::removeChannel(m_setlist, m_cursor, channel); !r) return report(r.error());
    const core::Patch* patch = currentPatch();
    const int remaining = patch != nullptr ? static_cast<int>(patch->channels.size()) : 0;
    commitChannels(remaining == 0 ? -1 : std::min(channel, remaining - 1));
    return true;
}

bool DocumentController::moveChannel(int from, int to)
{
    const std::optional<core::ChannelId> chosen = selectedChannelId();
    const auto renamed = core::moveChannel(m_setlist, m_cursor, from, to);
    if (!renamed) return report(renamed.error());
    if (from == to) return true;
    m_engine.renameInstances(*renamed); // each strip plays on with its own (nothing reloads)
    const core::Patch* patch = currentPatch();
    int select = m_selectedChannel;
    if (chosen && patch != nullptr) {
        const auto found = std::ranges::find_if(patch->channels, [&chosen](const core::Channel& c) { return c.id == *chosen; });
        if (found != patch->channels.end()) select = static_cast<int>(found - patch->channels.begin());
    }
    commitChannels(select);
    return true;
}

bool DocumentController::addEffect(int channel, const QString& pluginId, const QString& name)
{
    if (auto r = core::addEffect(m_setlist, m_cursor, channel, core::PluginSlot{.pluginId = pluginId, .displayName = name, .bypass = false, .state = {}}); !r) {
        return report(r.error());
    }
    commitChannelField(channel, true);
    return true;
}

bool DocumentController::removeEffect(int channel, int effect)
{
    if (auto r = core::removeEffect(m_setlist, m_cursor, channel, effect); !r) return report(r.error());
    commitChannelField(channel, true);
    return true;
}

QVariantList DocumentController::otherSongsInstruments() const
{
    QVariantList list;
    std::set<QString> listed; // one entry per instance
    const core::Song* current = currentSong();
    for (std::size_t s = 0; s < m_setlist.songs.size(); ++s) {
        const core::Song& song = m_setlist.songs.at(s);
        if (current != nullptr && song.id == current->id) continue;
        for (std::size_t p = 0; p < song.patches.size(); ++p) {
            for (const core::PluginUse& use : core::pluginUses(song.id, song.patches.at(p))) {
                if (use.place != core::PluginUse::Place::Instrument || !listed.insert(use.key).second) continue;
                list.append(QVariantMap{{u"song"_s, static_cast<int>(s)},
                                        {u"patch"_s, static_cast<int>(p)},
                                        {u"channel"_s, use.channel},
                                        {u"name"_s, song.patches.at(p).channels.at(static_cast<std::size_t>(use.channel)).name},
                                        {u"plugin"_s, use.slot->displayName},
                                        {u"songName"_s, song.name}});
            }
        }
    }
    return list;
}

bool DocumentController::addSharedChannel(int song, int patch, int channel)
{
    const core::Patch* source = core::patchAt(m_setlist, core::Cursor{song, patch});
    if (source == nullptr || channel < 0 || std::cmp_greater_equal(channel, source->channels.size())
        || !source->channels.at(static_cast<std::size_t>(channel)).instrument) {
        return report(core::Error{core::ErrorCode::OutOfRange, tr("That instrument does not exist")});
    }
    // Its settings as they are now, and a link the copy shares (loaded once).
    const std::vector<QString> problems = m_engine.storePluginStates(m_setlist); // each logged
    if (!problems.empty()) reportMessage(problems.back(), Notifications::Warning);
    core::linkForSharing(m_setlist.songs.at(static_cast<std::size_t>(song)));
    const core::Channel& from = m_setlist.songs.at(static_cast<std::size_t>(song))
                                    .patches.at(static_cast<std::size_t>(patch))
                                    .channels.at(static_cast<std::size_t>(channel));
    const QString name = from.name;
    GC_IF_FAILED(from.instrument.has_value()) { return false; } // checked above
    const core::PluginSlot slot = *from.instrument;
    const auto index = core::addChannel(m_setlist, m_cursor, slot);
    if (!index) return report(index.error());
    m_engine.relinkInstances(m_setlist); // the linked song's instruments keep their loaded instances
    if (auto named = core::updateChannel(m_setlist, m_cursor, *index, [&name](core::Channel& c) { c.name = name; }); !named) {
        reportMessage(named.error().message, Notifications::Warning); // added, under the plugin's name
    }
    qCInfo(lcUi).noquote() << "Added" << name << "shared with song" << song + 1;
    commitChannels(*index);
    emit channelAdded(*index);
    return true;
}

bool DocumentController::unshareInstrument(int channel)
{
    const core::Patch* patch = currentPatch();
    if (patch == nullptr || channel < 0 || std::cmp_greater_equal(channel, patch->channels.size())) {
        return report(core::Error{core::ErrorCode::OutOfRange, tr("That channel has no instrument")});
    }
    const auto& instrument = patch->channels.at(static_cast<std::size_t>(channel)).instrument;
    if (!instrument) return report(core::Error{core::ErrorCode::OutOfRange, tr("That channel has no instrument")});
    const QString shareId = instrument->shareId;
    if (shareId.isEmpty()) return true; // already its song's own
    // Its settings as they are now go with the copy.
    const std::vector<QString> problems = m_engine.storePluginStates(m_setlist); // each logged
    if (!problems.empty()) reportMessage(problems.back(), Notifications::Warning);
    core::unlinkFromSharing(m_setlist.songs.at(static_cast<std::size_t>(m_cursor.song)), shareId);
    m_engine.relinkInstances(m_setlist); // (the last song sharing it keeps it; a new own copy loads)
    qCInfo(lcUi) << "Channel" << channel + 1 << "has its own copy of its instrument";
    commitChannelField(channel, true); // its own copy loads now (in Edit, not mid-song)
    return true;
}

int DocumentController::selectedInstrumentSongs() const
{
    const core::Patch* patch = currentPatch();
    const core::Song* song = currentSong();
    if (patch == nullptr || song == nullptr) return 0;
    const std::vector<core::PluginUse> uses = core::pluginUses(song->id, *patch);
    const auto selected = std::ranges::find_if(
        uses, [this](const core::PluginUse& use) {
            return use.channel == m_selectedChannel && use.place == core::PluginUse::Place::Instrument;
        });
    return selected != uses.end() ? static_cast<int>(core::songsUsing(m_setlist, selected->key).size()) : 0;
}

void DocumentController::keepSettingsOf(int channel, core::PluginUse::Place place, int index)
{
    const core::Patch* patch = currentPatch();
    const core::Song* song = currentSong();
    if (patch == nullptr || song == nullptr) return;
    std::set<QString> keys;
    for (const core::PluginUse& use : core::pluginUses(song->id, *patch)) {
        if (use.channel == channel && use.place == place && use.index == index) keys.insert(use.key);
    }
    if (keys.empty()) return; // switched off already: its slot has what it had
    const std::vector<QString> problems = m_engine.storePluginStatesOf(m_setlist, keys); // each logged
    if (!problems.empty()) reportMessage(problems.back(), Notifications::Warning);
}

bool DocumentController::setEffectBypass(int channel, int effect, bool bypass)
{
    if (!effectExists(channel, effect)) {
        return report(core::Error{core::ErrorCode::OutOfRange, tr("That effect does not exist")});
    }
    if (bypass) keepSettingsOf(channel, core::PluginUse::Place::Effect, effect);
    auto r = core::updateChannel(m_setlist, m_cursor, channel, [effect, bypass](core::Channel& c) {
        c.effects.at(static_cast<std::size_t>(effect)).bypass = bypass;
    });
    if (!r) return report(r.error());
    commitChannelField(channel, true); // the engine rebuilds the chain without (or with) it
    return true;
}

bool DocumentController::addMidiPlugin(int channel, const QString& pluginId, const QString& name)
{
    if (auto r = core::addMidiPlugin(m_setlist, m_cursor, channel, core::PluginSlot{.pluginId = pluginId, .displayName = name}); !r) {
        return report(r.error());
    }
    commitChannelField(channel, true);
    return true;
}

bool DocumentController::removeMidiPlugin(int channel, int index)
{
    if (auto r = core::removeMidiPlugin(m_setlist, m_cursor, channel, index); !r) return report(r.error());
    commitChannelField(channel, true);
    return true;
}

bool DocumentController::setMidiPluginBypass(int channel, int index, bool bypass)
{
    if (!midiPluginExists(channel, index)) {
        return report(core::Error{core::ErrorCode::OutOfRange, tr("That MIDI FX does not exist")});
    }
    if (bypass) keepSettingsOf(channel, core::PluginUse::Place::MidiFx, index);
    auto r = core::updateChannel(m_setlist, m_cursor, channel, [index, bypass](core::Channel& c) {
        c.midiPlugins.at(static_cast<std::size_t>(index)).bypass = bypass;
    });
    if (!r) return report(r.error());
    commitChannelField(channel, true); // the engine rebuilds the strip without (or with) it
    return true;
}

bool DocumentController::replaceMidiPlugin(int channel, int index, const QString& pluginId, const QString& name)
{
    if (!midiPluginExists(channel, index)) {
        return report(core::Error{core::ErrorCode::OutOfRange, tr("That MIDI FX does not exist")});
    }
    auto r = core::updateChannel(m_setlist, m_cursor, channel, [&](core::Channel& c) {
        c.midiPlugins.at(static_cast<std::size_t>(index)) = core::PluginSlot{.pluginId = pluginId, .displayName = name};
    });
    if (!r) return report(r.error());
    commitChannelField(channel, true);
    return true;
}

bool DocumentController::replaceEffect(int channel, int effect, const QString& pluginId, const QString& name)
{
    if (!effectExists(channel, effect)) {
        return report(core::Error{core::ErrorCode::OutOfRange, tr("That effect does not exist")});
    }
    auto r = core::updateChannel(m_setlist, m_cursor, channel, [&](core::Channel& c) {
        c.effects.at(static_cast<std::size_t>(effect)) =
            core::PluginSlot{.pluginId = pluginId, .displayName = name, .bypass = false, .state = {}};
    });
    if (!r) return report(r.error());
    commitChannelField(channel, true);
    return true;
}

bool DocumentController::setChannelInstrument(int channel, const QString& pluginId, const QString& name)
{
    auto r = core::updateChannel(m_setlist, m_cursor, channel, [&](core::Channel& c) {
        // A channel still named after its old instrument ("Piano V2", "Piano V2 2") takes the new name.
        const bool named = c.instrument && QRegularExpression(u"^%1( \\d+)?$"_s.arg(QRegularExpression::escape(c.instrument->displayName)))
                                               .match(c.name)
                                               .hasMatch();
        if (!c.instrument || named) c.name = name;
        c.instrument = core::PluginSlot{.pluginId = pluginId, .displayName = name, .bypass = false, .state = {}};
    });
    if (!r) return report(r.error());
    commitChannelField(channel, true);
    return true;
}

bool DocumentController::setChannelName(int channel, const QString& name)
{
    if (auto r = core::updateChannel(m_setlist, m_cursor, channel, [&name](core::Channel& c) { c.name = name.trimmed(); }); !r) {
        return report(r.error());
    }
    commitChannelField(channel, false);
    emit sectionsChanged(); // they show the channels' names
    return true;
}

bool DocumentController::setChannelKeyRange(int channel, int low, int high)
{
    auto r = core::updateChannel(m_setlist, m_cursor, channel, [low, high](core::Channel& c) {
        c.keyLow = low;
        c.keyHigh = high;
    });
    if (!r) return report(r.error());
    commitChannelField(channel, true);
    return true;
}

bool DocumentController::setChannelTranspose(int channel, int semitones)
{
    if (auto r = core::updateChannel(m_setlist, m_cursor, channel, [semitones](core::Channel& c) { c.transpose = semitones; });
        !r) {
        return report(r.error());
    }
    commitChannelField(channel, true);
    return true;
}

bool DocumentController::setChannelMidiChannel(int channel, int midiChannel)
{
    if (auto r = core::updateChannel(m_setlist, m_cursor, channel,
                                     [midiChannel](core::Channel& c) { c.midiChannel = midiChannel; });
        !r) {
        return report(r.error());
    }
    commitChannelField(channel, true);
    return true;
}

bool DocumentController::setChannelKeyboard(int channel, const QString& keyboard)
{
    if (auto r = core::updateChannel(m_setlist, m_cursor, channel, [&keyboard](core::Channel& c) { c.keyboard = keyboard; }); !r) {
        return report(r.error());
    }
    qCInfo(lcUi).noquote() << "Channel" << channel << "listens to" << (keyboard.isEmpty() ? u"every keyboard"_s : keyboard);
    commitChannelField(channel, true);
    return true;
}

bool DocumentController::setChannelTakes(int channel, const QString& what, bool takes)
{
    bool core::Channel::* field = what == "sustain"_L1      ? &core::Channel::takesSustain
                                  : what == "expression"_L1 ? &core::Channel::takesExpression
                                  : what == "modWheel"_L1   ? &core::Channel::takesModWheel
                                  : what == "pitchBend"_L1  ? &core::Channel::takesPitchBend
                                  : what == "aftertouch"_L1 ? &core::Channel::takesAftertouch
                                                            : nullptr;
    if (field == nullptr) {
        return report(core::Error{core::ErrorCode::InvalidData, tr("A channel cannot be set to ignore \"%1\"").arg(what)});
    }
    if (auto r = core::updateChannel(m_setlist, m_cursor, channel, [field, takes](core::Channel& c) { c.*field = takes; }); !r) {
        return report(r.error());
    }
    commitChannelField(channel, true);
    return true;
}

bool DocumentController::setChannelMidiEffect(int channel, const QString& what, int value)
{
    struct Field
    {
        int core::Channel::* member;
        int low;
        int high;
    };
    const auto make = [](int core::Channel::* member, int low, int high) {
        return std::optional(Field{.member = member, .low = low, .high = high});
    };
    const std::optional<Field> field = what == "chord"_L1        ? make(&core::Channel::chord, 0, core::kChordTriggerCount - 1)
                                       : what == "arpeggio"_L1   ? make(&core::Channel::arpeggio, 0, core::kArpPatternCount - 1)
                                       : what == "arpRate"_L1    ? make(&core::Channel::arpRate, 0, core::kArpRateCount - 1)
                                       : what == "arpOctaves"_L1 ? make(&core::Channel::arpOctaves, 1, core::kMaxArpOctaves)
                                                                 : std::nullopt;
    if (!field) return report(core::Error{core::ErrorCode::InvalidData, tr("A channel has no MIDI effect \"%1\"").arg(what)});
    if (value < field->low || value > field->high) {
        return report(core::Error{core::ErrorCode::OutOfRange,
                                  tr("%1 must be between %2 and %3").arg(what).arg(field->low).arg(field->high)});
    }
    if (auto r = core::updateChannel(m_setlist, m_cursor, channel, [&field, value](core::Channel& c) { c.*(field->member) = value; });
        !r) {
        return report(r.error());
    }
    commitChannelField(channel, true);
    return true;
}

bool DocumentController::setChannelOutput(int channel, int pair)
{
    if (pair < 0 || pair > core::limits::kMaxOutputPair) {
        return report(core::Error{core::ErrorCode::OutOfRange, tr("There are no outputs %1-%2").arg((2 * pair) + 1).arg((2 * pair) + 2)});
    }
    if (auto r = core::updateChannel(m_setlist, m_cursor, channel, [pair](core::Channel& c) { c.outputPair = pair; }); !r) {
        return report(r.error());
    }
    commitChannelField(channel, true);
    return true;
}

bool DocumentController::setChannelMidiOut(int channel, const QString& port, int midiChannel)
{
    if (midiChannel < 1 || midiChannel > 16) {
        return report(core::Error{core::ErrorCode::OutOfRange, tr("There is no MIDI channel %1 (1 to 16)").arg(midiChannel)});
    }
    auto r = core::updateChannel(m_setlist, m_cursor, channel, [&port, midiChannel](core::Channel& c) {
        c.midiOutPort = port;
        c.midiOutChannel = midiChannel;
    });
    if (!r) return report(r.error());
    commitChannelField(channel, true);
    return true;
}

bool DocumentController::setChannelVolume(int channel, double volumeDb)
{
    if (auto r = core::updateChannel(m_setlist, m_cursor, channel, [volumeDb](core::Channel& c) { c.volumeDb = volumeDb; });
        !r) {
        return report(r.error());
    }
    m_engine.setChannelVolume(currentPatch()->channels.at(static_cast<std::size_t>(channel)).id, volumeDb);
    m_coalesceKey = u"volume:%1"_s.arg(channel);
    commitChannelField(channel, false);
    return true;
}

bool DocumentController::setChannelPan(int channel, double pan)
{
    if (auto r = core::updateChannel(m_setlist, m_cursor, channel, [pan](core::Channel& c) { c.pan = pan; }); !r) {
        return report(r.error());
    }
    m_engine.setChannelPan(currentPatch()->channels.at(static_cast<std::size_t>(channel)).id, pan);
    m_coalesceKey = u"pan:%1"_s.arg(channel);
    commitChannelField(channel, false);
    return true;
}

bool DocumentController::setChannelSend(int channel, double sendDb)
{
    if (auto r = core::updateChannel(m_setlist, m_cursor, channel, [sendDb](core::Channel& c) { c.auxSendDb = sendDb; }); !r) {
        return report(r.error());
    }
    m_engine.setChannelSend(currentPatch()->channels.at(static_cast<std::size_t>(channel)).id, sendDb);
    m_coalesceKey = u"send:%1"_s.arg(channel);
    commitChannelField(channel, false);
    return true;
}

bool DocumentController::setChannelMute(int channel, bool mute)
{
    if (auto r = core::updateChannel(m_setlist, m_cursor, channel, [mute](core::Channel& c) { c.mute = mute; }); !r) {
        return report(r.error());
    }
    m_engine.setChannelMute(currentPatch()->channels.at(static_cast<std::size_t>(channel)).id, mute);
    commitChannelField(channel, false);
    return true;
}

bool DocumentController::setChannelSolo(int channel, bool solo)
{
    if (auto r = core::updateChannel(m_setlist, m_cursor, channel, [solo](core::Channel& c) { c.solo = solo; }); !r) {
        return report(r.error());
    }
    m_engine.setChannelSolo(currentPatch()->channels.at(static_cast<std::size_t>(channel)).id, solo);
    commitChannelField(channel, false);
    return true;
}

bool DocumentController::setChannelVelocityRange(int channel, int low, int high)
{
    auto r = core::updateChannel(m_setlist, m_cursor, channel, [low, high](core::Channel& c) {
        c.velocityLow = low;
        c.velocityHigh = high;
    });
    if (!r) return report(r.error());
    m_coalesceKey = u"velocity:%1"_s.arg(channel);
    commitChannelField(channel, true);
    return true;
}

bool DocumentController::addInputChannel(int inputLeft, int inputRight)
{
    // As for an instrument: the first one starts a setlist and its first song.
    if (!m_hasSetlist) newSetlist();
    const OneUndoStep oneStep(*this); // (after newSetlist, which clears the undo: the song made with it is one step)
    if (m_setlist.songs.empty() && !addSong()) return false;
    const QString name = inputRight > 0 ? tr("Input %1+%2").arg(inputLeft).arg(inputRight) : tr("Input %1").arg(inputLeft);
    const auto index = core::addInputChannel(m_setlist, m_cursor, name, inputLeft, inputRight);
    if (!index) return report(index.error());
    commitChannels(*index);
    if (m_engine.audioInputChannels() < std::max(inputLeft, inputRight)) {
        reportMessage(tr("%1 is not open: choose an input device in Settings > Audio").arg(name), Notifications::Warning);
    }
    return true;
}

bool DocumentController::setChannelInput(int channel, int inputLeft, int inputRight)
{
    auto r = core::updateChannel(m_setlist, m_cursor, channel, [inputLeft, inputRight](core::Channel& c) {
        c.inputLeft = inputLeft;
        c.inputRight = inputRight;
    });
    if (!r) return report(r.error());
    commitChannelField(channel, true);
    return true;
}

bool DocumentController::addMapping(int channel, int midiChannel, int controller, int target, quint32 parameter,
                                    const QString& parameterName)
{
    auto r = core::updateChannel(m_setlist, m_cursor, channel, [&](core::Channel& c) {
        // One knob, one parameter per plugin: a knob learned again replaces its old job there.
        std::erase_if(c.mappings, [&](const core::ControlMapping& m) {
            return m.target == target && m.midiChannel == midiChannel && m.controller == controller;
        });
        c.mappings.push_back(core::ControlMapping{.midiChannel = midiChannel,
                                                  .controller = controller,
                                                  .target = target,
                                                  .parameter = parameter,
                                                  .parameterName = parameterName,
                                                  .minimum = 0.0,
                                                  .maximum = 1.0});
    });
    if (!r) return report(r.error());
    commitChannelField(channel, true);
    qCInfo(lcUi).noquote() << "Knob CC" << controller << "(channel" << (midiChannel == 0 ? u"any"_s : QString::number(midiChannel))
                           << ") now moves" << parameterName;
    return true;
}

bool DocumentController::removeMapping(int channel, int mapping)
{
    auto r = core::updateChannel(m_setlist, m_cursor, channel, [mapping](core::Channel& c) {
        if (mapping >= 0 && std::cmp_less(mapping, c.mappings.size())) {
            c.mappings.erase(c.mappings.begin() + mapping);
        }
    });
    if (!r) return report(r.error());
    commitChannelField(channel, true);
    return true;
}

bool DocumentController::setMappingRange(int channel, int mapping, double minimum, double maximum)
{
    const core::Patch* patch = currentPatch();
    if (patch == nullptr || channel < 0 || std::cmp_greater_equal(channel, patch->channels.size()) || mapping < 0 ||
        std::cmp_greater_equal(mapping, patch->channels.at(static_cast<std::size_t>(channel)).mappings.size())) {
        return report(core::Error{core::ErrorCode::OutOfRange, tr("That knob mapping does not exist")});
    }
    auto r = core::updateChannel(m_setlist, m_cursor, channel, [mapping, minimum, maximum](core::Channel& c) {
        core::ControlMapping& m = c.mappings.at(static_cast<std::size_t>(mapping));
        m.minimum = minimum;
        m.maximum = maximum;
    });
    if (!r) return report(r.error());
    m_coalesceKey = u"mapping:%1:%2"_s.arg(channel).arg(mapping);
    commitChannelField(channel, true);
    return true;
}

bool DocumentController::setMappingCurve(int channel, int mapping, int curve)
{
    if (curve < 0 || curve >= core::kKnobCurveCount) {
        return report(core::Error{core::ErrorCode::OutOfRange, tr("There is no knob curve %1").arg(curve)});
    }
    return updateMapping(channel, mapping, [curve](core::ControlMapping& m) { m.curve = curve; });
}

bool DocumentController::setMappingPickup(int channel, int mapping, bool pickup)
{
    return updateMapping(channel, mapping, [pickup](core::ControlMapping& m) { m.pickup = pickup; });
}

bool DocumentController::updateMapping(int channel, int mapping, const std::function<void(core::ControlMapping&)>& change)
{
    const core::Patch* patch = currentPatch();
    if (patch == nullptr || channel < 0 || std::cmp_greater_equal(channel, patch->channels.size()) || mapping < 0 ||
        std::cmp_greater_equal(mapping, patch->channels.at(static_cast<std::size_t>(channel)).mappings.size())) {
        return report(core::Error{core::ErrorCode::OutOfRange, tr("That knob mapping does not exist")});
    }
    auto r = core::updateChannel(m_setlist, m_cursor, channel,
                                 [mapping, &change](core::Channel& c) { change(c.mappings.at(static_cast<std::size_t>(mapping))); });
    if (!r) return report(r.error());
    commitChannelField(channel, true);
    return true;
}

QVariantList DocumentController::mappings(int channel) const
{
    QVariantList list;
    const core::Patch* patch = currentPatch();
    if (patch == nullptr || channel < 0 || std::cmp_greater_equal(channel, patch->channels.size())) return list;
    const core::Channel& c = patch->channels.at(static_cast<std::size_t>(channel));
    for (const core::ControlMapping& m : c.mappings) {
        QString targetName;
        if (m.target < 0) targetName = c.instrument ? c.instrument->displayName : tr("Instrument");
        else if (std::cmp_less(m.target, c.effects.size())) targetName = c.effects.at(static_cast<std::size_t>(m.target)).displayName;
        list << QVariantMap{{u"midiChannel"_s, m.midiChannel}, {u"controller"_s, m.controller},
                            {u"target"_s, m.target},           {u"targetName"_s, targetName},
                            {u"parameter"_s, m.parameter},     {u"parameterName"_s, m.parameterName},
                            {u"minimum"_s, m.minimum},         {u"maximum"_s, m.maximum},
                            {u"curve"_s, m.curve},             {u"pickup"_s, m.pickup}};
    }
    return list;
}

void DocumentController::editChannel(int channel, const QString& page)
{
    const core::Patch* patch = currentPatch();
    if (patch == nullptr || channel < 0 || std::cmp_greater_equal(channel, patch->channels.size())) return;
    setSelectedChannel(channel);
    emit channelEditRequested(channel, page);
}

// ---------------------------------------------------------------- song tempo and backing track

const core::Song* DocumentController::currentSong() const
{
    const int song = m_cursor.song;
    return song >= 0 && std::cmp_less(song, m_setlist.songs.size()) ? &m_setlist.songs.at(static_cast<std::size_t>(song))
                                                                   : nullptr;
}

int DocumentController::songTimeNumerator() const
{
    const core::Song* song = currentSong();
    return song != nullptr ? song->timeNumerator : 4;
}

int DocumentController::songTimeDenominator() const
{
    const core::Song* song = currentSong();
    return song != nullptr ? song->timeDenominator : 4;
}

bool DocumentController::songSwitchEarly() const
{
    const core::Song* song = currentSong();
    return song != nullptr && song->switchEarly;
}

bool DocumentController::setSongTimeSignature(int song, int numerator, int denominator)
{
    if (auto r = core::setSongTimeSignature(m_setlist, song, numerator, denominator); !r) return report(r.error());
    setDirty(true);
    if (song == m_cursor.song) {
        applyCurrentSongToEngine();
        applySectionsToEngine();
    }
    emit songChanged();
    return true;
}

bool DocumentController::setSongSwitchEarly(int song, bool early)
{
    if (auto r = core::setSongSwitchEarly(m_setlist, song, early); !r) return report(r.error());
    setDirty(true);
    if (song == m_cursor.song) applySectionsToEngine();
    emit songChanged();
    return true;
}

int DocumentController::chordLine(int step) const
{
    if (step < 0 || std::cmp_greater_equal(step, m_chordLines.size())) return -1;
    return m_chordLines.at(static_cast<std::size_t>(step));
}

bool DocumentController::songLoopSync() const
{
    const core::Song* song = currentSong();
    return song == nullptr || song->loopSync;
}

bool DocumentController::setSongLoopSync(int song, bool sync)
{
    if (auto r = core::setSongLoopSync(m_setlist, song, sync); !r) return report(r.error());
    setDirty(true);
    if (song == m_cursor.song) m_engine.setLoopSync(sync);
    emit songChanged();
    return true;
}

int DocumentController::songLoopBars() const
{
    const core::Song* song = currentSong();
    return song != nullptr ? song->loopBars : 4;
}

bool DocumentController::setSongLoopBars(int song, int bars)
{
    if (auto r = core::setSongLoopBars(m_setlist, song, bars); !r) return report(r.error());
    setDirty(true);
    if (song == m_cursor.song) m_engine.setLoopBars(bars);
    emit songChanged();
    return true;
}

bool DocumentController::setLoopControls(const core::LoopControls& controls)
{
    if (!m_hasSetlist) {
        return report(core::Error{core::ErrorCode::OutOfRange, tr("Start or open a setlist first")});
    }
    if (auto r = core::setLoopControls(m_setlist, controls); !r) return report(r.error());
    setDirty(true);
    applyLoopControlsToEngine();
    emit loopControlsChanged();
    return true;
}

bool DocumentController::setPanelControls(const core::PanelControls& controls)
{
    if (!m_hasSetlist) {
        return report(core::Error{core::ErrorCode::OutOfRange, tr("Start or open a setlist first")});
    }
    if (auto r = core::setPanelControls(m_setlist, controls); !r) return report(r.error());
    setDirty(true);
    applyPanelControlsToEngine();
    emit panelControlsChanged();
    return true;
}

void DocumentController::applyPanelControlsToEngine()
{
    const auto trigger = [](const core::LearnedControl& c) {
        if (!c.isSet()) return engine::MidiTrigger{};
        return engine::MidiTrigger{.kind = static_cast<engine::MidiTrigger::Kind>(c.kind),
                                   .channel = static_cast<uint8_t>(c.channel - 1),
                                   .number = static_cast<uint8_t>(c.number)};
    };
    static_assert(engine::kPanelSounds == static_cast<int>(core::PanelControls::kSounds), "a panel slot per sound button");
    static_assert(engine::kPanelParts == static_cast<int>(core::PanelControls::kParts), "a panel slot per part button");
    engine::PanelTriggers triggers;
    std::ranges::transform(m_setlist.panelControls.sounds, triggers.sounds.begin(), trigger);
    std::ranges::transform(m_setlist.panelControls.parts, triggers.parts.begin(), trigger);
    m_engine.setPanelControls(triggers);
}

static_assert(engine::kAppKnobStrips == static_cast<int>(core::MixerControls::kStrips), "a knob slot per mixer control");

core::LearnedControl* DocumentController::mixerKnob(core::MixerControls& controls, int slot)
{
    constexpr int kStrips = static_cast<int>(core::MixerControls::kStrips);
    if (slot == 0) return &controls.master;
    if (slot >= 1 && slot <= kStrips) return &controls.volume.at(static_cast<std::size_t>(slot - 1));
    if (slot > kStrips && slot <= 2 * kStrips) return &controls.pan.at(static_cast<std::size_t>(slot - 1 - kStrips));
    return nullptr;
}

bool DocumentController::setMixerKnob(int slot, int midiChannel, int controller)
{
    core::MixerControls controls = m_setlist.mixerControls;
    core::LearnedControl* knob = mixerKnob(controls, slot);
    if (knob == nullptr) {
        return report(core::Error{core::ErrorCode::OutOfRange, tr("There is no mixer control %1 to learn a knob for").arg(slot)});
    }
    const core::LearnedControl learned{.kind = 0xB0, .channel = midiChannel, .number = controller};
    // One knob, one job.
    for (int other = 0; other <= 2 * static_cast<int>(core::MixerControls::kStrips); ++other) {
        if (core::LearnedControl* taken = mixerKnob(controls, other); *taken == learned) *taken = {};
    }
    *knob = learned;
    if (!m_hasSetlist) return report(core::Error{core::ErrorCode::OutOfRange, tr("Start or open a setlist first")});
    if (auto r = core::setMixerControls(m_setlist, controls); !r) return report(r.error());
    setDirty(true);
    applyMixerControlsToEngine();
    emit mixerControlsChanged();
    qCInfo(lcUi).noquote() << "Knob CC" << controller << "(channel" << midiChannel << ") learned for mixer control" << slot;
    return true;
}

bool DocumentController::forgetMixerKnob(int slot)
{
    core::MixerControls controls = m_setlist.mixerControls;
    core::LearnedControl* knob = mixerKnob(controls, slot);
    if (knob == nullptr) {
        return report(core::Error{core::ErrorCode::OutOfRange, tr("There is no mixer control %1").arg(slot)});
    }
    if (!knob->isSet()) return true;
    *knob = {};
    if (auto r = core::setMixerControls(m_setlist, controls); !r) return report(r.error());
    setDirty(true);
    applyMixerControlsToEngine();
    emit mixerControlsChanged();
    return true;
}

QString DocumentController::mixerKnobName(int slot) const
{
    core::MixerControls controls = m_setlist.mixerControls;
    const core::LearnedControl* knob = mixerKnob(controls, slot);
    if (knob == nullptr || !knob->isSet()) return {};
    return tr("CC %1 (channel %2)").arg(knob->number).arg(knob->channel);
}

void DocumentController::applyMixerControlsToEngine()
{
    engine::AppKnobs knobs{};
    core::MixerControls controls = m_setlist.mixerControls;
    for (int slot = 0; slot < engine::kAppKnobCount; ++slot) {
        const core::LearnedControl* knob = mixerKnob(controls, slot);
        if (knob == nullptr || !knob->isSet()) continue;
        knobs.at(static_cast<std::size_t>(slot)) = engine::MidiTrigger{.kind = engine::MidiTrigger::ControlChange,
                                                                        .channel = static_cast<uint8_t>(knob->channel - 1),
                                                                        .number = static_cast<uint8_t>(knob->number)};
    }
    m_engine.setAppKnobs(knobs);
}

void DocumentController::applyLoopControlsToEngine()
{
    const auto trigger = [](const core::LearnedControl& c) {
        if (!c.isSet()) return engine::MidiTrigger{};
        return engine::MidiTrigger{.kind = static_cast<engine::MidiTrigger::Kind>(c.kind),
                                   .channel = static_cast<uint8_t>(c.channel - 1),
                                   .number = static_cast<uint8_t>(c.number)};
    };
    const core::LoopControls& controls = m_setlist.loopControls;
    engine::LoopTriggers buttons{};
    std::ranges::transform(controls.buttons, buttons.begin(), trigger);
    m_engine.setLoopControls(buttons, engine::SelectorKnob{.knob = trigger(controls.selector),
                                                           .mode = static_cast<engine::SelectorKnob::Mode>(controls.selectorMode)});
}

QVariantList DocumentController::currentSections() const
{
    const core::Song* song = currentSong();
    const core::Patch* patch = currentPatch();
    if (song == nullptr || patch == nullptr) return {};
    QVariantList list;
    int index = 0;
    for (const core::ResolvedSection& section : core::resolveSections(*song, *patch, selectedChannelId())) {
        QVariantList channels;
        for (const core::ChannelId& id : section.live) {
            const auto it = std::ranges::find_if(patch->channels, [&id](const core::Channel& c) { return c.id == id; });
            if (it == patch->channels.end()) continue;
            channels << QVariantMap{{u"channel"_s, static_cast<int>(it - patch->channels.begin())}, {u"name"_s, it->name}};
        }
        // The patch's other instruments, for [+].
        QVariantList choices;
        for (std::size_t c = 0; c < patch->channels.size(); ++c) {
            const core::Channel& channel = patch->channels.at(c);
            if (!channel.instrument || std::ranges::find(section.live, channel.id) != section.live.end()) continue;
            choices << QVariantMap{{u"channel"_s, static_cast<int>(c)}, {u"name"_s, channel.name}};
        }
        list << QVariantMap{{u"index"_s, index++},
                            {u"choices"_s, choices},
                            {u"name"_s, section.chart.name},
                            {u"label"_s, section.chart.label},
                            {u"bars"_s, section.bars},
                            {u"guessed"_s, section.guessed},
                            {u"assigned"_s, section.assigned},
                            {u"channels"_s, channels}};
    }
    return list;
}

QVariantList DocumentController::sectionChoices(int section) const
{
    const QVariantList sections = currentSections();
    return section >= 0 && section < sections.size() ? sections.at(section).toMap().value(u"choices"_s).toList()
                                                     : QVariantList{};
}

std::optional<std::vector<core::ChannelId>> DocumentController::sectionLive(int section) const
{
    const core::Song* song = currentSong();
    const core::Patch* patch = currentPatch();
    if (song == nullptr || patch == nullptr) return std::nullopt;
    const auto sections = core::resolveSections(*song, *patch, selectedChannelId());
    if (section < 0 || std::cmp_greater_equal(section, sections.size())) return std::nullopt;
    return sections.at(static_cast<std::size_t>(section)).live;
}

bool DocumentController::storeSection(int section, const std::function<void(core::SectionSetup&)>& edit)
{
    const core::Song* song = currentSong();
    const core::Patch* patch = currentPatch();
    const auto sections = song != nullptr && patch != nullptr ? core::resolveSections(*song, *patch, selectedChannelId())
                                                              : std::vector<core::ResolvedSection>{};
    if (section < 0 || std::cmp_greater_equal(section, sections.size())) {
        return report(core::Error{core::ErrorCode::OutOfRange, tr("Section %1 does not exist in this song's chart").arg(section + 1)});
    }
    const core::ChartSection& chart = sections.at(static_cast<std::size_t>(section)).chart;
    core::SectionSetup setup{.name = chart.name, .occurrence = chart.occurrence, .bars = 0, .assigned = false, .channels = {}};
    if (const core::SectionSetup* stored = core::findSectionSetup(*song, chart)) setup = *stored;
    edit(setup);
    if (auto r = core::setSectionSetup(m_setlist, m_cursor.song, setup); !r) return report(r.error());
    setDirty(true);
    applySectionsToEngine();
    return true;
}

bool DocumentController::addSectionChannel(int section, int channel)
{
    const core::Patch* patch = currentPatch();
    if (patch == nullptr || channel < 0 || std::cmp_greater_equal(channel, patch->channels.size())) {
        return report(core::Error{core::ErrorCode::OutOfRange, tr("Channel %1 does not exist in this patch").arg(channel + 1)});
    }
    const core::ChannelId id = patch->channels.at(static_cast<std::size_t>(channel)).id;
    std::optional<std::vector<core::ChannelId>> live = sectionLive(section);
    if (!live) return storeSection(section, {}); // reports it
    if (std::ranges::find(*live, id) != live->end()) return true; // already plays there
    live->push_back(id);
    return storeSection(section, [&live](core::SectionSetup& setup) {
        setup.assigned = true;
        setup.channels = *live;
    });
}

bool DocumentController::removeSectionChannel(int section, int channel)
{
    const core::Patch* patch = currentPatch();
    if (patch == nullptr || channel < 0 || std::cmp_greater_equal(channel, patch->channels.size())) {
        return report(core::Error{core::ErrorCode::OutOfRange, tr("Channel %1 does not exist in this patch").arg(channel + 1)});
    }
    std::optional<std::vector<core::ChannelId>> live = sectionLive(section);
    if (!live) return storeSection(section, {}); // reports it
    std::erase(*live, patch->channels.at(static_cast<std::size_t>(channel)).id);
    return storeSection(section, [&live](core::SectionSetup& setup) {
        setup.assigned = true; // none left: a silent section
        setup.channels = *live;
    });
}

bool DocumentController::setSectionBars(int section, int bars)
{
    if (bars < 1 || bars > core::limits::kMaxSectionBars) {
        return report(core::Error{core::ErrorCode::OutOfRange,
                                  tr("A section is 1 to %1 bars long").arg(core::limits::kMaxSectionBars)});
    }
    m_coalesceKey = u"bars:%1"_s.arg(section);
    return storeSection(section, [bars](core::SectionSetup& setup) { setup.bars = bars; });
}

void DocumentController::playSong()
{
    if (m_sectionCount == 0) {
        const QString message = tr("This song has nothing to play yet: add its chords to the chart (and section titles "
                                   "like Verse or Chorus to change sounds at each part)");
        qCInfo(lcUi).noquote() << message;
        reportMessage(message, Notifications::Info);
        return;
    }
    const int from = std::clamp(m_engine.songPosition().section, 0, m_sectionCount - 1);
    m_engine.playSong(from, m_engine.clickOn()); // the click counts in when it is on
}

void DocumentController::stopSong()
{
    m_engine.stopSong();
    m_engine.stopAllLoops(); // they are kept: Play on a loop starts it again
}

void DocumentController::selectSection(int section)
{
    if (section < 0 || section >= m_sectionCount) {
        report(core::Error{core::ErrorCode::OutOfRange, tr("Section %1 does not exist in this song's chart").arg(section + 1)});
        return;
    }
    m_engine.jumpToSection(section);
}

void DocumentController::selectFlowPart(int place)
{
    const QVariantList flow = songFlow();
    if (place < 0 || place >= flow.size()) {
        report(core::Error{core::ErrorCode::OutOfRange, tr("The song's flow has no part %1 (it has %2)").arg(place + 1).arg(flow.size())});
        return;
    }
    const int section = flow.at(place).toMap().value(u"section"_s).toInt();
    if (section < 0 || section >= m_sectionCount) {
        report(core::Error{core::ErrorCode::OutOfRange,
                           tr("\"%1\" is not a section of this song's chart any more").arg(flow.at(place).toMap().value(u"name"_s).toString())});
        return;
    }
    // That part, from the next bar line (stopped: now).
    if (const auto at = std::ranges::find(m_timelinePlaces, place); at != m_timelinePlaces.end()) {
        m_engine.queuePart(static_cast<int>(at - m_timelinePlaces.begin()));
        return;
    }
    m_engine.jumpToSection(section);
}

void DocumentController::nextSection()
{
    if (m_sectionCount == 0) return; // a pedal pressed in a song without sections: nothing to move to
    const int next = m_engine.songPosition().section + 1;
    if (next >= m_sectionCount) {
        qCInfo(lcUi) << "Next section: already at the last one";
        return;
    }
    m_engine.jumpToSection(next);
}

std::optional<core::ChannelId> DocumentController::selectedChannelId() const
{
    const core::Patch* patch = currentPatch();
    if (patch == nullptr || m_selectedChannel < 0 || std::cmp_greater_equal(m_selectedChannel, patch->channels.size())) {
        return std::nullopt;
    }
    return patch->channels.at(static_cast<std::size_t>(m_selectedChannel)).id;
}

engine::SongSections DocumentController::songSections() const
{
    const core::Song* song = currentSong();
    const core::Patch* patch = currentPatch();
    engine::SongSections sections;
    if (song == nullptr || patch == nullptr) return sections;
    const std::optional<core::ChannelId> selected = selectedChannelId();
    sections.patch = patch->id;
    sections.selected = selected;
    sections.switchEarly = song->switchEarly;
    sections.unsectioned = core::unsectionedLive(*patch, selected);
    const std::vector<core::ResolvedSection> resolved = core::resolveSections(*song, *patch, selected);
    std::ranges::transform(resolved, std::back_inserter(sections.sections), [](const core::ResolvedSection& section) {
        return engine::SongSections::Section{.bars = section.bars, .live = section.live};
    });
    // No section titles, on the timeline: the whole song is one part.
    if (const int bars = unsectionedBars(); resolved.empty() && bars > 0) {
        sections.sections.push_back(engine::SongSections::Section{.bars = bars, .live = core::defaultLive(*patch, selected)});
    }
    // The timeline: the flow's parts (each a section), else each section once.
    std::vector<core::ChartSection> charted;
    std::ranges::transform(resolved, std::back_inserter(charted), &core::ResolvedSection::chart);
    for (const core::SectionRef& ref : song->flow) {
        if (const int s = core::sectionIndexOf(charted, ref); s >= 0) sections.parts.push_back(s);
    }
    return sections;
}

std::vector<int> DocumentController::timelinePlaces() const
{
    // Per timeline part, its place in songFlow() (the parts naming no section are not parts).
    const core::Song* song = currentSong();
    std::vector<int> places;
    if (song == nullptr) return places;
    const std::vector<core::ChartSection> sections = core::chartSections(core::parseChordPro(song->chart));
    if (sections.empty()) {
        if (unsectionedBars() > 0) places.push_back(-1); // the one part: the chords before any title
        return places;
    }
    if (song->flow.empty()) {
        for (int s = 0; std::cmp_less(s, sections.size()); ++s) places.push_back(s);
        return places;
    }
    for (int place = 0; std::cmp_less(place, song->flow.size()); ++place) {
        if (core::sectionIndexOf(sections, song->flow.at(static_cast<std::size_t>(place))) >= 0) places.push_back(place);
    }
    return places;
}

int DocumentController::unsectionedBars() const
{
    const core::Song* song = currentSong();
    if (song == nullptr) return 0;
    const core::Chart chart = core::parseChordPro(song->chart);
    if (!core::chartSections(chart).empty()) return 0;
    const auto chords = static_cast<int>(core::buildSongMap(chart, {}, false).steps.size());
    return std::clamp(chords, 0, core::limits::kMaxSectionBars);
}

bool DocumentController::onTimeline() const
{
    return currentSong() != nullptr && m_sectionCount > 0;
}

int DocumentController::timelinePlace(int part) const
{
    return part >= 0 && std::cmp_less(part, m_timelinePlaces.size()) ? m_timelinePlaces.at(static_cast<std::size_t>(part)) : -1;
}

int DocumentController::timelineStep(int part, double quarter) const
{
    if (part < 0 || std::cmp_greater_equal(part, m_timelineSteps.size())) return -1;
    int step = -1;
    for (const auto& [start, index] : m_timelineSteps.at(static_cast<std::size_t>(part))) {
        if (start > quarter + 1e-9) break;
        step = index;
    }
    return step;
}

void DocumentController::nextPart()
{
    if (!onTimeline()) {
        nextSection();
        return;
    }
    // Playing: on at the next bar line. Stopped: the next part of the flow is where Play starts.
    const engine::SongPosition at = m_engine.songPosition();
    if (at.playing) {
        m_engine.queueNextPart();
        return;
    }
    const int next = at.part + 1; // (none in force: the first)
    if (std::cmp_greater_equal(next, m_timelinePlaces.size())) {
        qCInfo(lcUi) << "Next part: already at the last one";
        return;
    }
    m_engine.queuePart(next);
}

void DocumentController::previousPart()
{
    if (!onTimeline()) {
        const int section = m_engine.songPosition().section;
        if (m_sectionCount > 0) m_engine.jumpToSection(std::max(section - 1, 0));
        return;
    }
    // The part before (playing: at the next bar line); at the first, its start again.
    m_engine.queuePart(std::max(m_engine.songPosition().part - 1, 0));
}

void DocumentController::repeatPart()
{
    if (!onTimeline() || !m_engine.songPosition().playing) {
        qCInfo(lcUi) << "Repeat part: the song's timeline is not playing";
        return;
    }
    m_engine.repeatPart();
}

void DocumentController::holdPart()
{
    if (!onTimeline() || !m_engine.songPosition().playing) {
        qCInfo(lcUi) << "Hold part: the song's timeline is not playing";
        return;
    }
    m_engine.toggleHoldPart();
}

void DocumentController::stopAtEndOfPart()
{
    if (!onTimeline() || !m_engine.songPosition().playing) {
        qCInfo(lcUi) << "Stop at the end of the part: the song's timeline is not playing";
        return;
    }
    m_engine.toggleStopAtEndOfPart();
}

void DocumentController::playSongFromTop()
{
    if (m_sectionCount == 0) {
        playSong(); // (says why it cannot)
        return;
    }
    m_engine.playSong(-1, m_engine.clickOn()); // (-1: its first part)
}

int DocumentController::playMode() const
{
    const core::Patch* patch = currentPatch();
    return patch != nullptr ? static_cast<int>(patch->playMode) : static_cast<int>(core::PlayMode::All);
}

QVariantList DocumentController::externalPrograms() const
{
    QVariantList list;
    const core::Patch* patch = currentPatch();
    if (patch == nullptr) return list;
    for (const core::ExternalProgram& p : patch->externalPrograms) {
        list << QVariantMap{{u"port"_s, p.port}, {u"midiChannel"_s, p.midiChannel}, {u"program"_s, p.program}, {u"bank"_s, p.bank}};
    }
    return list;
}

bool DocumentController::setExternalPrograms(const QVariantList& programs)
{
    std::vector<core::ExternalProgram> list;
    for (const QVariant& item : programs) {
        const QVariantMap m = item.toMap();
        list.push_back(core::ExternalProgram{.port = m.value(u"port"_s).toString(),
                                             .midiChannel = m.value(u"midiChannel"_s, 1).toInt(),
                                             .program = m.value(u"program"_s, 0).toInt(),
                                             .bank = m.value(u"bank"_s, -1).toInt()});
    }
    if (auto r = core::setExternalPrograms(m_setlist, m_cursor, list); !r) return report(r.error());
    setDirty(true);
    applyCurrentPatchToEngine(); // sent now: the player hears the synth's new sound
    emit currentChanged();
    return true;
}

QStringList DocumentController::midiOutputs() const
{
    return m_engine.midiOutputs();
}

bool DocumentController::setPlayMode(int mode)
{
    if (mode != static_cast<int>(core::PlayMode::All) && mode != static_cast<int>(core::PlayMode::Selected)) {
        return report(core::Error{core::ErrorCode::OutOfRange,
                                  tr("A sound plays every instrument (0) or the selected one (1), not %1").arg(mode)});
    }
    if (mode == playMode()) return true;
    if (auto r = core::setPatchPlayMode(m_setlist, m_cursor, static_cast<core::PlayMode>(mode)); !r) return report(r.error());
    // One at a time with nothing selected: its first instrument.
    if (mode == static_cast<int>(core::PlayMode::Selected) && m_selectedChannel < 0) resetSelectedChannel();
    setDirty(true);
    m_engine.setSongSections(songSections());
    emit playModeChanged();
    emit sectionsChanged(); // (what each section plays)
    return true;
}

QString DocumentController::silentReason(int index) const
{
    const core::Patch* patch = currentPatch();
    if (patch == nullptr || index < 0 || std::cmp_greater_equal(index, patch->channels.size())) return {};
    const core::Channel& channel = patch->channels.at(static_cast<std::size_t>(index));
    if (!channel.instrument) return {}; // (an audio input: not played from the keys)
    if (channel.mute) return tr("Muted");
    const bool otherSolo = std::ranges::any_of(patch->channels, [](const core::Channel& c) { return c.solo; }) && !channel.solo;
    if (otherSolo) return tr("Another channel is soloed");
    const engine::SongSections sections = songSections();
    const int section = m_engine.songPosition().section;
    if (section >= 0 && std::cmp_less(section, sections.sections.size())) {
        const auto& live = sections.sections.at(static_cast<std::size_t>(section)).live;
        if (std::ranges::find(live, channel.id) != live.end()) return {};
        const QVariantList shown = currentSections();
        const QString name = shown.at(section).toMap().value(u"label"_s).toString();
        if (patch->playMode == core::PlayMode::Selected && m_selectedChannel != index) {
            return tr("One at a time: %1 plays the selected instrument. Click this strip to play it").arg(name);
        }
        return tr("Not in %1: add it to that section to hear it there").arg(name);
    }
    if (sections.unsectioned && std::ranges::find(*sections.unsectioned, channel.id) == sections.unsectioned->end()) {
        return tr("One at a time: click this strip to play it");
    }
    return {};
}

void DocumentController::applySectionsToEngine()
{
    const core::Song* song = currentSong();
    const engine::SongSections sections = songSections();
    const core::SongId songId = song != nullptr ? song->id : core::SongId{};
    const bool newSong = songId != m_sectionsSong;
    if (newSong) {
        m_engine.stopSong();
        m_engine.clearAllLoops(); // loops belong to the song they were played in
    }
    m_engine.setSongSections(sections);
    m_sectionCount = static_cast<int>(sections.sections.size());
    // A new song starts at its beginning.
    if (newSong && m_sectionCount > 0) m_engine.jumpToSection(0);
    // The song's chords in playing order, a step each (the same chord twice:
    // two steps), lit along the timeline.
    const core::Chart chart = song != nullptr ? core::parseChordPro(song->chart) : core::Chart{};
    m_songMap = song != nullptr ? core::buildSongMap(chart, song->flow, false) : core::SongMap{};
    // Too many chords (or sections) to light: said once (not on every edit).
    if (m_songMap.tooLong && (newSong || !m_chordsTooMany)) {
        const QString message = tr("\"%1\" has too many chords to light along its timeline (more than %2 with its "
                                   "repeats played out, or more than %3 sections): its parts still play")
                                    .arg(song->name)
                                    .arg(core::limits::kMaxFollowSteps)
                                    .arg(core::limits::kMaxSectionsPerSong);
        qCWarning(lcUi).noquote() << message;
        reportMessage(message, Notifications::Warning);
    }
    m_chordsTooMany = m_songMap.tooLong;
    if (!m_songMap.followable()) m_songMap = {};
    // The timeline: each part's chords for their bars, as Practice plays them
    // (core::chordLengths: as the chart writes them, else sharing the part's
    // bars on the bar lines or beats).
    m_timelinePlaces = timelinePlaces();
    m_timelineSteps.assign(m_timelinePlaces.size(), {});
    const int numerator = song != nullptr && song->timeNumerator > 0 ? song->timeNumerator : 4;
    const double quartersPerBar = song != nullptr && song->timeDenominator > 0 ? song->timeNumerator * 4.0 / song->timeDenominator : 4.0;
    std::vector<int> sectionBars;
    sectionBars.reserve(sections.sections.size());
    std::ranges::transform(sections.sections, std::back_inserter(sectionBars), [](const auto& s) { return s.bars; });
    const std::vector<double> beats = core::chordLengths(m_songMap, sectionBars, numerator);
    const double quartersPerBeat = quartersPerBar / numerator;
    for (std::size_t part = 0; part < m_timelinePlaces.size(); ++part) {
        const auto mapPart = std::ranges::find(m_songMap.partFlow, m_timelinePlaces.at(part));
        if (mapPart == m_songMap.partFlow.end()) continue; // (no chords there)
        const auto index = static_cast<std::size_t>(mapPart - m_songMap.partFlow.begin());
        const int first = m_songMap.partStarts.at(index);
        const int last = index + 1 < m_songMap.partStarts.size() ? m_songMap.partStarts.at(index + 1) : static_cast<int>(m_songMap.steps.size());
        const int section = sections.parts.empty() ? static_cast<int>(part) : sections.parts.at(part);
        const int bars = section >= 0 && std::cmp_less(section, sections.sections.size()) ? sections.sections.at(static_cast<std::size_t>(section)).bars : 1;
        // (Longer than the part plays, a section without its bars set: squeezed into it, so each still lights.)
        double written = 0.0;
        for (int step = first; step < last; ++step) written += beats.at(static_cast<std::size_t>(step)) * quartersPerBeat;
        const double partLength = std::max(bars, 1) * quartersPerBar;
        const double scale = written > partLength + 1e-9 ? partLength / written : 1.0;
        double at = 0.0;
        for (int step = first; step < last; ++step) {
            m_timelineSteps.at(part).emplace_back(at, step);
            at += beats.at(static_cast<std::size_t>(step)) * quartersPerBeat * scale;
        }
    }
    // Where each chord is shown, worked out once here (not on every chord
    // lit: a long chart takes a while to read).
    m_chordLines.clear();
    if (!m_songMap.steps.empty()) {
        // chartLines() leaves out directives and section ends.
        std::vector<int> shownAt(chart.lines.size() + 1, 0);
        for (std::size_t i = 0; i < chart.lines.size(); ++i) {
            const auto kind = chart.lines.at(i).kind;
            const bool shown = kind != core::ChartLine::Kind::Meta && kind != core::ChartLine::Kind::SectionEnd;
            shownAt.at(i + 1) = shownAt.at(i) + (shown ? 1 : 0);
        }
        m_chordLines.reserve(m_songMap.steps.size());
        for (const core::SongStep& step : m_songMap.steps) {
            const int line = step.places.front().first;
            m_chordLines.push_back(line >= 0 && std::cmp_less(line, shownAt.size()) ? shownAt.at(static_cast<std::size_t>(line)) : -1);
        }
    }
    m_sectionsSong = songId;
    emit sectionsChanged();
}

double DocumentController::songTempo() const
{
    const core::Song* song = currentSong();
    return song != nullptr ? song->tempo : 0.0;
}

QString DocumentController::songBackingTrack() const
{
    const core::Song* song = currentSong();
    return song != nullptr ? song->backingTrack : QString();
}

QString DocumentController::songBackingTrackOf(int song) const
{
    if (song < 0 || std::cmp_greater_equal(song, m_setlist.songs.size())) return {};
    return m_setlist.songs.at(static_cast<std::size_t>(song)).backingTrack;
}

bool DocumentController::setSongTempo(int song, double bpm)
{
    if (song < 0 || std::cmp_greater_equal(song, m_setlist.songs.size())) {
        return report(core::Error{core::ErrorCode::OutOfRange, tr("That song does not exist")});
    }
    const QString key = m_setlist.songs.at(static_cast<std::size_t>(song)).key;
    if (auto r = core::setSongKeyAndTempo(m_setlist, song, key, bpm); !r) return report(r.error());
    m_coalesceKey = u"tempo:%1"_s.arg(song);
    setDirty(true);
    if (song == m_cursor.song) applyCurrentSongToEngine();
    emit songChanged();
    return true;
}

bool DocumentController::setSongBackingTrack(int song, const QUrl& file)
{
    if (song < 0 || std::cmp_greater_equal(song, m_setlist.songs.size())) {
        return report(core::Error{core::ErrorCode::OutOfRange, tr("That song does not exist")});
    }
    QString fileName;
    if (!file.isEmpty()) {
        auto copied = copyIntoSetlistFolder(file);
        if (!copied) return report(copied.error());
        fileName = *copied;
    }
    if (auto r = core::setSongBackingTrack(m_setlist, song, fileName); !r) return report(r.error());
    setDirty(true);
    if (song == m_cursor.song) applyCurrentSongToEngine();
    emit songChanged();
    return true;
}

core::Result<QString> DocumentController::copyIntoSetlistFolder(const QUrl& file) const
{
    if (m_filePath.isEmpty()) {
        return core::fail(core::ErrorCode::FileWriteFailed, tr("Save the setlist first: backing tracks are kept in the setlist's folder"));
    }
    if (!file.isLocalFile()) {
        return core::fail(core::ErrorCode::FileNotFound, tr("Only local files can be used: %1").arg(file.toString()));
    }
    const QFileInfo source(file.toLocalFile());
    const QDir folder = QFileInfo(m_filePath).absoluteDir();
    QString fileName = source.fileName();
    const QString target = folder.filePath(fileName);
    if (QFileInfo(target).absoluteFilePath() != source.absoluteFilePath()) {
        if (QFileInfo::exists(target)) {
            if (QFileInfo(target).size() != source.size()) {
                return core::fail(core::ErrorCode::FileWriteFailed, tr("The setlist's folder already has a different %1").arg(fileName));
            }
        } else if (!QFile::copy(source.absoluteFilePath(), target)) {
            return core::fail(core::ErrorCode::FileWriteFailed, tr("Could not copy %1 into the setlist's folder").arg(fileName));
        }
    }
    return fileName;
}

QVariantList DocumentController::songStems() const
{
    QVariantList list;
    if (const core::Song* song = currentSong()) {
        for (const core::BackingStem& stem : song->stems) {
            list << QVariantMap{{u"file"_s, stem.file}, {u"volumeDb"_s, stem.volumeDb}, {u"mute"_s, stem.mute}, {u"outputPair"_s, stem.outputPair}};
        }
    }
    return list;
}

QVariantList DocumentController::songMarkers() const
{
    QVariantList list;
    if (const core::Song* song = currentSong()) {
        for (const core::TrackMarker& marker : song->markers) list << QVariantMap{{u"name"_s, marker.name}, {u"seconds"_s, marker.seconds}};
    }
    return list;
}

bool DocumentController::changeStems(int song, const std::function<bool(std::vector<core::BackingStem>&)>& change, bool reread)
{
    if (song < 0 || std::cmp_greater_equal(song, m_setlist.songs.size())) {
        return report(core::Error{core::ErrorCode::OutOfRange, tr("That song does not exist")});
    }
    std::vector<core::BackingStem> stems = m_setlist.songs.at(static_cast<std::size_t>(song)).stems;
    if (!change(stems)) return false;
    if (auto r = core::setSongStems(m_setlist, song, stems); !r) return report(r.error());
    setDirty(true);
    if (song == m_cursor.song) {
        if (reread) applyCurrentSongToEngine();
        else applyStemsToEngine(); // a level, mute or output: no reading again
    }
    emit songChanged();
    return true;
}

bool DocumentController::addSongStem(int song, const QUrl& file)
{
    auto copied = copyIntoSetlistFolder(file);
    if (!copied) return report(copied.error());
    return changeStems(song, [this, &copied](std::vector<core::BackingStem>& stems) {
        if (std::cmp_greater_equal(stems.size(), core::limits::kMaxStems)) {
            return report(core::Error{core::ErrorCode::LimitExceeded, tr("A song can have at most %1 stems").arg(core::limits::kMaxStems)});
        }
        stems.push_back(core::BackingStem{.file = *copied, .volumeDb = 0.0, .mute = false, .outputPair = 0});
        return true;
    }, true);
}

bool DocumentController::removeSongStem(int song, int stem)
{
    return changeStems(song, [this, stem](std::vector<core::BackingStem>& stems) {
        if (stem < 0 || std::cmp_greater_equal(stem, stems.size())) return report(core::Error{core::ErrorCode::OutOfRange, tr("That stem does not exist")});
        stems.erase(stems.begin() + stem);
        return true;
    }, true);
}

bool DocumentController::setSongStemMix(int song, int stem, double volumeDb, bool mute, int outputPair)
{
    m_coalesceKey = u"stem:%1:%2"_s.arg(song).arg(stem); // a level drag: one undo step
    return changeStems(song, [this, stem, volumeDb, mute, outputPair](std::vector<core::BackingStem>& stems) {
        if (stem < 0 || std::cmp_greater_equal(stem, stems.size())) return report(core::Error{core::ErrorCode::OutOfRange, tr("That stem does not exist")});
        core::BackingStem& changed = stems.at(static_cast<std::size_t>(stem));
        changed.volumeDb = volumeDb;
        changed.mute = mute;
        changed.outputPair = outputPair;
        return true;
    }, false);
}

bool DocumentController::addSongMarker(int song, const QString& name, double seconds)
{
    if (song < 0 || std::cmp_greater_equal(song, m_setlist.songs.size())) {
        return report(core::Error{core::ErrorCode::OutOfRange, tr("That song does not exist")});
    }
    std::vector<core::TrackMarker> markers = m_setlist.songs.at(static_cast<std::size_t>(song)).markers;
    markers.push_back(core::TrackMarker{.name = name, .seconds = seconds});
    if (auto r = core::setSongMarkers(m_setlist, song, std::move(markers)); !r) return report(r.error());
    setDirty(true);
    emit songChanged();
    return true;
}

bool DocumentController::removeSongMarker(int song, int marker)
{
    if (song < 0 || std::cmp_greater_equal(song, m_setlist.songs.size())) {
        return report(core::Error{core::ErrorCode::OutOfRange, tr("That song does not exist")});
    }
    std::vector<core::TrackMarker> markers = m_setlist.songs.at(static_cast<std::size_t>(song)).markers;
    if (marker < 0 || std::cmp_greater_equal(marker, markers.size())) {
        return report(core::Error{core::ErrorCode::OutOfRange, tr("That marker does not exist")});
    }
    markers.erase(markers.begin() + marker);
    if (auto r = core::setSongMarkers(m_setlist, song, std::move(markers)); !r) return report(r.error());
    setDirty(true);
    emit songChanged();
    return true;
}

void DocumentController::applyStemsToEngine()
{
    const core::Song* song = currentSong();
    std::vector<engine::BackingStemFile> files;
    if (song != nullptr && !m_filePath.isEmpty()) {
        const QDir folder = QFileInfo(m_filePath).absoluteDir();
        std::ranges::transform(song->stems, std::back_inserter(files), [&folder](const core::BackingStem& stem) {
            return engine::BackingStemFile{.path = folder.filePath(stem.file), .volumeDb = stem.volumeDb, .mute = stem.mute, .outputPair = stem.outputPair};
        });
    }
    m_engine.setBackingStems(files);
}

void DocumentController::applyCurrentSongToEngine()
{
    const core::Song* song = currentSong();
    if (song != nullptr && song->tempo > 0.0) m_engine.setTempo(song->tempo); // a song without one keeps the tempo playing
    if (song != nullptr) m_engine.setTimeSignature(song->timeNumerator, song->timeDenominator);
    // Its key ("D", "F#m", "Bb"), for channels that play the key's chords: none when unset or unreadable.
    const auto key = song != nullptr ? core::parseChordName(song->key) : std::nullopt;
    m_engine.setSongKey(key ? key->root : -1, key && key->third == 3);
    m_engine.setLoopSync(song == nullptr || song->loopSync);
    m_engine.setLoopBars(song != nullptr ? song->loopBars : 4);
    applyLoopControlsToEngine(); // the setlist's (a newly opened one too)
    applyMixerControlsToEngine();
    applyPanelControlsToEngine();
    const QString track = song != nullptr && !song->backingTrack.isEmpty() && !m_filePath.isEmpty()
                              ? QFileInfo(m_filePath).absoluteDir().filePath(song->backingTrack)
                              : QString();
    m_engine.setBackingTrack(track);
    applyStemsToEngine(); // (after the track: a new track clears the old song's stems)
}

// ---------------------------------------------------------------- files

void DocumentController::newSetlist()
{
    GC_ONLY_MAIN_THREAD();
    m_setlist = {}; // empty: the user adds (or pastes) songs
    setHasSetlist(true);
    m_engine.preload(m_setlist); // unloads the previous setlist's plugins
    setFilePath({});
    setDirty(false);
    emit structureChanged();
    setCursor(core::firstPatch(m_setlist), true);
    resetUndo();
}

bool DocumentController::open(const QString& path)
{
    GC_ONLY_MAIN_THREAD();
    auto loaded = core::loadSetlistFile(path);
    if (!loaded) {
        if (loaded.error().code == core::ErrorCode::FileNotFound && recentFiles().contains(path)) {
            // A recent setlist moved or deleted since: said so, and taken off the list.
            forgetRecent(path);
            return report(core::Error{core::ErrorCode::FileNotFound,
                                      tr("%1 is not there any more (moved or deleted), so it has been taken off your recent setlists")
                                          .arg(QDir::toNativeSeparators(path))});
        }
        return report(loaded.error());
    }
    m_setlist = std::move(*loaded);
    setHasSetlist(true);
    // Saved on another computer, where a plugin sits in another folder: the
    // same plugin (class id) installed here plays instead (#107).
    for (const engine::RelocatedPlugin& moved : engine::relocateByClassId(m_setlist, m_engine.availablePlugins())) {
        qCInfo(lcUi).noquote() << "Plugin" << moved.name << "is not at" << moved.from << "here: playing the same plugin from"
                               << moved.to;
    }
    // Every sound up front (behind the splash or loading overlay), so
    // switching songs never loads anything mid-show.
    m_engine.preload(m_setlist);
    setFilePath(path);
    m_settings.setValue(kLastFileKey, path);
    rememberRecent(path);
    setDirty(false);
    emit structureChanged();
    setCursor(core::firstPatch(m_setlist), true);
    resetUndo();
    qCInfo(lcUi).noquote() << "Opened setlist" << path;
    return true;
}

bool DocumentController::openUrl(const QUrl& url)
{
    if (!url.isLocalFile()) {
        return report(core::Error{core::ErrorCode::FileNotFound, tr("Only local files can be opened: %1").arg(url.toString())});
    }
    return open(url.toLocalFile());
}

bool DocumentController::save()
{
    if (m_filePath.isEmpty()) {
        return report(core::Error{core::ErrorCode::FileWriteFailed, tr("Choose where to save this setlist first")});
    }
    // Named before the setlist file type of its own: saved under the new name
    // (unless another setlist has that name), and the old file goes.
    const QString old = m_filePath;
    if (!old.endsWith(branding::jsonSetlistSuffix(), Qt::CaseInsensitive)) return saveAs(old);
    const QString renamed = old.chopped(branding::jsonSetlistSuffix().size()) + branding::setlistSuffix();
    if (QFileInfo::exists(renamed)) {
        qCInfo(lcUi).noquote() << "Kept the name" << old << "(" << renamed << "is another setlist )";
        return saveAs(old);
    }
    const QString backups = backUp(old); // (the old file goes below: kept first)
    if (!saveAs(renamed)) return false;
    pruneBackups(backups);
    forgetRecent(old);
    if (!QFile::remove(old)) {
        reportMessage(tr("Saved as %1, but the old file %2 could not be removed").arg(QFileInfo(renamed).fileName(), old),
                      Notifications::Warning);
        qCWarning(lcUi).noquote() << "Could not remove" << old << "after saving it as" << renamed;
        return true;
    }
    qCInfo(lcUi).noquote() << "Moved" << old << "to the setlist file type" << renamed;
    return true;
}

bool DocumentController::saveAs(const QString& path)
{
    GC_ONLY_MAIN_THREAD();
    QString target = path;
    if (!target.endsWith(branding::setlistSuffix(), Qt::CaseInsensitive) && !target.endsWith(u".json"_s, Qt::CaseInsensitive)) {
        target += branding::setlistSuffix();
    }
    // Each plugin's settings (preset, knobs) are saved with it.
    std::vector<QString> problems = m_engine.storePluginStates(m_setlist); // each logged
    // Saved into another folder: the backing tracks and stems go with it
    // (they are kept by name in the setlist's folder; left behind, the copy
    // played none of them).
    const std::vector<QString> media = copyMediaTo(QFileInfo(target).absoluteDir());
    problems.insert(problems.end(), media.begin(), media.end());
    const QString backups = QFileInfo::exists(target) ? backUp(target) : QString();
    // What each plugin is, so the setlist finds it on another computer (#107).
    (void)engine::stampClassIds(m_setlist, m_engine.availablePlugins());
    if (auto r = core::saveSetlistFile(m_setlist, target); !r) return report(r.error());
    pruneBackups(backups); // (only once the new one is safely written)
    m_autosaveFailedFor.clear(); // (saving works again: so does autosave)
    setFilePath(target);
    rememberRecent(target);
    m_settings.setValue(kLastFileKey, target);
    setDirty(false);
    qCInfo(lcUi).noquote() << "Saved setlist" << target;
    if (!problems.empty()) {
        reportMessage(tr("Saved, but %1").arg(problems.size() == 1 ? problems.front()
                                                                  : tr("%n plugins' settings could not be saved (see the log)", nullptr, static_cast<int>(problems.size()))),
                      Notifications::Warning);
    }
    return true;
}

QString DocumentController::backupFolder()
{
    return QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + u"/backups"_s;
}

QString DocumentController::backUp(const QString& file)
{
    const QFileInfo info(file);
    // A folder per setlist (its name, and its place: two setlists of the same
    // name never share one; on a system where names differ by case, neither
    // do those), each copy named by when it was replaced, to the millisecond.
    const QString place = QDir::cleanPath(info.absoluteFilePath());
    const QByteArray key = QCryptographicHash::hash(
        (platform::fileNameCase() == Qt::CaseInsensitive ? place.toLower() : place).toUtf8(), QCryptographicHash::Sha1).toHex().left(8);
    const QDir folder(backupFolder() + u'/' + info.completeBaseName() + u" ("_s + QString::fromLatin1(key) + u')');
    const QString stamp = QDateTime::currentDateTime().toString(u"yyyy-MM-dd HH-mm-ss-zzz"_s);
    QString copy = folder.filePath(u"%1 %2.%3"_s.arg(info.completeBaseName(), stamp, info.suffix()));
    for (int n = 2; QFileInfo::exists(copy) && n < 100; ++n) { // (two saves in the same millisecond)
        copy = folder.filePath(u"%1 %2 %3.%4"_s.arg(info.completeBaseName(), stamp).arg(n).arg(info.suffix()));
    }
    QString problem;
    QFile source(file);
    if (!folder.mkpath(u"."_s)) {
        problem = tr("could not make the backup folder %1").arg(QDir::toNativeSeparators(folder.absolutePath()));
    } else if (!source.copy(copy)) {
        problem = tr("could not copy %1 to %2: %3").arg(info.fileName(), QDir::toNativeSeparators(copy), source.errorString());
    }
    if (!problem.isEmpty()) {
        qCWarning(lcUi).noquote() << "Backup before saving:" << problem;
        reportMessage(tr("No backup was kept of the last save: %1").arg(problem), Notifications::Warning);
        return {};
    }
    return folder.absolutePath();
}

void DocumentController::pruneBackups(const QString& folderPath)
{
    if (folderPath.isEmpty()) return;
    // The newest kBackupsKept stay (their names sort by time).
    const QDir folder(folderPath);
    const QStringList kept = folder.entryList(QDir::Files, QDir::Name | QDir::Reversed);
    for (qsizetype i = kBackupsKept; i < kept.size(); ++i) {
        if (QFile old(folder.filePath(kept.at(i))); !old.remove()) {
            qCWarning(lcUi).noquote() << "Could not remove the old backup" << old.fileName() << ":" << old.errorString();
        }
    }
}

void DocumentController::setAutosaveMinutes(int minutes)
{
    m_autosaveMinutes = std::clamp(minutes, 0, 60);
    if (m_autosaveMinutes == 0) {
        m_autosaveTimer.stop();
    } else {
        m_autosaveTimer.start(m_autosaveMinutes * 60 * 1000);
    }
    qCInfo(lcUi) << "Autosave:" << (m_autosaveMinutes == 0 ? u"never"_s : u"every %1 min"_s.arg(m_autosaveMinutes));
}

void DocumentController::setPerforming(bool performing)
{
    if (performing == m_performing) return;
    // Going on stage: what was edited is kept first (MainStage saves then too).
    if (performing && m_autosaveMinutes > 0) autosave();
    m_performing = performing;
}

void DocumentController::autosave()
{
    if (m_performing) return; // never mid-show
    if (!m_dirty || m_filePath.isEmpty() || !m_hasSetlist) return;
    // Failed before (a read-only folder, a full disk): said once, not every few
    // minutes; autosave picks up again after a save that works.
    if (m_autosaveFailedFor == m_filePath) return;
    qCInfo(lcUi).noquote() << "Autosaving" << m_filePath;
    if (!save()) { // (reported, banner and log, by save())
        m_autosaveFailedFor = m_filePath;
        qCWarning(lcUi).noquote() << "Autosave paused for" << m_filePath << "until it is saved by hand";
    }
}

std::vector<QString> DocumentController::copyMediaTo(const QDir& folder) const
{
    std::vector<QString> problems;
    if (m_filePath.isEmpty()) return problems; // never saved: nothing kept anywhere yet
    const QDir from = QFileInfo(m_filePath).absoluteDir();
    if (from.absolutePath() == folder.absolutePath()) return problems;
    std::set<QString> names;
    for (const core::Song& song : m_setlist.songs) {
        if (!song.backingTrack.isEmpty()) names.insert(song.backingTrack);
        std::ranges::transform(song.stems, std::inserter(names, names.end()), &core::BackingStem::file);
    }
    for (const QString& name : names) {
        const QFileInfo source(from.filePath(name));
        const QFileInfo target(folder.filePath(name));
        QString problem;
        if (!source.exists()) {
            problem = tr("%1 was not in the setlist's folder, so it could not go with it").arg(name);
        } else if (target.exists()) {
            if (target.size() != source.size()) problem = tr("the new folder already has a different %1 (kept as it is)").arg(name);
        } else if (!QFile::copy(source.absoluteFilePath(), target.absoluteFilePath())) {
            problem = tr("%1 could not be copied to the new folder").arg(name);
        }
        if (problem.isEmpty()) continue;
        qCWarning(lcUi).noquote() << "Save As:" << problem;
        problems.push_back(problem);
    }
    return problems;
}

bool DocumentController::saveAsUrl(const QUrl& url)
{
    if (!url.isLocalFile()) {
        return report(core::Error{core::ErrorCode::FileWriteFailed, tr("Only local files can be saved: %1").arg(url.toString())});
    }
    return saveAs(url.toLocalFile());
}

QString DocumentController::reopenLastSetlistKey()
{
    return u"session/reopenLastSetlist"_s;
}

QString DocumentController::resumePlaceKey()
{
    return u"session/resumePlace"_s;
}

void DocumentController::restoreLastSession()
{
    if (!m_settings.value(reopenLastSetlistKey(), false).toBool()) return; // the start screen shows
    const QString path = m_settings.value(kLastFileKey).toString();
    if (path.isEmpty()) return;
    // Read before opening: open() goes to the first sound, and remembers that.
    const bool resume = m_settings.value(resumePlaceKey(), true).toBool() && m_settings.value(kPlaceFileKey).toString() == path;
    const core::PatchId patch(m_settings.value(kPlacePatchKey).toString());
    const core::ChannelId channel(m_settings.value(kPlaceChannelKey).toString());
    if (!open(path)) return; // a failure is reported through lastError and logged
    if (!resume || patch.isNull()) return;
    const std::optional<core::Cursor> found = core::findPatch(m_setlist, patch);
    if (!found) {
        // Changed since (on another computer, say): its top, as before.
        qCInfo(lcUi).noquote() << "The sound played last is not in" << path << "any more: starting at its first song";
        return;
    }
    setCursor(*found, true, channel.isNull() ? std::nullopt : std::optional<core::ChannelId>(channel));
}

void DocumentController::clearError()
{
    if (m_lastError.isEmpty()) return;
    m_lastError.clear();
    emit lastErrorChanged();
}

void DocumentController::reportMessage(const QString& message, Notifications::Level level)
{
    m_notifications.post(message, level);
    if (level != Notifications::Error) return;
    m_lastError = message;
    emit lastErrorChanged();
}

// ---------------------------------------------------------------- internals

bool DocumentController::report(const core::Error& error)
{
    qCWarning(lcUi).noquote() << error.message;
    reportMessage(error.message, Notifications::Error);
    return false;
}

void DocumentController::setCursor(core::Cursor to, bool force, const std::optional<core::ChannelId>& keep)
{
    GC_ONLY_MAIN_THREAD();
    if (to == m_cursor && !force) return;
    const bool newSong = to.song != m_cursor.song || force;
    m_cursor = to;
    m_committedCursor = to;
    const core::Patch* patch = currentPatch();
    FreezeWatchdog::mark(u"switch to %1 / %2"_s.arg(currentSongName(), patch != nullptr ? patch->name : QString()));
    QElapsedTimer timer;
    timer.start();
    resetSelectedChannel(keep);
    rememberPlace();
    // The engine first: views react to these signals by asking the engine
    // about the new channels (e.g. for plugin editors).
    applyCurrentPatchToEngine();
    if (newSong) applyCurrentSongToEngine();
    const qint64 sound = timer.elapsed();
    if (newSong) emit songChanged();
    emit currentChanged();
    emit channelsChanged();
    emit selectedChannelChanged();
    qCInfo(lcUi).noquote() << "Switched to" << currentSongName() << "/" << (patch != nullptr ? patch->name : QString())
                           << ": sound" << sound << "ms, screen updates" << timer.elapsed() - sound << "ms";
}

void DocumentController::commitStructure(core::Cursor target, const std::optional<core::PatchId>& previous)
{
    setDirty(true);
    emit structureChanged();
    const core::Cursor next = core::clampCursor(m_setlist, target);
    const core::Patch* patch = core::patchAt(m_setlist, next);
    if (patch != nullptr && previous && patch->id == *previous) {
        // Same patch, possibly at a new position: nothing to reload.
        m_cursor = next;
        emit currentChanged();
    } else {
        setCursor(next, true);
    }
}

void DocumentController::commitRename()
{
    setDirty(true);
    emit structureChanged();
    emit currentChanged();
}

void DocumentController::commitChannels(int select)
{
    setDirty(true);
    m_selectedChannel = select;
    rememberPlace();
    applyCurrentPatchToEngine(); // before the signals, as in setCursor
    emit channelsChanged();
    emit selectedChannelChanged();
}

void DocumentController::commitChannelField(int channel, bool reapply)
{
    setDirty(true);
    if (reapply) applyCurrentPatchToEngine(); // before the signal, as in setCursor
    emit channelUpdated(channel);
}

std::optional<core::PatchId> DocumentController::currentPatchId() const
{
    const core::Patch* patch = currentPatch();
    return patch != nullptr ? std::optional<core::PatchId>(patch->id) : std::nullopt;
}

core::Cursor DocumentController::follow(const std::optional<core::PatchId>& id, core::Cursor fallback) const
{
    if (id) {
        if (const auto found = core::findPatch(m_setlist, *id)) return *found;
    }
    return fallback;
}

void DocumentController::resetSelectedChannel(const std::optional<core::ChannelId>& keep)
{
    const core::Patch* patch = currentPatch();
    m_selectedChannel = (patch != nullptr && !patch->channels.empty()) ? 0 : -1;
    if (patch == nullptr || !keep) return;
    const auto found = std::ranges::find_if(patch->channels, [&keep](const core::Channel& c) { return c.id == *keep; });
    if (found != patch->channels.end()) m_selectedChannel = static_cast<int>(found - patch->channels.begin());
}

void DocumentController::applyCurrentPatchToEngine()
{
    applySectionsToEngine(); // first: the new patch plays its sections from its first note
    const core::Patch* patch = currentPatch();
    const int song = m_cursor.song;
    const core::SongId songId =
        song >= 0 && static_cast<std::size_t>(song) < m_setlist.songs.size() ? m_setlist.songs.at(static_cast<std::size_t>(song)).id
                                                                            : core::SongId{};
    m_engine.applyPatch(songId, patch != nullptr ? *patch : core::Patch{});
}

bool DocumentController::effectExists(int channel, int effect) const
{
    const core::Patch* patch = currentPatch();
    return patch != nullptr && channel >= 0 && static_cast<std::size_t>(channel) < patch->channels.size() && effect >= 0 &&
           static_cast<std::size_t>(effect) < patch->channels.at(static_cast<std::size_t>(channel)).effects.size();
}

bool DocumentController::midiPluginExists(int channel, int index) const
{
    const core::Patch* patch = currentPatch();
    return patch != nullptr && channel >= 0 && std::cmp_less(channel, patch->channels.size()) && index >= 0 &&
           std::cmp_less(index, patch->channels.at(static_cast<std::size_t>(channel)).midiPlugins.size());
}

void DocumentController::markPluginSettingsChanged()
{
    if (m_hasSetlist) setDirty(true);
}

void DocumentController::setDirty(bool dirty)
{
    // Every edit ends here: it becomes an undo step. Saving and opening
    // (not dirty) make the current setlist the one later edits start from.
    // Each slot keeps the instance it plays now, so the next copy removed or
    // switched off moves no other (#137; the tags are the ones played already).
    core::tagInstances(m_setlist);
    if (dirty) {
        recordEdit();
    } else {
        m_committed = m_setlist;
        m_committedCursor = m_cursor;
    }
    if (m_dirty == dirty) return;
    m_dirty = dirty;
    emit dirtyChanged();
}

void DocumentController::recordEdit()
{
    const QString key = std::exchange(m_coalesceKey, QString());
    if (m_restoring) return;
    if (m_holdUndo > 0) return; // (one step for the whole, when it ends: OneUndoStep)
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    constexpr qint64 kSameEditMs = 1500; // a fader dragged, a value typed: one step
    const bool sameEdit = !key.isEmpty() && key == m_lastCoalesceKey && now - m_lastEditMs < kSameEditMs && !m_undo.empty();
    m_lastCoalesceKey = key;
    m_lastEditMs = now;
    if (!sameEdit) {
        if (m_setlist == m_committed) return; // nothing in the setlist changed (a plugin's own settings)
        m_undo.push_back(UndoStep{.setlist = m_committed, .cursor = m_committedCursor});
        constexpr std::size_t kMaxUndo = 100;
        if (m_undo.size() > kMaxUndo) m_undo.erase(m_undo.begin());
        m_redo.clear();
        emit undoChanged();
    }
    m_committed = m_setlist;
    m_committedCursor = m_cursor;
}

void DocumentController::resetUndo()
{
    m_undo.clear();
    m_redo.clear();
    m_committed = m_setlist;
    m_committedCursor = m_cursor;
    m_lastCoalesceKey.clear();
    emit undoChanged();
}

bool DocumentController::undo()
{
    return restore(m_undo, m_redo);
}

bool DocumentController::redo()
{
    return restore(m_redo, m_undo);
}

bool DocumentController::restore(std::vector<UndoStep>& from, std::vector<UndoStep>& to)
{
    GC_ONLY_MAIN_THREAD();
    if (from.empty()) return false;
    to.push_back(UndoStep{.setlist = m_setlist, .cursor = m_cursor});
    UndoStep step = std::move(from.back());
    from.pop_back();
    const QScopedValueRollback restoring(m_restoring, true);
    // Each slot back on its own instance (a strip moved back, #94), exactly;
    // what is left, an undone link or own copy, relinked: nothing reloads.
    const std::map<QString, QString> renamed = core::instanceRenames(m_setlist, step.setlist);
    // The chosen strip stays chosen when the same sound comes back (a strip
    // moved back): in One at a time it is the one that plays.
    const std::optional<core::PatchId> patchBefore = currentPatchId();
    const std::optional<core::ChannelId> chosen = selectedChannelId();
    m_setlist = std::move(step.setlist);
    m_committed = m_setlist;
    emit structureChanged();
    emit chordInversionsChanged();
    emit mixerControlsChanged();
    if (!renamed.empty()) m_engine.renameInstances(renamed);
    m_engine.relinkInstances(m_setlist); // an undone link or own copy reloads nothing
    const core::Cursor restored = core::clampCursor(m_setlist, step.cursor);
    const core::Patch* patchAfter = core::patchAt(m_setlist, restored);
    const bool samePatch = patchBefore && patchAfter != nullptr && patchAfter->id == *patchBefore;
    setCursor(restored, true, samePatch ? chosen : std::nullopt); // plays it and refreshes every view
    m_committedCursor = m_cursor;
    setDirty(true);
    emit undoChanged();
    return true;
}

void DocumentController::setFilePath(const QString& path)
{
    if (m_filePath == path) return;
    m_filePath = path;
    emit filePathChanged();
    rememberPlace(); // (saved as another file: the place is that file's now)
}

void DocumentController::rememberPlace()
{
    if (!m_hasSetlist || m_filePath.isEmpty()) return; // no file to come back to
    const core::Patch* patch = currentPatch();
    const bool hasChannel = patch != nullptr && m_selectedChannel >= 0 && static_cast<std::size_t>(m_selectedChannel) < patch->channels.size();
    m_settings.setValue(kPlaceFileKey, m_filePath);
    m_settings.setValue(kPlacePatchKey, patch != nullptr ? patch->id.value() : QString());
    m_settings.setValue(kPlaceChannelKey, hasChannel ? patch->channels.at(static_cast<std::size_t>(m_selectedChannel)).id.value() : QString());
}

} // namespace gigchain::ui
