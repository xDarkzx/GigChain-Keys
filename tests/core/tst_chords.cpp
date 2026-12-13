// Chord names as charts write them, to the notes they mean (for following
// what is played).
#include "gigchain/core/Chords.h"

#include <QtTest>

#include <initializer_list>
#include <numeric>
#include <vector>

using namespace gigchain::core;
using namespace Qt::StringLiterals;

namespace {

int notes(std::initializer_list<int> pitchClasses)
{
    return std::accumulate(pitchClasses.begin(), pitchClasses.end(), 0, [](int bits, int pc) { return bits | (1 << pc); });
}

} // namespace

class TestChords : public QObject
{
    Q_OBJECT

private slots:
    void names_data()
    {
        QTest::addColumn<QString>("name");
        QTest::addColumn<int>("root");
        QTest::addColumn<int>("family");
        QTest::addColumn<int>("bass");
        QTest::addColumn<int>("third");
        QTest::addColumn<int>("colour");
        QTest::newRow("C") << u"C"_s << 0 << notes({0, 4, 7}) << -1 << 4 << -1;
        QTest::newRow("Am") << u"Am"_s << 9 << notes({9, 0, 4}) << -1 << 3 << -1;
        QTest::newRow("G#m7") << u"G#m7"_s << 8 << notes({8, 11, 3, 6}) << -1 << 3 << -1;
        QTest::newRow("Bbmaj7/D") << u"Bbmaj7/D"_s << 10 << notes({10, 2, 5, 9}) << 2 << 4 << -1;
        QTest::newRow("CM7") << u"CM7"_s << 0 << notes({0, 4, 7, 11}) << -1 << 4 << -1;
        QTest::newRow("C-7") << u"C-7"_s << 0 << notes({0, 3, 7, 10}) << -1 << 3 << -1;
        QTest::newRow("Csus") << u"Csus"_s << 0 << notes({0, 5, 7}) << -1 << -1 << 5;
        QTest::newRow("Csus2") << u"Csus2"_s << 0 << notes({0, 2, 7}) << -1 << -1 << 2;
        QTest::newRow("D7sus4") << u"D7sus4"_s << 2 << notes({2, 7, 9, 0}) << -1 << -1 << 5;
        QTest::newRow("E5") << u"E5"_s << 4 << notes({4, 11}) << -1 << -1 << 7;
        QTest::newRow("F#m7b5") << u"F#m7b5"_s << 6 << notes({6, 9, 0, 4}) << -1 << 3 << -1;
        QTest::newRow("Adim7") << u"Adim7"_s << 9 << notes({9, 0, 3, 6}) << -1 << 3 << -1;
        QTest::newRow("Caug") << u"Caug"_s << 0 << notes({0, 4, 8}) << -1 << 4 << -1;
        QTest::newRow("Dadd9") << u"Dadd9"_s << 2 << notes({2, 6, 9, 4}) << -1 << 4 << -1;
        QTest::newRow("Cmaj7(no3)") << u"Cmaj7(no3)"_s << 0 << notes({0, 7, 11}) << -1 << -1 << 7;
        QTest::newRow("Ebmaj9") << u"Ebmaj9"_s << 3 << notes({3, 7, 10, 2, 5}) << -1 << 4 << -1;
        QTest::newRow("C/E") << u"C/E"_s << 0 << notes({0, 4, 7}) << 4 << 4 << -1;
        QTest::newRow("spaces") << u"  Am7  "_s << 9 << notes({9, 0, 4, 7}) << -1 << 3 << -1;
    }
    void names()
    {
        QFETCH(QString, name);
        QFETCH(int, root);
        QFETCH(int, family);
        QFETCH(int, bass);
        QFETCH(int, third);
        QFETCH(int, colour);
        const auto shape = parseChordName(name);
        if (!shape) QFAIL(qPrintable(u"not understood: "_s + name));
        QCOMPARE(shape->root, root);
        QCOMPARE(int(shape->family), family);
        QCOMPARE(shape->bass, bass);
        QCOMPARE(shape->third, third);
        QCOMPARE(shape->colour, colour);
    }

    void notChords_data()
    {
        QTest::addColumn<QString>("name");
        QTest::newRow("no chord") << u"N.C."_s;
        QTest::newRow("repeat") << u"x2"_s;
        QTest::newRow("empty") << QString();
        QTest::newRow("a word") << u"Hello"_s;
        QTest::newRow("lower case") << u"am"_s;
    }
    void notChords()
    {
        QFETCH(QString, name);
        QVERIFY(!parseChordName(name).has_value());
    }

