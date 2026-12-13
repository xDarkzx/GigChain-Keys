#include "gigchain/core/Chords.h"

#include <QStringView>

#include <algorithm>
#include <array>
#include <cstddef>
#include <numeric>
#include <utility>

using namespace Qt::StringLiterals;

namespace gigchain::core {
namespace {

constexpr uint16_t bit(int interval)
{
    return static_cast<uint16_t>(1U << (((interval % 12) + 12) % 12));
}

int letterClass(QChar letter)
{
    switch (letter.unicode()) {
    case u'C': return 0;
    case u'D': return 2;
    case u'E': return 4;
    case u'F': return 5;
    case u'G': return 7;
    case u'A': return 9;
    case u'B': return 11;
    default: return -1;
    }
}

// A note name at the start of `text` ("F#", "Bb", "E"): its pitch class and
// how many characters it takes; {-1, 0} when there is none.
std::pair<int, qsizetype> readNote(QStringView text)
{
    if (text.isEmpty()) return {-1, 0};
    const int letter = letterClass(text.front());
    if (letter < 0) return {-1, 0};
    if (text.size() > 1) {
        const QChar accidental = text.at(1);
        if (accidental == u'#' || accidental == u'♯') return {(letter + 1) % 12, 2};
        if (accidental == u'b' || accidental == u'♭') return {(letter + 11) % 12, 2};
    }
    return {letter, 1};
}

template <typename... Interval>
constexpr uint16_t intervalsOf(Interval... interval)
{
    return static_cast<uint16_t>((bit(interval) | ...));
}

// Note names as keyboard players write chords (F#, Eb, Ab, Bb).
constexpr std::array<const char16_t*, 12> kSpelling{u"C", u"C#", u"D", u"Eb", u"E", u"F", u"F#", u"G", u"Ab", u"A", u"Bb", u"B"};

// The chords the held keys are named as: the notes above the root, and how
// a chart writes them (each name reads back as the same notes in
// parseChordName). Simplest first: of two equal readings, the earlier wins.
struct NamedShape
{
    uint16_t intervals;
    const char16_t* suffix;
};
constexpr std::array<NamedShape, 21> kNamedShapes{{
    {.intervals = intervalsOf(0, 4, 7), .suffix = u""},
    {.intervals = intervalsOf(0, 3, 7), .suffix = u"m"},
    {.intervals = intervalsOf(0, 5, 7), .suffix = u"sus4"},
    {.intervals = intervalsOf(0, 2, 7), .suffix = u"sus2"},
    {.intervals = intervalsOf(0, 3, 6), .suffix = u"dim"},
    {.intervals = intervalsOf(0, 4, 8), .suffix = u"aug"},
    {.intervals = intervalsOf(0, 7), .suffix = u"5"},
    {.intervals = intervalsOf(0, 4, 7, 10), .suffix = u"7"},
    {.intervals = intervalsOf(0, 3, 7, 10), .suffix = u"m7"},
    {.intervals = intervalsOf(0, 4, 7, 11), .suffix = u"maj7"},
    {.intervals = intervalsOf(0, 4, 7, 9), .suffix = u"6"},
    {.intervals = intervalsOf(0, 3, 7, 9), .suffix = u"m6"},
    {.intervals = intervalsOf(0, 3, 6, 10), .suffix = u"m7b5"},
    {.intervals = intervalsOf(0, 3, 6, 9), .suffix = u"dim7"},
    {.intervals = intervalsOf(0, 5, 7, 10), .suffix = u"7sus4"},
    {.intervals = intervalsOf(0, 2, 4, 7), .suffix = u"add9"},
    {.intervals = intervalsOf(0, 2, 3, 7), .suffix = u"m(add9)"},
    {.intervals = intervalsOf(0, 3, 7, 11), .suffix = u"m(maj7)"},
    {.intervals = intervalsOf(0, 2, 4, 7, 10), .suffix = u"9"},
    {.intervals = intervalsOf(0, 2, 3, 7, 10), .suffix = u"m9"},
    {.intervals = intervalsOf(0, 2, 4, 7, 11), .suffix = u"maj9"},
}};

} // namespace

std::optional<ChordShape> parseChordName(const QString& name)
{
    const QString text = name.trimmed();
    const auto [root, rootLength] = readNote(text);
    if (root < 0) return std::nullopt;
    QString quality = text.mid(rootLength);

    ChordShape shape;
    shape.root = root;
    // "/E" is a bass note; "6/9" is not one.
    if (const qsizetype slash = quality.lastIndexOf(u'/'); slash >= 0) {
        const auto [bass, length] = readNote(QStringView(quality).sliced(slash + 1));
        if (bass >= 0 && slash + 1 + length == quality.size()) {
            shape.bass = bass;
            quality.truncate(slash);
        }
    }
    quality.remove(u'(').remove(u')').remove(u' ');

    const auto take = [&quality](QStringView token, Qt::CaseSensitivity sensitivity = Qt::CaseInsensitive) {
        if (!quality.startsWith(token, sensitivity)) return false;
        quality.remove(0, token.size());
        return true;
    };
    int third = 4;
    int fifth = 7;
    int seventh = -1;
    bool majorSeventh = false; // "maj7", "M9": the seventh a numbered chord adds is major
    bool power = false;
    int sus = -1;
    uint16_t added = 0;

    // The chord's kind first.
    if (take(u"maj") || take(u"M", Qt::CaseSensitive)) {
        majorSeventh = true;
    } else if (take(u"Δ")) { // Δ: a major seventh, even written alone
        majorSeventh = true;
        seventh = 11;
    } else if (take(u"min") || take(u"m", Qt::CaseSensitive) || take(u"-")) {
        third = 3;
        if (take(u"maj") || take(u"M", Qt::CaseSensitive)) majorSeventh = true; // mMaj7
    } else if (take(u"dim") || take(u"°") || take(u"o", Qt::CaseSensitive)) {
        third = 3;
        fifth = 6;
        if (take(u"7")) seventh = 9; // a diminished seventh
    } else if (take(u"aug") || take(u"+")) {
        fifth = 8;
    } else if (take(u"ø")) { // ø: half-diminished
        third = 3;
        fifth = 6;
        seventh = 10;
        (void)take(u"7");
    }
    const auto addSeventh = [&seventh, majorSeventh] {
        if (seventh < 0) seventh = majorSeventh ? 11 : 10;
    };
    // Then numbers, sus, add and alterations, in any order; anything else is skipped.
    while (!quality.isEmpty()) {
        if (take(u"sus2")) {
            sus = 2;
        } else if (take(u"sus4") || take(u"sus")) {
            sus = 5;
        } else if (take(u"add9") || take(u"add2")) {
            added |= bit(2);
        } else if (take(u"add11") || take(u"add4")) {
            added |= bit(5);
        } else if (take(u"no3")) {
            third = -1;
        } else if (take(u"13")) {
            addSeventh();
            added |= bit(2) | bit(9);
        } else if (take(u"11")) {
            addSeventh();
            added |= bit(2) | bit(5);
        } else if (take(u"9")) {
            addSeventh();
            added |= bit(2);
        } else if (take(u"7")) {
            addSeventh();
        } else if (take(u"6")) {
            added |= bit(9);
        } else if (take(u"b5")) {
            fifth = 6;
        } else if (take(u"#5")) {
            fifth = 8;
        } else if (take(u"5")) {
            power = true;
        } else if (take(u"b9")) {
            added |= bit(1);
        } else if (take(u"#9")) {
            added |= bit(3);
        } else if (take(u"#11")) {
            added |= bit(6);
        } else if (take(u"b13")) {
            added |= bit(8);
        } else {
            quality.remove(0, 1);
        }
    }
    if (power || sus >= 0) third = -1;

    uint16_t intervals = bit(0) | bit(fifth) | added;
    if (third >= 0) intervals |= bit(third);
    if (seventh >= 0) intervals |= bit(seventh);
    if (sus >= 0) intervals |= bit(sus);
    for (int interval = 0; interval < 12; ++interval) {
        if ((intervals & bit(interval)) != 0) shape.family |= bit(root + interval);
    }
    shape.third = third;
    shape.colour = third >= 0 ? -1 : sus >= 0 ? sus : 7;
    return shape;
}

QString nameChord(std::span<const int> keys)
{
    if (keys.empty()) return {};
    const auto held = std::accumulate(keys.begin(), keys.end(), uint16_t{0},
                                      [](uint16_t notes, int key) { return static_cast<uint16_t>(notes | bit(key)); });
    const int bass = (((std::ranges::min(keys)) % 12) + 12) % 12;

    // Every way to read the notes: each held note as the root, each chord
    // the notes make from it. Best: the root in the bass, then every note
    // of the chord played (no 5th left out), then the simplest chord.
    int bestRoot = -1;
    std::size_t bestShape = 0;
    int bestScore = -1;
    for (int root = 0; root < 12; ++root) {
        if ((held & bit(root)) == 0) continue;
        uint16_t fromRoot = 0;
        for (int pitchClass = 0; pitchClass < 12; ++pitchClass) {
            if ((held & bit(pitchClass)) != 0) fromRoot |= bit(pitchClass - root);
        }
        for (std::size_t index = 0; index < kNamedShapes.size(); ++index) {
            const uint16_t shape = kNamedShapes.at(index).intervals;
            const bool exact = fromRoot == shape;
            const bool hasSeventh = (shape & (bit(10) | bit(11))) != 0;
            const bool fifthLeftOut = !exact && hasSeventh && (fromRoot & bit(7)) == 0 && (fromRoot | bit(7)) == shape;
            if (!exact && !fifthLeftOut) continue;
            const int score = (root == bass ? 2 : 0) + (exact ? 1 : 0);
            if (score > bestScore || (score == bestScore && index < bestShape)) {
                bestScore = score;
                bestRoot = root;
                bestShape = index;
            }
        }
    }
    if (bestRoot < 0) return {};
    QString name = QString::fromUtf16(kSpelling.at(static_cast<std::size_t>(bestRoot)))
                   + QString::fromUtf16(kNamedShapes.at(bestShape).suffix);
    if (bestRoot != bass) name += u'/' + QString::fromUtf16(kSpelling.at(static_cast<std::size_t>(bass)));
    return name;
}

} // namespace gigchain::core
