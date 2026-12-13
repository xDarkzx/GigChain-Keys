// History: what was played kept as phrases (with the song, the sound and the
// chords), drawn, played back without being kept again, exported as a MIDI
// file; the gig log; how long it is kept, and clearing it.
#include "DocumentController.h"
#include "KeyHistory.h"
#include "SpyEngine.h"

#include "gigchain/core/Limits.h"

#include <QDateTime>
#include <QFile>
#include <QRegularExpression>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include <memory>

using namespace gigchain;
using namespace gigchain::ui;
using namespace Qt::StringLiterals;
using Kind = engine::PlayedKey::Kind;

class TestKeyHistory : public QObject
{
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> m_dir;
    std::unique_ptr<QSettings> m_settings;
    std::unique_ptr<test::SpyEngine> m_engine;
    std::unique_ptr<DocumentController> m_doc;
    std::unique_ptr<KeyHistory> m_history;
    int64_t m_steadyNs = 5'000'000'000;
    qint64 m_wallMs = QDateTime(QDate(2026, 12, 11), QTime(21, 4, 0)).toMSecsSinceEpoch();

    [[nodiscard]] QString folder() const { return m_dir->filePath(u"history"_s); }
    [[nodiscard]] QString today() const { return QDateTime::fromMSecsSinceEpoch(m_wallMs).date().toString(Qt::ISODate); }

    void makeHistory()
    {
        m_history = std::make_unique<KeyHistory>(*m_engine, *m_doc, *m_settings, folder(),
                                                 KeyHistory::Clocks{.steadyNs = [this] { return m_steadyNs; },
                                                                    .wallMs = [this] { return m_wallMs; }});
    }
    // Time passes (both clocks), then the history looks.
    void wait(int64_t ms)
    {
        m_steadyNs += ms * 1'000'000;
        m_wallMs += ms;
        m_history->poll();
    }
    // A key or the pedal, now (on keyboard `source`, MIDI channel `channel`).
    void play(Kind kind, int note, int velocity = 0, uint16_t source = 0, uint8_t channel = 0)
    {
        m_engine->playedKeys.push_back({.kind = kind, .note = note, .velocity = velocity, .timeNs = m_steadyNs, .source = source, .channel = channel});
    }
    // Time passes and the history does not look (the screen busy).
    void passUnseen(int64_t ms)
    {
        m_steadyNs += ms * 1'000'000;
        m_wallMs += ms;
    }
    // The newest phrase of today, drawn.
    [[nodiscard]] QVariantMap newestDrawn()
    {
        const QVariantList phrases = m_history->phrases(today());
        if (phrases.isEmpty()) return {};
        return m_history->phrase(today(), phrases.at(0).toMap().value(u"index"_s).toInt());
    }
    // C major (C4 E4 G4) held `ms`, then let go.
    void playCMajor(int64_t ms = 500)
    {
        for (const int note : {60, 64, 67}) play(Kind::Down, note, 100);
        wait(ms);
        for (const int note : {60, 64, 67}) play(Kind::Up, note);
        wait(10);
    }

private slots:
    void init()
    {
        m_dir = std::make_unique<QTemporaryDir>();
        m_settings = std::make_unique<QSettings>(m_dir->filePath(u"s.ini"_s), QSettings::IniFormat);
        m_engine = std::make_unique<test::SpyEngine>();
        m_doc = std::make_unique<DocumentController>(*m_engine, *m_settings);
        m_doc->newSetlist();
        QVERIFY(m_doc->addSong());
        makeHistory();
    }

    void cleanup()
    {
        m_history.reset();
        m_doc.reset();
        m_engine.reset();
        m_settings.reset();
        m_dir.reset();
    }

    // Played, then quiet for the gap: kept as one phrase with its song,
    // sound and chords; not before the gap.
    void aPhraseIsKeptOnceItGoesQuiet()
    {
        playCMajor();
        play(Kind::Down, 62, 80); // then D F A: D minor
        play(Kind::Down, 65, 80);
        play(Kind::Down, 69, 80);
        wait(300);
        for (const int note : {62, 65, 69}) play(Kind::Up, note);
        wait(KeyHistory::kPhraseGapMs - 100);
        QVERIFY(m_history->phrases(today()).isEmpty()); // (not quiet long enough)
        wait(200);
        const QVariantList phrases = m_history->phrases(today());
        QCOMPARE(phrases.size(), 1);
        const QVariantMap phrase = phrases.at(0).toMap();
        QCOMPARE(phrase.value(u"start"_s).toLongLong(), QDateTime(QDate(2026, 12, 11), QTime(21, 4, 0)).toMSecsSinceEpoch());
        QCOMPARE(phrase.value(u"song"_s).toString(), m_doc->currentSongName());
        QCOMPARE(phrase.value(u"sound"_s).toString(), m_doc->currentPatchName());
        QCOMPARE(phrase.value(u"chords"_s).toString(), u"C Dm"_s);
        QCOMPARE(phrase.value(u"notes"_s).toInt(), 6);
        QCOMPARE(m_history->days(), QStringList{today()});
        // Found by its chord, not by another.
        QCOMPARE(m_history->phrases(today(), u"dm"_s).size(), 1);
        QCOMPARE(m_history->phrases(today(), u"F#"_s).size(), 0);
    }

