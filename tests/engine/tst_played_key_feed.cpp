#include "PlayedKeyFeed.h"

#include <QRegularExpression>
#include <QtTest>

#include <vector>

using namespace gigchain;
using namespace gigchain::engine;
using namespace Qt::StringLiterals;

namespace {

MidiEvent message(uint8_t status, uint8_t data1, uint8_t data2, uint16_t source = 0, int64_t timeNs = 0)
{
    return MidiEvent{.status = status, .data1 = data1, .data2 = data2, .source = source, .fromPlayer = true, .timeNs = timeNs};
}

} // namespace

// The history's feed: what the player played, made into presses, let-goes
// and the pedal's presses, each with its keyboard and channel.
class TestPlayedKeyFeed : public QObject
{
    Q_OBJECT

private slots:
    // A key's press (with how hard, and when it came) and let-go (a note-off,
    // or a note-on at 0); any other message is not for the history.
    void keysBecomePressesAndLetGoes()
    {
        PlayedKeyFeed feed(100);
        feed.add(message(0x92, 60, 90, 7, 1000)); // channel 3, keyboard 7
        feed.add(message(0xB2, 1, 64, 7));        // the mod wheel: not kept
        feed.add(message(0xE2, 0, 64, 7));        // a pitch bend: not kept
        feed.add(message(0x92, 60, 0, 7, 2000));  // a note-on at 0: let go
        feed.add(message(0x82, 62, 40, 7, 3000)); // a note-off
        const std::vector<PlayedKey> keys = feed.take();
        QCOMPARE(keys.size(), std::size_t{3});
        QCOMPARE(keys.at(0), (PlayedKey{.kind = PlayedKey::Down, .note = 60, .velocity = 90, .timeNs = 1000, .source = 7, .channel = 2}));
        QCOMPARE(keys.at(1), (PlayedKey{.kind = PlayedKey::Up, .note = 60, .velocity = 0, .timeNs = 2000, .source = 7, .channel = 2}));
        QCOMPARE(keys.at(2), (PlayedKey{.kind = PlayedKey::Up, .note = 62, .velocity = 0, .timeNs = 3000, .source = 7, .channel = 2}));
        QVERIFY(feed.take().empty()); // taken once
    }

    // A half pedal sends many values: one press on each keyboard and channel,
    // and one keyboard's pedal never hides another's (each its own press and let-go).
    void eachKeyboardAndChannelHasItsOwnPedal()
    {
        PlayedKeyFeed feed(100);
        feed.add(message(0xB0, 64, 80, 1));  // keyboard 1: down
        feed.add(message(0xB0, 64, 100, 1)); // further down: no new press
        feed.add(message(0xB0, 64, 90, 2));  // keyboard 2: its own press
        feed.add(message(0xB1, 64, 127, 1)); // keyboard 1, channel 2: its own too
        feed.add(message(0xB0, 64, 0, 1));   // keyboard 1 lets go
        feed.add(message(0xB0, 64, 10, 1));  // still up: no new let-go
        feed.add(message(0xB0, 64, 0, 2));   // keyboard 2 lets go
        const std::vector<PlayedKey> keys = feed.take();
        QCOMPARE(keys.size(), std::size_t{5});
        const auto is = [&keys](std::size_t i, PlayedKey::Kind kind, uint16_t source, uint8_t channel) {
            return keys.at(i).kind == kind && keys.at(i).source == source && keys.at(i).channel == channel && keys.at(i).note == 64;
        };
        QVERIFY(is(0, PlayedKey::PedalDown, 1, 0));
        QVERIFY(is(1, PlayedKey::PedalDown, 2, 0));
        QVERIFY(is(2, PlayedKey::PedalDown, 1, 1));
        QVERIFY(is(3, PlayedKey::PedalUp, 1, 0));
        QVERIFY(is(4, PlayedKey::PedalUp, 2, 0));
    }

    // Not taken in time: the oldest kept up to its size, the newest not, and
    // how many (with those the audio thread could not queue) said when taken.
    void tooManyAreCountedAndSaid()
    {
        PlayedKeyFeed feed(3);
        for (uint8_t note = 60; note < 65; ++note) feed.add(message(0x90, note, 90));
        feed.lost(4);
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(u"History: 6 keys played were not kept"_s));
        const std::vector<PlayedKey> keys = feed.take();
        QCOMPARE(keys.size(), std::size_t{3});
        QCOMPARE(keys.front().note, 60);
        QCOMPARE(keys.back().note, 62);
        feed.add(message(0x90, 70, 90)); // room again, nothing more to say
        QCOMPARE(feed.take().size(), std::size_t{1});
    }
};

QTEST_GUILESS_MAIN(TestPlayedKeyFeed)
#include "tst_played_key_feed.moc"
