#pragma once

#include "Notifications.h"

#include "gigchain/core/Error.h"
#include "gigchain/engine/EngineTypes.h"

#include <QElapsedTimer>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QUrl>
#include <QVariantList>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <vector>

class QSettings;

namespace gigchain::engine {
class IEngine;
}

namespace gigchain::ui {

class DocumentController;

// Everything played, kept on this computer: each key pressed and let go and
// the sustain pedal, timed, grouped into phrases (a phrase ends once nothing
// has been held for kPhraseGapMs), each with the song, the sound, the tempo
// and the chords played. So a player can find, see, hear again and export
// (as a MIDI file) what they played on stage. A gig log beside it: the songs
// and sounds switched to, and the warnings and errors shown, with their times.
// One file per day of each (AppLocalData/history: <day>.keys.jsonl, one
// phrase a line, and <day>.log.jsonl); days older than keepDays go.
class KeyHistory : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Owned by the session")
    // Whether what is played is kept (on by default: it is only ever on this computer).
    Q_PROPERTY(bool recording READ recording WRITE setRecording NOTIFY settingsChanged)
    // How many days are kept (0: all).
    Q_PROPERTY(int keepDays READ keepDays WRITE setKeepDays NOTIFY settingsChanged)
    // The days with something kept ("2026-12-11"), newest first.
    Q_PROPERTY(QStringList days READ days NOTIFY changed)
    Q_PROPERTY(bool playing READ playing NOTIFY playingChanged)
    // The last failure to read or write the history ("" when none).
    Q_PROPERTY(QString problem READ problem NOTIFY problemChanged)

public:
    static constexpr int64_t kPhraseGapMs = 3000;           // nothing held this long: the phrase ends
    static constexpr int64_t kLongestPhraseMs = 600'000;    // 10 minutes: the next silence ends it however short
    static constexpr int64_t kStuckKeyMs = 60'000;          // a key "held" this long with nothing else: its let-go was lost
    static constexpr int64_t kPedalGapMs = 10'000;          // no key held this long, the pedal down: the phrase ends too
    static constexpr int kMostKeys = 20'000;                // a phrase this long (keys, let-goes, pedal) is kept, the next goes on
    static constexpr int kDefaultKeepDays = 90;

    // The clocks (tests set their own): the steady clock the engine times
    // keys with (ns), and the wall clock (ms since 1970, UTC).
    struct Clocks
    {
        std::function<int64_t()> steadyNs;
        std::function<qint64()> wallMs;
    };

    KeyHistory(engine::IEngine& engine, DocumentController& document, QSettings& settings, QString folder,
               Clocks clocks = {}, QObject* parent = nullptr);
    ~KeyHistory() override;
    KeyHistory(const KeyHistory&) = delete;
    KeyHistory& operator=(const KeyHistory&) = delete;
    KeyHistory(KeyHistory&&) = delete;
    KeyHistory& operator=(KeyHistory&&) = delete;

    [[nodiscard]] bool recording() const { return m_recording; }
    void setRecording(bool on);
    [[nodiscard]] int keepDays() const { return m_keepDays; }
    void setKeepDays(int count);
    [[nodiscard]] QStringList days() const;
    [[nodiscard]] bool playing() const { return m_playTimer.isActive(); }
    [[nodiscard]] QString problem() const { return m_problem; }

    // A day's phrases, newest first, those whose song, sound or chords
    // contain `search` (any case; "" all): {index, start (ms since 1970),
    // song, sound, tempo, chords (text), notes (how many), seconds}.
    Q_INVOKABLE QVariantList phrases(const QString& day, const QString& search = {});
    // One phrase to draw: {notes: [{note, velocity, start, length}] (ms from
    // its start), pedals: [{start, length}], length (ms), lowest, highest}.
    Q_INVOKABLE QVariantMap phrase(const QString& day, int index);
    // A day's gig log, newest first: {time (ms since 1970), text, level}.
    Q_INVOKABLE QVariantList gigLog(const QString& day);
    // The phrase as a MIDI file (type 0, at its tempo) at `file`: "" when
    // written, else why not.
    Q_INVOKABLE QString exportMidi(const QString& day, int index, const QUrl& file);
    // Where its MIDI file goes unless the player says: the Music folder,
    // named "2026-12-11 21-04 Song name.mid".
    Q_INVOKABLE QUrl suggestedMidiFile(const QString& day, int index);
    // Played again through the current sound (what is played meanwhile is not kept).
    Q_INVOKABLE void playBack(const QString& day, int index);
    Q_INVOKABLE void stopPlayBack();
    // Removes the phrase at `index` if it is still the one that started at
    // `start` (ms since 1970); false otherwise, nothing removed.
    Q_INVOKABLE bool removePhrase(const QString& day, int index, qint64 start);
    // Every day kept, both kinds, gone.
    Q_INVOKABLE void clearAll();