    // Drawn: each key with its velocity and length, the pedal's spans.
    void aPhraseIsDrawnWithLengthsAndThePedal()
    {
        play(Kind::PedalDown, 64);
        play(Kind::Down, 60, 90);
        wait(250);
        play(Kind::Up, 60);
        wait(100);
        play(Kind::PedalUp, 64);
        wait(KeyHistory::kPhraseGapMs + 10);
        const QVariantList phrases = m_history->phrases(today());
        QCOMPARE(phrases.size(), 1);
        const QVariantMap drawn = m_history->phrase(today(), phrases.at(0).toMap().value(u"index"_s).toInt());
        const QVariantList notes = drawn.value(u"notes"_s).toList();
        QCOMPARE(notes.size(), 1);
        QCOMPARE(notes.at(0).toMap().value(u"note"_s).toInt(), 60);
        QCOMPARE(notes.at(0).toMap().value(u"velocity"_s).toInt(), 90);
        QCOMPARE(notes.at(0).toMap().value(u"length"_s).toDouble(), 250.0);
        const QVariantList pedals = drawn.value(u"pedals"_s).toList();
        QCOMPARE(pedals.size(), 1);
        QCOMPARE(pedals.at(0).toMap().value(u"length"_s).toDouble(), 350.0);
    }

    // A short breath stays in the phrase; the gap starts a new one; the pedal
    // held keeps it going; a key let go of from before is not a phrase.
    void theGapSplitsPhrases()
    {
        play(Kind::Up, 50); // (pressed before anything was kept)
        wait(KeyHistory::kPhraseGapMs + 10);
        QVERIFY(m_history->days().isEmpty());
        playCMajor();
        wait(KeyHistory::kPhraseGapMs / 2);
        playCMajor();
        play(Kind::PedalDown, 64);
        wait(KeyHistory::kPhraseGapMs * 2); // the pedal held: still the same phrase
        play(Kind::PedalUp, 64);
        wait(KeyHistory::kPhraseGapMs + 10);
        playCMajor();
        wait(KeyHistory::kPhraseGapMs + 10);
        const QVariantList phrases = m_history->phrases(today());
        QCOMPARE(phrases.size(), 2);
        QCOMPARE(phrases.at(1).toMap().value(u"notes"_s).toInt(), 6); // (newest first)
        QCOMPARE(phrases.at(0).toMap().value(u"notes"_s).toInt(), 3);
    }

    // A key whose let-go was lost ends the phrase after a minute, let go there.
    void aStuckKeyEndsThePhrase()
    {
        play(Kind::Down, 60, 100);
        wait(10);
        wait(KeyHistory::kStuckKeyMs);
        const QVariantList phrases = m_history->phrases(today());
        QCOMPARE(phrases.size(), 1);
        const QVariantMap drawn = m_history->phrase(today(), phrases.at(0).toMap().value(u"index"_s).toInt());
        QCOMPARE(drawn.value(u"notes"_s).toList().size(), 1);
    }