    // The other way (the toolbar's chord display): the keys held, named as a chart
    // writes the chord. MIDI notes, in any order, doubled or not.
    void keysNamed_data()
    {
        QTest::addColumn<QList<int>>("keys");
        QTest::addColumn<QString>("name");
        QTest::newRow("C") << QList<int>{60, 64, 67} << u"C"_s;
        QTest::newRow("any order") << QList<int>{67, 60, 64} << u"C"_s;
        QTest::newRow("doubled") << QList<int>{48, 60, 64, 67, 72} << u"C"_s;
        QTest::newRow("C/E") << QList<int>{64, 67, 72} << u"C/E"_s;
        QTest::newRow("D/F#") << QList<int>{54, 62, 69} << u"D/F#"_s;
        QTest::newRow("Am") << QList<int>{57, 60, 64} << u"Am"_s;
        QTest::newRow("Cdim") << QList<int>{60, 63, 66} << u"Cdim"_s;
        QTest::newRow("Caug") << QList<int>{60, 64, 68} << u"Caug"_s;
        QTest::newRow("Csus4") << QList<int>{60, 65, 67} << u"Csus4"_s;
        QTest::newRow("Csus2") << QList<int>{60, 62, 67} << u"Csus2"_s;
        QTest::newRow("G7") << QList<int>{55, 59, 62, 65} << u"G7"_s;
        QTest::newRow("Cmaj7") << QList<int>{60, 64, 67, 71} << u"Cmaj7"_s;
        QTest::newRow("Dm7") << QList<int>{62, 65, 69, 72} << u"Dm7"_s;
        QTest::newRow("Bm7b5") << QList<int>{59, 62, 65, 69} << u"Bm7b5"_s;
        QTest::newRow("Cdim7") << QList<int>{60, 63, 66, 69} << u"Cdim7"_s;
        QTest::newRow("C6 (C in the bass)") << QList<int>{60, 64, 67, 69} << u"C6"_s;
        QTest::newRow("Am7 (A in the bass)") << QList<int>{57, 60, 64, 67} << u"Am7"_s;
        QTest::newRow("Cadd9") << QList<int>{60, 64, 67, 74} << u"Cadd9"_s;
        QTest::newRow("C7 without its 5th") << QList<int>{48, 64, 70} << u"C7"_s;
        QTest::newRow("Ebmaj7") << QList<int>{51, 55, 58, 62} << u"Ebmaj7"_s;
        QTest::newRow("Bb9") << QList<int>{46, 50, 53, 56, 60} << u"Bb9"_s;
        QTest::newRow("D7sus4") << QList<int>{50, 55, 57, 60} << u"D7sus4"_s;
        QTest::newRow("C5") << QList<int>{48, 55} << u"C5"_s;
        QTest::newRow("C5 doubled") << QList<int>{48, 55, 60} << u"C5"_s;
        // Not a chord: nothing named.
        QTest::newRow("one key") << QList<int>{60} << QString();
        QTest::newRow("one note, octaves") << QList<int>{48, 60, 72} << QString();
        QTest::newRow("a third") << QList<int>{60, 64} << QString();
        QTest::newRow("a cluster") << QList<int>{60, 61, 62} << QString();
        QTest::newRow("nothing") << QList<int>{} << QString();
    }
    void keysNamed()
    {
        QFETCH(QList<int>, keys);
        QFETCH(QString, name);
        const std::vector<int> held(keys.begin(), keys.end());
        QCOMPARE(nameChord(held), name);
    }

    // Every chord a name is given to, from every root and with each of its
    // notes in the bass, reads back (parseChordName) as exactly those notes:
    // the display and the charts speak the same chord names.
    void everyNameReadsBackAsItsNotes()
    {
        const std::initializer_list<std::initializer_list<int>> shapes{
            {0, 4, 7}, {0, 3, 7}, {0, 3, 6}, {0, 4, 8}, {0, 5, 7}, {0, 2, 7}, {0, 7},
            {0, 4, 7, 10}, {0, 4, 7, 11}, {0, 3, 7, 10}, {0, 3, 6, 10}, {0, 3, 6, 9}, {0, 3, 7, 11},
            {0, 4, 7, 9}, {0, 3, 7, 9}, {0, 5, 7, 10}, {0, 2, 4, 7}, {0, 2, 3, 7},
            {0, 2, 4, 7, 10}, {0, 2, 4, 7, 11}, {0, 2, 3, 7, 10}, {0, 4, 10}, {0, 4, 11}, {0, 3, 10}};
        int named = 0;
        for (const auto& shape : shapes) {
            for (int root = 0; root < 12; ++root) {
                std::vector<int> intervals(shape);
                for (std::size_t lowest = 0; lowest < intervals.size(); ++lowest) {
                    // That note at the bottom, the others above it.
                    const int bassKey = 48 + root + intervals.at(lowest);
                    std::vector<int> keys{bassKey};
                    uint16_t family = 0;
                    for (const int interval : intervals) {
                        keys.push_back(60 + root + interval);
                        family = static_cast<uint16_t>(family | (1U << ((root + interval) % 12)));
                    }
                    const QString name = nameChord(keys);
                    const QString what = u"root %1, case %2, bass %3: \"%4\""_s.arg(root).arg(named).arg(bassKey % 12).arg(name);
                    QVERIFY2(!name.isEmpty(), qPrintable(what));
                    const auto read = parseChordName(name);
                    if (!read) QFAIL(qPrintable(what + u" is not read back"_s));
                    uint16_t readFamily = read->family;
                    if (read->bass >= 0) readFamily = static_cast<uint16_t>(readFamily | (1U << read->bass));
                    // (Every note held is in the name; the name adds none but
                    // its own 5th: a C7 played without G is still written C7.)
                    const auto fifth = static_cast<uint16_t>(1U << ((read->root + 7) % 12));
                    QVERIFY2((readFamily & family) == family, qPrintable(what + u" leaves out a note held"_s));
                    QVERIFY2((readFamily & ~family & ~fifth) == 0, qPrintable(what + u" reads back as other notes"_s));
                    const int readBass = read->bass >= 0 ? read->bass : read->root;
                    QVERIFY2(readBass == bassKey % 12, qPrintable(what + u" has another bass"_s));
                    ++named;
                }
            }
        }
        QVERIFY(named > 900);
    }
};

QTEST_GUILESS_MAIN(TestChords)
#include "tst_chords.moc"