    // Main thread, regularly (EngineStatus::polled): takes what was played.
    void poll();
    // A line in the gig log now.
    void logEvent(const QString& text, Notifications::Level level);
    // The phrase being played, ended and kept now (quitting): what is still
    // waiting is taken first, and a key still held is let go now, its whole length kept.
    void endPhrase();

    // A phrase as kept: its keys (ms from its start).
    struct Key
    {
        int64_t timeMs = 0;
        engine::PlayedKey::Kind kind = engine::PlayedKey::Down;
        int note = 60;
        int velocity = 0;
    };
    struct Phrase
    {
        qint64 startMs = 0; // ms since 1970
        QString song;
        QString sound;
        double tempo = 120.0;
        QStringList chords;
        std::vector<Key> keys;
    };
    // A Standard MIDI File (type 0, 480 ticks a quarter) of `phrase` at its tempo.
    [[nodiscard]] static QByteArray midiFile(const Phrase& played);

signals:
    void settingsChanged();
    void changed();
    void playingChanged();
    void problemChanged();

private:
    struct Recording
    {
        Phrase phrase;
        int64_t startNs = 0;
        int64_t lastNs = 0;
        // Each key sounding, and who holds it (holderOf: its keyboard and
        // channel): it lets go when the last one does.
        std::map<int, std::set<uint32_t>> held;
        bool pedal = false; // the pedal as this phrase has it (down while any is)
    };

    // A phrase as read back, with its line in the day's file (its index).
    struct Kept
    {
        int line = 0;
        Phrase phrase;
    };

    // What the engine has waiting: the pedal followed always; kept as played
    // when `keeping` (recording, nothing playing back), a long pause between two
    // of them ending the phrase there.
    void consume(bool keeping);
    void take(const engine::PlayedKey& played, bool pedalWasDown);
    // Whether `quietNs` of nothing since the phrase's last key ends it.
    [[nodiscard]] bool pauseEnds(int64_t quietNs) const;
    // Ends the phrase, a key or the pedal still held let go at `closeNs` (or its last key, if later).
    void endPhraseAt(int64_t closeNs);
    void keep(const Phrase& played);
    void prune();
    void logSwitch();
    void fail(const QString& why);
    [[nodiscard]] static uint32_t holderOf(const engine::PlayedKey& played);
    [[nodiscard]] qint64 wallAt(int64_t steadyNs) const;
    [[nodiscard]] QString fileOf(const QString& day, const QString& kind) const;
    // A day's phrases; a failure (also logged, and the problem shown) with its cause.
    [[nodiscard]] core::Result<std::vector<Kept>> read(const QString& day);
    // The phrase at `index` of `day` (nullopt: no such phrase); a failure to read, with its cause.
    [[nodiscard]] core::Result<std::optional<Phrase>> phraseAt(const QString& day, int index);
    [[nodiscard]] core::Result<void> append(const QString& file, const QByteArray& line);
    void playNext();

    engine::IEngine& m_engine;
    DocumentController& m_document;
    QSettings& m_settings;
    QString m_folder;
    Clocks m_clocks;
    bool m_recording = true;
    int m_keepDays = kDefaultKeepDays;
    std::optional<Recording> m_now;
    // Each keyboard and channel whose sustain pedal is down (holderOf), as
    // played: followed even while nothing is kept, so a phrase starting with
    // it down says so, and one starting with it up never says it is down.
    std::set<uint32_t> m_pedalsDown;
    QString m_problem;
    QString m_lastSwitch; // the song and sound last logged
    // Playing back: the keys, the next one, and the time since it started.
    std::vector<Key> m_playKeys;
    std::size_t m_playNext = 0;
    QElapsedTimer m_playClock;
    QTimer m_playTimer;
    std::set<int> m_playHeld;
    bool m_playPedal = false;
};

} // namespace gigchain::ui