    // The MIDI file: type 0, 480 ticks a quarter, the tempo, the keys in order, the end.
    void aPhraseExportsAsAMidiFile()
    {
        playCMajor(500); // at 120 BPM: 500 ms = one quarter = 480 ticks
        wait(KeyHistory::kPhraseGapMs + 10);
        const int index = m_history->phrases(today()).at(0).toMap().value(u"index"_s).toInt();
        const QString path = m_dir->filePath(u"out.mid"_s);
        QCOMPARE(m_history->exportMidi(today(), index, QUrl::fromLocalFile(path)), QString());
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray bytes = file.readAll();
        QCOMPARE(bytes.left(4), QByteArray("MThd"));
        QCOMPARE(bytes.mid(8, 2), QByteArray::fromHex("0000"));   // type 0
        QCOMPARE(bytes.mid(10, 2), QByteArray::fromHex("0001"));  // one track
        QCOMPARE(bytes.mid(12, 2), QByteArray::fromHex("01e0"));  // 480 a quarter
        QCOMPARE(bytes.mid(14, 4), QByteArray("MTrk"));
        const auto length = static_cast<qsizetype>(qFromBigEndian<quint32>(bytes.mid(18, 4).constData()));
        QCOMPARE(bytes.size(), 22 + length);
        QVERIFY(bytes.contains(QByteArray::fromHex("ff5103") + QByteArray::fromHex("07a120"))); // 500000 µs: 120 BPM
        QVERIFY(bytes.contains(QByteArray::fromHex("00903c64"))); // C4 at 0, velocity 100
        QVERIFY(bytes.contains(QByteArray::fromHex("8360803c40"))); // let go 480 ticks later
        QVERIFY(bytes.endsWith(QByteArray::fromHex("00ff2f00")));
        // A file that cannot be written says why.
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(u"^History: The MIDI file could not be written to .*x\\.mid: "_s));
        QVERIFY(!m_history->exportMidi(today(), index, QUrl::fromLocalFile(m_dir->filePath(u"no/such/folder/x.mid"_s))).isEmpty());
        QVERIFY(m_history->suggestedMidiFile(today(), index).toLocalFile().endsWith(u".mid"_s));
    }

    // Played back: its keys, in order, through the engine (as the app's own
    // notes, never the player's: the engine keeps none of them); what the
    // player plays along meanwhile is not kept either.
    void playingBackKeepsNothing()
    {
        playCMajor(50);
        wait(KeyHistory::kPhraseGapMs + 10);
        const int index = m_history->phrases(today()).at(0).toMap().value(u"index"_s).toInt();
        QSignalSpy playing(m_history.get(), &KeyHistory::playingChanged);
        m_history->playBack(today(), index);
        QVERIFY(m_history->playing());
        QVERIFY(m_engine->keysPlayed.empty()); // (played back as the app's notes: injectNote, never playKey)
        play(Kind::Down, 72, 100); // (the player plays along)
        play(Kind::Up, 72);
        m_history->poll();
        QTRY_VERIFY(!m_history->playing());
        QCOMPARE(playing.count(), 2);
        std::vector<int> downs;
        for (const auto& [channel, note, velocity] : m_engine->notes) { // (channel, note, velocity)
            QCOMPARE(channel, 1);
            if (velocity > 0) downs.push_back(note);
        }
        QCOMPARE(downs, (std::vector<int>{60, 64, 67}));
        wait(KeyHistory::kPhraseGapMs + 10);
        QCOMPARE(m_history->phrases(today()).size(), 1);
    }

    // Switched off: nothing played or logged is kept; the setting stays.
    void switchedOffKeepsNothing()
    {
        m_history->setRecording(false);
        playCMajor();
        wait(KeyHistory::kPhraseGapMs + 10);
        m_history->logEvent(u"A warning"_s, Notifications::Warning);
        QVERIFY(m_history->days().isEmpty());
        makeHistory();
        QVERIFY(!m_history->recording());
    }

    // The gig log: the songs and sounds switched to, and the warnings and
    // errors shown (not every notice), newest first.
    void theGigLogKeepsSwitchesAndWarnings()
    {
        QVERIFY(m_doc->addSong());
        m_doc->notifications()->post(u"Saved"_s, Notifications::Info);
        wait(1000);
        QTest::ignoreMessage(QtWarningMsg, "Shown (warning): Audio dropped out");
        m_doc->notifications()->post(u"Audio dropped out"_s, Notifications::Warning);
        const QVariantList log = m_history->gigLog(today());
        QVERIFY(log.size() >= 2);
        QCOMPARE(log.at(0).toMap().value(u"text"_s).toString(), u"Audio dropped out"_s);
        QCOMPARE(log.at(0).toMap().value(u"level"_s).toInt(), static_cast<int>(Notifications::Warning));
        QVERIFY(log.at(1).toMap().value(u"text"_s).toString().contains(m_doc->currentSongName()));
        QVERIFY(std::ranges::none_of(log, [](const QVariant& l) { return l.toMap().value(u"text"_s) == u"Saved"_s; }));
    }

    // Days older than kept go when it starts; a phrase can be removed;
    // Clear all removes every day.
    void oldDaysGoAndClearAllEmptiesIt()
    {
        m_history->setKeepDays(7);
        for (const QString& day : {u"2026-12-01"_s, u"2026-12-05"_s}) {
            QFile old(QDir(folder()).filePath(day + u".keys.jsonl"_s));
            QVERIFY(old.open(QIODevice::WriteOnly));
            old.write(R"({"start":0,"song":"Old","sound":"","tempo":120,"chords":[],"keys":[[0,0,60,100],[10,1,60,0]]})" "\n");
        }
        makeHistory(); // (started again: 1 Dec is more than 7 days ago, 5 Dec is not)
        QCOMPARE(m_history->days(), QStringList{u"2026-12-05"_s});
        playCMajor();
        wait(KeyHistory::kPhraseGapMs + 10);
        QVERIFY(m_history->removePhrase(today(), 0, m_history->phrases(today()).at(0).toMap().value(u"start"_s).toLongLong()));
        QVERIFY(m_history->phrases(today()).isEmpty());
        m_history->clearAll();
        QVERIFY(m_history->days().isEmpty());
        QCOMPARE(m_history->problem(), QString());
    }

    // A day is a date: anything else (a path out of the history folder) reads,
    // removes and writes nothing.
    void aDayOutsideTheFolderIsRefused()
    {
        const QString outside = m_dir->filePath(u"evil.keys.jsonl"_s);
        const QByteArray line = R"({"start":0,"song":"Out","sound":"","tempo":120,"chords":[],"keys":[[0,0,60,100],[10,1,60,0]]})" "\n";
        {
            QFile planted(outside);
            QVERIFY(planted.open(QIODevice::WriteOnly));
            planted.write(line);
        }
        QFile logged(m_dir->filePath(u"evil.log.jsonl"_s));
        QVERIFY(logged.open(QIODevice::WriteOnly));
        logged.write(R"({"time":0,"text":"Out","level":1})" "\n");
        logged.close();
        for (const QString& day : {u"../evil"_s, u"..\\evil"_s, u"2026-12-11/../../evil"_s}) {
            QVERIFY2(m_history->phrases(day).isEmpty(), qPrintable(day));
            QVERIFY2(m_history->phrase(day, 0).isEmpty(), qPrintable(day));
            QVERIFY2(m_history->gigLog(day).isEmpty(), qPrintable(day));
            QVERIFY2(!m_history->removePhrase(day, 0, 0), qPrintable(day));
            QVERIFY2(!m_history->exportMidi(day, 0, QUrl::fromLocalFile(m_dir->filePath(u"out.mid"_s))).isEmpty(), qPrintable(day));
        }
        QFile kept(outside);
        QVERIFY(kept.open(QIODevice::ReadOnly));
        QCOMPARE(kept.readAll(), line);
    }

    // A day's file changed by hand or cut short: times before the start, a
    // tempo of nothing or of millions, a phrase without a key: read as sane values.
    void aDamagedFileReadsAsSaneValues()
    {
        QVERIFY(QDir().mkpath(folder()));
        QFile damaged(QDir(folder()).filePath(today() + u".keys.jsonl"_s));
        QVERIFY(damaged.open(QIODevice::WriteOnly));
        damaged.write(R"({"start":0,"tempo":1e300,"keys":[[-5000,0,60,100],[99999999999999,1,60,0]]})" "\n");
        damaged.write(R"({"start":0,"tempo":-3,"keys":[[0,2,64,0]]})" "\n");
        damaged.close();
        const QVariantList phrases = m_history->phrases(today());
        QCOMPARE(phrases.size(), 2);
        for (const QVariant& listed : phrases) {
            const QVariantMap entry = listed.toMap();
            const double tempo = entry.value(u"tempo"_s).toDouble();
            QVERIFY2(tempo >= 20.0 && tempo <= core::limits::kMaxTempo, qPrintable(QString::number(tempo)));
            QVERIFY(entry.value(u"seconds"_s).toDouble() >= 0.0 && entry.value(u"seconds"_s).toDouble() <= 24 * 3600.0);
            const QVariantMap drawn = m_history->phrase(today(), entry.value(u"index"_s).toInt());
            QVERIFY(drawn.value(u"lowest"_s).toInt() <= drawn.value(u"highest"_s).toInt());
            for (const QVariant& note : drawn.value(u"notes"_s).toList()) {
                QVERIFY(note.toMap().value(u"start"_s).toDouble() >= 0.0);
                QVERIFY(note.toMap().value(u"length"_s).toDouble() >= 0.0);
            }
        }
    }

    // The pedal held down all night: a pause with no key held still ends the
    // phrase (after kPedalGapMs), and the next phrase starts with the pedal down.
    void aHeldPedalDoesNotJoinAWholeGig()
    {
        play(Kind::PedalDown, 64);
        playCMajor();
        wait(KeyHistory::kPedalGapMs + 10);
        QCOMPARE(m_history->phrases(today()).size(), 1);
        playCMajor();
        wait(KeyHistory::kPedalGapMs + 10);
        const QVariantList phrases = m_history->phrases(today());
        QCOMPARE(phrases.size(), 2);
        const QVariantMap second = m_history->phrase(today(), phrases.at(0).toMap().value(u"index"_s).toInt());
        QCOMPARE(second.value(u"pedals"_s).toList().size(), 1); // (down from its start)
        QCOMPARE(second.value(u"pedals"_s).toList().at(0).toMap().value(u"start"_s).toDouble(), 0.0);
    }

    // Played without a pause for ever (a key held under a trill): a phrase is
    // kept once it reaches kMostKeys, the next one goes on from there.
    void aPhraseHasACeiling()
    {
        play(Kind::Down, 30, 80); // held throughout
        for (int i = 0; i < KeyHistory::kMostKeys / 2 + 10; ++i) {
            play(Kind::Down, 72, 80);
            play(Kind::Up, 72);
        }
        m_history->poll();
        QCOMPARE(m_history->phrases(today()).size(), 1);
    }

    // Remove takes the phrase shown, by its start: an index that now names
    // another phrase (removed twice, quickly) removes nothing.
    void removeTakesOnlyThePhraseShown()
    {
        playCMajor();
        wait(KeyHistory::kPhraseGapMs + 10);
        playCMajor();
        wait(KeyHistory::kPhraseGapMs + 10);
        const QVariantList phrases = m_history->phrases(today());
        QCOMPARE(phrases.size(), 2);
        const QVariantMap older = phrases.at(1).toMap();
        const int index = older.value(u"index"_s).toInt();
        const qint64 start = older.value(u"start"_s).toLongLong();
        QVERIFY(m_history->removePhrase(today(), index, start));
        QVERIFY(!m_history->removePhrase(today(), index, start)); // (the second click)
        QCOMPARE(m_history->phrases(today()).size(), 1);
    }

    // The pedal let go while nothing is kept is still let go: the next phrase
    // kept never starts with a pedal that is not down.
    void thePedalIsFollowedWhileNothingIsKept()
    {
        play(Kind::PedalDown, 64);
        playCMajor();
        m_history->setRecording(false);
        play(Kind::PedalUp, 64); // (let go while nothing is kept)
        wait(10);
        m_history->setRecording(true);
        playCMajor();
        wait(KeyHistory::kPhraseGapMs + 10);
        const QVariantList phrases = m_history->phrases(today());
        QCOMPARE(phrases.size(), 2);
        QCOMPARE(newestDrawn().value(u"pedals"_s).toList().size(), 0);
    }

    // Taken late (the screen was busy): a pause between two keys taken
    // together still ends the phrase there.
    void aPauseTakenLateStillSplitsPhrases()
    {
        play(Kind::Down, 60, 100);
        passUnseen(100);
        play(Kind::Up, 60);
        passUnseen(KeyHistory::kPhraseGapMs + 200); // (quiet, but not looked at)
        play(Kind::Down, 62, 100);
        passUnseen(100);
        play(Kind::Up, 62);
        wait(KeyHistory::kPhraseGapMs + 10);
        const QVariantList phrases = m_history->phrases(today());
        QCOMPARE(phrases.size(), 2);
        QCOMPARE(newestDrawn().value(u"notes"_s).toList().at(0).toMap().value(u"note"_s).toInt(), 62);
    }

    // Keeping stopped (switched off) with a chord held: it keeps its whole
    // length so far, not none.
    void aKeyHeldWhenKeepingStopsKeepsItsLength()
    {
        play(Kind::Down, 60, 100);
        wait(2000);
        m_history->setRecording(false);
        const QVariantList notes = newestDrawn().value(u"notes"_s).toList();
        QCOMPARE(notes.size(), 1);
        QCOMPARE(notes.at(0).toMap().value(u"length"_s).toDouble(), 2000.0);
    }

    // Quitting: a let-go that came in since the last look is taken first, so
    // the last note keeps its real length.
    void quittingTakesWhatIsWaiting()
    {
        play(Kind::Down, 60, 100);
        wait(100);
        passUnseen(400);
        play(Kind::Up, 60);
        passUnseen(5000); // (quits long after: the let-go's time counts, not this)
        m_history.reset(); // quitting
        makeHistory();
        const QVariantList notes = newestDrawn().value(u"notes"_s).toList();
        QCOMPARE(notes.size(), 1);
        QCOMPARE(notes.at(0).toMap().value(u"length"_s).toDouble(), 500.0);
    }

    // Two keyboards holding the same key: it sounds again when the second
    // strikes it, and lets go only when the last lets go.
    void aKeyHeldOnTwoKeyboardsLetsGoWithTheLast()
    {
        play(Kind::Down, 60, 100, 1);
        wait(100);
        play(Kind::Down, 60, 90, 2);
        wait(100);
        play(Kind::Up, 60, 0, 1); // the first lets go: the second still holds it
        wait(300);
        play(Kind::Up, 60, 0, 2);
        wait(KeyHistory::kPhraseGapMs + 10);
        const QVariantList notes = newestDrawn().value(u"notes"_s).toList();
        QCOMPARE(notes.size(), 2);
        QCOMPARE(notes.at(0).toMap().value(u"length"_s).toDouble(), 100.0); // (struck again at 100)
        QCOMPARE(notes.at(1).toMap().value(u"start"_s).toDouble(), 100.0);
        QCOMPARE(notes.at(1).toMap().value(u"length"_s).toDouble(), 400.0); // held to the last let-go
    }

    // One keyboard's pedal let go while another's is down: the phrase's pedal stays down.
    void eachKeyboardsPedalCounts()
    {
        play(Kind::PedalDown, 64, 0, 1);
        play(Kind::Down, 60, 100, 1);
        wait(100);
        play(Kind::PedalDown, 64, 0, 2, 1);
        wait(100);
        play(Kind::PedalUp, 64, 0, 1); // keyboard 2's still down
        wait(300);
        play(Kind::PedalUp, 64, 0, 2, 1);
        play(Kind::Up, 60, 0, 1);
        wait(KeyHistory::kPhraseGapMs + 10);
        const QVariantList pedals = newestDrawn().value(u"pedals"_s).toList();
        QCOMPARE(pedals.size(), 1);
        QCOMPARE(pedals.at(0).toMap().value(u"length"_s).toDouble(), 500.0);
    }

    // A song with no tempo of its own: the phrase takes the tempo playing.
    void aSongWithoutATempoTakesTheTempoPlaying()
    {
        QCOMPARE(m_doc->songTempo(), 0.0); // (a new song: none set)
        m_engine->tempoNow = 90.0;
        playCMajor();
        wait(KeyHistory::kPhraseGapMs + 10);
        QCOMPARE(m_history->phrases(today()).at(0).toMap().value(u"tempo"_s).toDouble(), 90.0);
    }

    // A phrase whose times run backwards (changed by hand, damaged) is not
    // read at all, and said: never a note of a length below nothing.
    void timesRunningBackwardsAreUnreadable()
    {
        QVERIFY(QDir().mkpath(folder()));
        QFile damaged(QDir(folder()).filePath(today() + u".keys.jsonl"_s));
        QVERIFY(damaged.open(QIODevice::WriteOnly));
        damaged.write(R"({"start":0,"tempo":120,"keys":[[1000,0,60,100],[0,1,60,0]]})" "\n");
        damaged.write(R"({"start":5,"tempo":120,"keys":[[0,0,62,100],[300,1,62,0]]})" "\n");
        damaged.close();
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(u"History: 1 phrase\\(s\\) of .* could not be read"_s));
        const QVariantList phrases = m_history->phrases(today());
        QCOMPARE(phrases.size(), 1);
        QCOMPARE(phrases.at(0).toMap().value(u"index"_s).toInt(), 1); // (the sane one, at its own line)
        QVERIFY(!m_history->problem().isEmpty());
    }

    // A day that cannot be read: export says why (the reading's own cause), not "no longer kept".
    void anUnreadableDaySaysWhy()
    {
        QVERIFY(QDir().mkpath(QDir(folder()).filePath(today() + u".keys.jsonl"_s))); // (a folder where the file should be)
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(u"History: The history of .* could not be read"_s));
        const QString why = m_history->exportMidi(today(), 0, QUrl::fromLocalFile(m_dir->filePath(u"out.mid"_s)));
        QVERIFY2(why.contains(u"could not be read"_s), qPrintable(why));
    }
};

QTEST_GUILESS_MAIN(TestKeyHistory)
#include "tst_key_history.moc"
