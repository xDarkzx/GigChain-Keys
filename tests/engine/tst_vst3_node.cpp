// Integration tests against real installed plugins. Each test skips when its
// plugin is not installed, so the suite still passes on other machines.
#include "ComponentHandler.h"
#include "Handles.h"
#include "PluginModules.h"
#include "TestPlugins.h"
#include "Vst3Clock.h"
#include "Vst3MidiOut.h"
#include "Vst3Node.h"

#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QtTest>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <numbers>
#include <vector>

using namespace gigchain;
using namespace gigchain::engine;
using namespace Qt::StringLiterals;

namespace {

// This system's test plugins (TestPlugins.h): the effect passing audio
// through is Pro-Q 3 on Windows, Surge XT Effects on Linux.
const QString kInstrument = test::kInstrument.path;
#ifdef Q_OS_WIN
const QString kEffect = u"C:/Program Files/Common Files/VST3/FabFilter/FabFilter Pro-Q 3.vst3"_s;
#else
const QString kEffect = test::kEffect.path;
#endif
constexpr double kRate = 48000.0;
constexpr int kBlock = 256;
const TimeInfo kTime{.tempo = 120.0, .sampleRate = kRate, .samplePosition = 0, .ppqPosition = 0.0,
                     .barStartPpq = 0.0, .timeSigNumerator = 4, .timeSigDenominator = 4};

float blockPeak(const std::vector<float>& left, const std::vector<float>& right)
{
    float peak = 0.0F;
    for (std::size_t i = 0; i < left.size(); ++i) peak = std::max({peak, std::abs(left.at(i)), std::abs(right.at(i))});
    return peak;
}

// Plays `blocks` blocks on a fresh instrument, each block's events from
// `at(block)`, and returns the loudest sample from block `from` on.
template <typename EventsAt>
float loudestFrom(Vst3Node& node, int blocks, int from, EventsAt at)
{
    std::vector<float> left(kBlock);
    std::vector<float> right(kBlock);
    float loudest = 0.0F;
    for (int block = 0; block < blocks; ++block) {
        const std::vector<MidiEvent> events = at(block);
        node.process(std::span<const MidiEvent>(events), AudioBlock{.left = left.data(), .right = right.data(), .frames = kBlock},
                     kTime);
        if (block >= from) loudest = std::max(loudest, blockPeak(left, right));
    }
    return loudest;
}

} // namespace

class TestVst3Node : public QObject
{
    Q_OBJECT

private slots:
    // #132: what a MIDI FX plugin sends out is the MIDI it stands for, on its
    // channel and at its sample; what is no MIDI message is left out.
    void aPluginsMidiOutIsMidi()
    {
        namespace Vst = Steinberg::Vst;
        // (Built whole, by their names: the SDK's event is a union.)
        const auto noteOn = [](float velocity) {
            return Vst::Event{.sampleOffset = 17, .type = Vst::Event::kNoteOnEvent,
                              .noteOn = {.channel = 2, .pitch = 64, .velocity = velocity, .noteId = -1}};
        };
        const auto cc = [](uint8_t controlNumber, int8_t channel, int8_t value, int8_t value2) {
            return Vst::Event{.type = Vst::Event::kLegacyMIDICCOutEvent,
                              .midiCCOut = {.controlNumber = controlNumber, .channel = channel, .value = value, .value2 = value2}};
        };
        // What it became (a status of 0: nothing, which no check below expects).
        const auto midi = [](const Vst::Event& event) { return midiFromVst3(event).value_or(MidiEvent{}); };

        QCOMPARE(int(midi(noteOn(0.5F)).status), 0x92);
        QCOMPARE(int(midi(noteOn(0.5F)).data1), 64);
        QCOMPARE(int(midi(noteOn(0.5F)).data2), 64); // 0.5 of 127
        QCOMPARE(midi(noteOn(0.5F)).sampleOffset, 17);
        QCOMPARE(int(midi(noteOn(0.0F)).data2), 1); // never a note-on at 0 (that is a note-off)

        const Vst::Event off{.type = Vst::Event::kNoteOffEvent, .noteOff = {.channel = 2, .pitch = 64}};
        QCOMPARE(int(midi(off).status), 0x82);
        QCOMPARE(int(midi(off).data1), 64);

        QCOMPARE(int(midi(cc(64, 0, 127, 0)).status), 0xB0); // the sustain pedal
        QCOMPARE(int(midi(cc(64, 0, 127, 0)).data2), 127);
        QCOMPARE(int(midi(cc(Vst::kPitchBend, 1, 5, 64)).status), 0xE1);
        QCOMPARE(int(midi(cc(Vst::kPitchBend, 1, 5, 64)).data1), 5);
        QCOMPARE(int(midi(cc(Vst::kPitchBend, 1, 5, 64)).data2), 64);
        QCOMPARE(int(midi(cc(Vst::kAfterTouch, 0, 90, 0)).status), 0xD0);
        QCOMPARE(int(midi(cc(Vst::kCtrlProgramChange, 0, 7, 0)).status), 0xC0);
        QVERIFY(!midiFromVst3(cc(Vst::kCtrlQuarterFrame, 0, 1, 0)).has_value());
        const Vst::Event expression{.type = Vst::Event::kNoteExpressionValueEvent};
        QVERIFY(!midiFromVst3(expression).has_value());
    }

    // #132: a MIDI FX sending more in a block than its list holds: what did
    // not fit is counted (the strip warns of lost notes), never only refused.
    void aFullMidiOutListCountsWhatItRefuses()
    {
        CountingEventList list{2};
        Steinberg::Vst::Event note{.type = Steinberg::Vst::Event::kNoteOnEvent};
        for (int i = 0; i < 3; ++i) (void)list.addEvent(note);
        QCOMPARE(list.getEventCount(), 2);
        QCOMPARE(list.refused(), 1);
        list.clear(); // (each block)
        QCOMPARE(list.getEventCount(), 0);
        QCOMPARE(list.refused(), 0);
    }

    // #132: an instrument sends no MIDI, so it cannot be a MIDI FX (and gives none).
    void anInstrumentSendsNoMidi()
    {
        if (!QFileInfo::exists(kInstrument)) QSKIP("test instrument not installed");
        auto node = Vst3Node::open(kInstrument, kRate, kBlock);
        QVERIFY2(node.has_value(), node ? "" : qPrintable(node.error().message));
        QVERIFY(!(*node)->sendsMidi());
        std::vector<float> left(kBlock);
        std::vector<float> right(kBlock);
        const std::array keys{MidiEvent{.status = 0x90, .data1 = 60, .data2 = 100, .sampleOffset = 0}};
        (*node)->process(keys, AudioBlock{.left = left.data(), .right = right.data(), .frames = kBlock}, kTime);
        std::array<MidiEvent, 8> out{};
        QCOMPARE((*node)->takeMidiOut(out).count, std::size_t{0});
    }

    void missingBundleIsAnError()
    {
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(u"Plugin not found: C:/nowhere/Nothing.vst3"_s));
        const auto node = Vst3Node::open(u"C:/nowhere/Nothing.vst3"_s, kRate, kBlock);
        QVERIFY(!node);
        QVERIFY(node.error().code == core::ErrorCode::FileNotFound);
    }

    void notAPluginIsAnError()
    {
        // Rejected before the Windows loader ever sees it, and logged.
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(u"is not a \\.vst3 plugin"_s));
        const auto node = Vst3Node::open(QFINDTESTDATA("tst_vst3_node.cpp"), kRate, kBlock);
        QVERIFY(!node);
        QVERIFY(node.error().code == core::ErrorCode::InvalidData);
        QVERIFY2(node.error().message.contains(u"not a .vst3"_s), qPrintable(node.error().message));
    }

    void corruptVst3FailsWithoutWindowsDialog()
    {
        // A file named .vst3 that is not a DLL reaches LoadLibrary. Windows
        // must not show its "Bad Image" dialog (it would block a gig); the
        // failure comes back as an error and the thread error mode is restored.
        QTemporaryDir dir;
        const QString path = dir.filePath(u"Corrupt.vst3"_s);
        {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("MZ this is not a real plugin");
        }
#ifdef Q_OS_WIN
        // The exact Windows loader reason is both returned and logged.
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(u"Corrupt\\.vst3.*LoadLibraryW failed"_s));
        const DWORD before = GetThreadErrorMode();
        const auto node = Vst3Node::open(path, kRate, kBlock);
        QVERIFY(!node);
        QVERIFY(node.error().code == core::ErrorCode::InvalidData);
        QVERIFY2(node.error().message.contains(u"LoadLibraryW failed"_s), qPrintable(node.error().message));
        QCOMPARE(GetThreadErrorMode(), before);
#else
        // The loader's reason is both returned and logged (no dialogs here).
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(u"Corrupt\\.vst3"_s));
        const auto node = Vst3Node::open(path, kRate, kBlock);
        QVERIFY(!node);
        QVERIFY(node.error().code == core::ErrorCode::InvalidData);
        QVERIFY2(node.error().message.contains(u"Corrupt.vst3"_s), qPrintable(node.error().message));
#endif
    }

    // Panic prepares every plugin again (deactivate, activate); a gig presses
    // it many times. The soak saw File handles grow by about 2 a panic.
    void preparingAgainLeaksNoHandles_data()
    {
        QTest::addColumn<QString>("plugin");
        QTest::newRow("instrument") << kInstrument;
        QTest::newRow("effect") << test::kEffect.path;
    }
    void preparingAgainLeaksNoHandles()
    {
        QFETCH(QString, plugin);
        if (!QFileInfo::exists(plugin)) QSKIP("plugin not installed");
        auto node = Vst3Node::open(plugin, kRate, kBlock);
        QVERIFY2(node.has_value(), node ? "" : qPrintable(node.error().message));
        QVERIFY((*node)->prepare(kRate, kBlock).has_value()); // the first round opens what it keeps
        const auto before = test::handlesByType();
        for (int i = 0; i < 30; ++i) QVERIFY((*node)->prepare(kRate, kBlock).has_value());
        const auto after = test::handlesByType();
        for (const auto& [type, count] : after) {
            const int was = before.contains(type) ? before.at(type) : 0;
            QVERIFY2(count <= was + 2, qPrintable(u"%1 handles went from %2 to %3"_s.arg(type).arg(was).arg(count)));
        }
    }

    void instrumentPlaysANote()
    {
        if (!QFileInfo::exists(kInstrument)) QSKIP("The test instrument is not installed");
        auto node = Vst3Node::open(kInstrument, kRate, kBlock);
        QVERIFY2(node.has_value(), node ? "" : qPrintable(node.error().message));
        QVERIFY((*node)->isInstrument());
        QVERIFY(!(*node)->name().isEmpty());

        std::vector<float> left(kBlock);
        std::vector<float> right(kBlock);
        const std::array on{MidiEvent{.status = 0x90, .data1 = 60, .data2 = 110, .sampleOffset = 0}};
        float loudest = 0.0F;
        for (int block = 0; block < 40; ++block) {
            (*node)->process(block == 0 ? std::span<const MidiEvent>(on) : std::span<const MidiEvent>(),
                             AudioBlock{.left = left.data(), .right = right.data(), .frames = kBlock}, kTime);
            loudest = std::max(loudest, blockPeak(left, right));
        }
        QVERIFY2(loudest > 0.001F, "piano produced silence");
        QVERIFY(!(*node)->takeProblems().any());

        // A block bigger than prepared is refused (silence) and counted, not ignored.
        std::vector<float> bigLeft(static_cast<std::size_t>(kBlock) * 2);
        std::vector<float> bigRight(static_cast<std::size_t>(kBlock) * 2);
        (*node)->process({}, AudioBlock{.left = bigLeft.data(), .right = bigRight.data(), .frames = kBlock * 2}, kTime);
        const auto problems = (*node)->takeProblems();
        QCOMPARE(problems.oversizedBlocks, uint64_t{1});
        QVERIFY(!(*node)->takeProblems().any()); // taking resets
    }

    // Velocity reaches the plugin: the same key, softly and hard (as the
    // keyboard sends them: measured 13 to 85 from an Impact GXP61).
    void softNotesPlaySofterThanHardOnes()
    {
        if (!QFileInfo::exists(kInstrument)) QSKIP("The test instrument is not installed");
#ifndef Q_OS_WIN
        // (It needs an instrument that plays softer when struck softer: Piano
        // V2 does; Surge XT's default patch plays every note alike.)
        QSKIP("The test instrument here (Surge XT) has a default sound that does not follow velocity");
#endif
        auto play = [](uint8_t velocity) {
            auto node = Vst3Node::open(kInstrument, kRate, kBlock);
            if (!node) return -1.0F;
            return loudestFrom(**node, 40, 0, [velocity](int block) {
                return block == 0 ? std::vector<MidiEvent>{MidiEvent{.status = 0x90, .data1 = 60, .data2 = velocity}}
                                  : std::vector<MidiEvent>{};
            });
        };
        const float soft = play(20);
        const float hard = play(120);
        qInfo() << "velocity 20 peak" << soft << "velocity 120 peak" << hard;
        QVERIFY(soft > 0.0F && hard > 0.0F);
        QVERIFY2(soft < hard * 0.7F, qPrintable(u"soft %1, hard %2"_s.arg(soft).arg(hard)));
    }

    // The sustain pedal (controller 64, as the keyboard sends it) holds a
    // released note: it still sounds long after the key is let go.
    void theSustainPedalHoldsReleasedNotes()
    {
        if (!QFileInfo::exists(kInstrument)) QSKIP("The test instrument is not installed");
        constexpr int kRelease = 10;     // key let go (~53 ms at 256 frames, 48 kHz)
        constexpr int kListenFrom = 120; // ~0.6 s after
        auto afterRelease = [](bool pedal) {
            auto node = Vst3Node::open(kInstrument, kRate, kBlock);
            if (!node) return -1.0F;
            return loudestFrom(**node, 160, kListenFrom, [pedal](int block) {
                std::vector<MidiEvent> events;
                if (block == 0) {
                    if (pedal) events.push_back(MidiEvent{.status = 0xB0, .data1 = 64, .data2 = 127}); // sustain on
                    events.push_back(MidiEvent{.status = 0x90, .data1 = 60, .data2 = 100});
                }
                if (block == kRelease) events.push_back(MidiEvent{.status = 0x80, .data1 = 60, .data2 = 0});
                return events;
            });
        };
        const float damped = afterRelease(false);
        const float held = afterRelease(true);
        qInfo() << "after release: without pedal" << damped << "with pedal" << held;
        QVERIFY(damped >= 0.0F && held >= 0.0F);
        QVERIFY2(held > damped * 3.0F && held > 0.001F, qPrintable(u"without pedal %1, with pedal %2"_s.arg(damped).arg(held)));
    }

    // A parameter the plugin moves itself (its own MIDI mapping: a controller
    // reaches a hidden helper parameter, which moves the real one) shows in its
    // own window, as one the host sets does (#60).
    void aPluginsOwnParameterMovesShowInItsWindow()
    {
        const QString analogLab = u"C:/Program Files/Common Files/VST3/Arturia/Analog Lab V.vst3"_s;
        if (!QFileInfo::exists(analogLab)) QSKIP("Arturia Analog Lab V is not installed");
        auto node = Vst3Node::open(analogLab, kRate, kBlock);
        QVERIFY2(node.has_value(), node ? "" : qPrintable(node.error().message));
        std::vector<float> left(kBlock);
        std::vector<float> right(kBlock);
        const auto play = [&](std::vector<MidiEvent> events, int blocks) {
            for (int block = 0; block < blocks; ++block) {
                (*node)->process(block == 0 ? std::span<const MidiEvent>(events) : std::span<const MidiEvent>(),
                                 AudioBlock{.left = left.data(), .right = right.data(), .frames = kBlock}, kTime);
            }
        };
        play({}, 20);
        (*node)->showParameterChanges();
        const std::vector<Vst3Node::Parameter> parameters = (*node)->parameters();
        std::vector<double> before;
        before.reserve(parameters.size());
        std::ranges::transform(parameters, std::back_inserter(before),
                               [&node](const Vst3Node::Parameter& p) { return (*node)->parameterValue(p.id); });

        // The mod wheel and a few knobs, all the way up, as a KeyLab's factory mapping sends them.
        play({MidiEvent{.status = 0xB0, .data1 = 1, .data2 = 127}, MidiEvent{.status = 0xB0, .data1 = 74, .data2 = 127},
              MidiEvent{.status = 0xB0, .data1 = 71, .data2 = 127}, MidiEvent{.status = 0xB0, .data1 = 76, .data2 = 127}},
             20);
        (*node)->showParameterChanges();
        // Only what it moved itself counts: not the parameters the knobs set directly.
        std::vector<uint32_t> setByKnobs;
        for (const int cc : {1, 74, 71, 76}) {
            if (const auto mapped = (*node)->controllerParameter(0, cc)) setByKnobs.push_back(*mapped);
        }
        int moved = 0;
        for (std::size_t i = 0; i < parameters.size(); ++i) {
            if (std::ranges::find(setByKnobs, parameters.at(i).id) != setByKnobs.end()) continue;
            if (std::abs((*node)->parameterValue(parameters.at(i).id) - before.at(i)) > 1e-6) ++moved;
        }
        qInfo() << "parameters it moved itself, shown:" << moved << "of" << parameters.size() << "(set by the knobs:"
                << setByKnobs.size() << ")";
        QVERIFY2(moved > 0, "the plugin moved its own parameters, and its window showed none of it");
    }

    // A value the plugin reports while playing (outputParameterChanges: FabFilter
    // Pro-DS reports parameter 0x40000003 as sound goes through it, measured)
    // reaches its own window (#60).
    void aValueThePluginReportsShowsInItsWindow()
    {
        const QString proDs = u"C:/Program Files/Common Files/VST3/FabFilter/FabFilter Pro-DS.vst3"_s;
        if (!QFileInfo::exists(proDs)) QSKIP("FabFilter Pro-DS not installed");
        constexpr uint32_t kReported = 0x40000003;
        auto node = Vst3Node::open(proDs, kRate, kBlock);
        QVERIFY2(node.has_value(), node ? "" : qPrintable(node.error().message));
        (*node)->showParameterChanges();
        const double before = (*node)->parameterValue(kReported);
        std::vector<float> left(kBlock);
        std::vector<float> right(kBlock);
        double phase = 0.0;
        for (int block = 0; block < 80; ++block) { // a loud 7 kHz hiss, what a de-esser works on
            for (int i = 0; i < kBlock; ++i) {
                left.at(static_cast<std::size_t>(i)) = right.at(static_cast<std::size_t>(i)) = 0.8F * static_cast<float>(std::sin(phase));
                phase += 2.0 * std::numbers::pi * 7000.0 / kRate;
            }
            (*node)->process({}, AudioBlock{.left = left.data(), .right = right.data(), .frames = kBlock}, kTime);
        }
        (*node)->showParameterChanges();
        const double after = (*node)->parameterValue(kReported);
        qInfo() << "reported value in its window: before" << before << "after" << after;
        QVERIFY2(std::abs(after - before) > 1e-6, "the value the plugin reported never reached its window");
    }

    // A key pressed again while the instrument still holds it (its key-up lost
    // on the way: a keyboard's firmware, a USB hiccup) leaves no voice that
    // nothing can end: one key-up stops it like a single press (#53).
    void aRepeatedKeyPressEndsWithOneKeyUp()
    {
        // (The instrument in the report: it keeps a voice for each press, and its
        // first sound holds while the key is down. The test piano and Arturia's
        // B-3 end both presses with one key-up, so they cannot show it.)
        const QString analogLab = u"C:/Program Files/Common Files/VST3/Arturia/Analog Lab V.vst3"_s;
        if (!QFileInfo::exists(analogLab)) QSKIP("Arturia Analog Lab V is not installed");
        constexpr int kRelease = 10;
        constexpr int kListenFrom = 120;
        // How loud while held, and after the key-up (silence 0.6 s later or a voice ringing on).
        struct Heard
        {
            float held = -1.0F;
            float after = -1.0F;
        };
        auto play = [&analogLab](int presses) {
            auto node = Vst3Node::open(analogLab, kRate, kBlock);
            if (!node) return Heard{};
            std::vector<float> left(kBlock);
            std::vector<float> right(kBlock);
            Heard heard{.held = 0.0F, .after = 0.0F};
            for (int block = 0; block < 160; ++block) {
                std::vector<MidiEvent> events;
                if (block < presses) events.push_back(MidiEvent{.status = 0x90, .data1 = 60, .data2 = 100});
                if (block == kRelease) events.push_back(MidiEvent{.status = 0x80, .data1 = 60, .data2 = 0});
                (*node)->process(std::span<const MidiEvent>(events), AudioBlock{.left = left.data(), .right = right.data(), .frames = kBlock}, kTime);
                const float peak = blockPeak(left, right);
                if (block < kRelease) heard.held = std::max(heard.held, peak);
                if (block >= kListenFrom) heard.after = std::max(heard.after, peak);
            }
            return heard;
        };
        const Heard once = play(1);
        const Heard twice = play(2);
        qInfo() << "held: once" << once.held << "twice" << twice.held << "| after release: once" << once.after << "twice" << twice.after;
        // (It played: a silent instrument would pass the check below for nothing.)
        QVERIFY2(once.held > 0.01F && twice.held > 0.01F, qPrintable(u"held once %1, twice %2"_s.arg(once.held).arg(twice.held)));
        QVERIFY2(twice.after <= (once.after * 2.0F) + 0.0005F, qPrintable(u"pressed once %1, pressed twice %2"_s.arg(once.after).arg(twice.after)));
    }

    // The keyboard's universal controllers reach the instrument: VST3 takes
    // no raw controllers, so each goes to the parameter the plugin assigns
    // it (the mod wheel, volume, expression and sustain at least; breath,
    // foot and pan when it takes them), on every channel.
    void theUniversalControllersReachTheInstrument()
    {
        if (!QFileInfo::exists(kInstrument)) QSKIP("The test instrument is not installed");
        auto node = Vst3Node::open(kInstrument, kRate, kBlock);
        QVERIFY(node.has_value());
        for (const int cc : {1, 2, 4, 7, 10, 11, 64}) {
            qInfo().noquote() << "CC" << cc << "moves parameter" << ((*node)->controllerParameter(0, cc) ? u"yes"_s : u"no"_s);
        }
        for (const int cc : {1, 7, 11, 64}) {
            QVERIFY2((*node)->controllerParameter(0, cc).has_value(), qPrintable(u"CC %1 does not reach the instrument"_s.arg(cc)));
            QVERIFY2((*node)->controllerParameter(15, cc).has_value(), qPrintable(u"CC %1 on channel 16 does not reach it"_s.arg(cc)));
        }
        QVERIFY(!(*node)->controllerParameter(16, 1).has_value()); // no such channel
    }

    void stateMovesToAFreshInstance()
    {
        // How a plugin is reloaded (e.g. at another window size) without losing its sound.
        if (!QFileInfo::exists(kInstrument)) QSKIP("The test instrument is not installed");
        auto first = Vst3Node::open(kInstrument, kRate, kBlock);
        QVERIFY(first.has_value());
        QCOMPARE((*first)->bundlePath(), kInstrument);
        const auto saved = (*first)->saveState();
        QVERIFY2(saved.has_value(), saved ? "" : qPrintable(saved.error().message));
        QVERIFY(!saved->component.isEmpty());

        auto second = Vst3Node::open(kInstrument, kRate, kBlock);
        QVERIFY(second.has_value());
        const auto restored = (*second)->restoreState(*saved);
        QVERIFY2(restored.has_value(), restored ? "" : qPrintable(restored.error().message));
        const auto again = (*second)->saveState();
        QVERIFY(again.has_value());
        QCOMPARE(again->component.size(), saved->component.size());
    }

    void stateIsStoredCompactly()
    {
        if (!QFileInfo::exists(kInstrument)) QSKIP("The test instrument is not installed");
        auto node = Vst3Node::open(kInstrument, kRate, kBlock);
        QVERIFY(node.has_value());
        const auto saved = (*node)->saveState();
        QVERIFY(saved.has_value());
        const QByteArray bytes = saved->encode();
        QVERIFY(bytes.size() < saved->component.size()); // compressed; Arturia's two identical copies stored once
        const auto decoded = Vst3Node::State::decode(bytes);
        QVERIFY2(decoded.has_value(), decoded ? "" : qPrintable(decoded.error().message));
        QCOMPARE(decoded->component, saved->component);
        QCOMPARE(decoded->controller, saved->controller);
    }

    void differentControllerStateSurvivesEncoding()
    {
        const Vst3Node::State state{.component = QByteArray("component bytes"), .controller = QByteArray("controller bytes")};
        const auto decoded = Vst3Node::State::decode(state.encode());
        QVERIFY(decoded.has_value());
        QCOMPARE(decoded->component, state.component);
        QCOMPARE(decoded->controller, state.controller);
    }

    void brokenStateIsAnError()
    {
        for (const QByteArray& junk : {QByteArray(), QByteArray("junk"), QByteArray("GCS1 not compressed")}) {
            const auto decoded = Vst3Node::State::decode(junk);
            QVERIFY(!decoded);
            QVERIFY(decoded.error().code == core::ErrorCode::InvalidData);
        }
    }

    void pluginEditsAreNoticed()
    {
        ComponentHandler handler;
        QVERIFY(!handler.takeEdited());
        handler.beginEdit(1);
        handler.performEdit(1, 0.5); // a knob turned in the plugin's window
        handler.endEdit(1);
        QVERIFY(handler.takeEdited());
        QVERIFY(!handler.takeEdited()); // reported once

        handler.restartComponent(Steinberg::Vst::kLatencyChanged); // not a settings change
        QVERIFY(!handler.takeEdited());
        handler.restartComponent(Steinberg::Vst::kParamValuesChanged); // a preset chosen in the plugin
        QVERIFY(handler.takeEdited());

        void* second = nullptr;
        // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-array-to-pointer-decay): a VST3 interface id is a raw TUID array by design
        QCOMPARE(handler.queryInterface(Steinberg::Vst::IComponentHandler2::iid, &second), Steinberg::kResultOk);
        static_cast<Steinberg::Vst::IComponentHandler2*>(second)->setDirty(true);
        QVERIFY(handler.takeEdited());
    }

    // A new sound chosen in the plugin (a preset: every value to be read
    // again, or many moved at once) is told apart from a knob turned.
    void aNewSoundIsToldFromAKnobTurned()
    {
        ComponentHandler handler;
        constexpr uint32_t kBurst = PluginNode::kPresetBurst;
        QVERIFY(!handler.takeSoundChanged(kBurst));
        for (Steinberg::Vst::ParamID id = 0; id < 3; ++id) handler.performEdit(1, 0.1 * id); // a knob turned
        QVERIFY(!handler.takeSoundChanged(kBurst));
        handler.restartComponent(Steinberg::Vst::kLatencyChanged); // not a sound
        QVERIFY(!handler.takeSoundChanged(kBurst));
        handler.restartComponent(Steinberg::Vst::kParamValuesChanged); // a preset chosen
        QVERIFY(handler.takeSoundChanged(kBurst));
        QVERIFY(!handler.takeSoundChanged(kBurst)); // reported once
        for (Steinberg::Vst::ParamID id = 0; id < 40; ++id) handler.performEdit(id, 0.5); // a preset, value by value
        QVERIFY(handler.takeSoundChanged(kBurst));
        QVERIFY(!handler.takeSoundChanged(kBurst)); // counted afresh
    }

    // #133: a plugin hears the song playing, or stopped (its strip is outside
    // its section), and in both where the music is, so tempo-synced delays
    // keep their time.
    void aPluginHearsWhetherTheSongPlays()
    {
        using Steinberg::Vst::ProcessContext;
        TimeInfo time{.tempo = 96.0, .sampleRate = kRate, .samplePosition = 4800, .ppqPosition = 0.4,
                      .barStartPpq = 0.0, .timeSigNumerator = 3, .timeSigDenominator = 4};
        constexpr auto kKnown = ProcessContext::kTempoValid | ProcessContext::kTimeSigValid |
                                ProcessContext::kProjectTimeMusicValid | ProcessContext::kBarPositionValid |
                                ProcessContext::kContTimeValid;
        ProcessContext context{};
        fillVst3Context(context, time);
        QCOMPARE(context.state, static_cast<Steinberg::uint32>(ProcessContext::kPlaying | kKnown));
        QCOMPARE(context.tempo, 96.0);
        QCOMPARE(context.timeSigNumerator, 3);
        QCOMPARE(context.projectTimeSamples, Steinberg::int64{4800});
        QCOMPARE(context.projectTimeMusic, 0.4);

        time.playing = false;
        fillVst3Context(context, time);
        QCOMPARE(context.state, static_cast<Steinberg::uint32>(kKnown));
        QCOMPARE(context.tempo, 96.0);
        QCOMPARE(context.projectTimeMusic, 0.4);
    }

    void instancesOfAPluginShareOneLibrary()
    {
        if (!QFileInfo::exists(kInstrument)) QSKIP("The test instrument is not installed");
        const std::size_t before = PluginModules::loadedCount();
        {
            auto first = Vst3Node::open(kInstrument, kRate, kBlock);
            auto second = Vst3Node::open(kInstrument, kRate, kBlock);
            QVERIFY(first.has_value() && second.has_value());
            QCOMPARE(PluginModules::loadedCount(), before + 1); // one library, two instances

            first->reset(); // one goes: the other still plays
            std::vector<float> left(kBlock), right(kBlock);
            float peak = 0.0F;
            const std::array on{MidiEvent{.status = 0x90, .data1 = 60, .data2 = 110, .sampleOffset = 0}};
            for (int block = 0; block < 40; ++block) {
                (*second)->process(block == 0 ? std::span<const MidiEvent>(on) : std::span<const MidiEvent>(),
                                   AudioBlock{.left = left.data(), .right = right.data(), .frames = kBlock}, kTime);
                peak = std::max(peak, blockPeak(left, right));
            }
            QVERIFY2(peak > 0.001F, "the remaining instance went silent");
        }
        QCOMPARE(PluginModules::loadedCount(), before); // the last one went: the library is unloaded
    }

    void sidechainEffectLoads()
    {
        // FabFilter Pro-DS (has a sidechain bus) crashed during activation when
        // setupProcessing ran before the buses were activated.
        const QString proDs = u"C:/Program Files/Common Files/VST3/FabFilter/FabFilter Pro-DS.vst3"_s;
        if (!QFileInfo::exists(proDs)) QSKIP("FabFilter Pro-DS not installed");
        auto node = Vst3Node::open(proDs, kRate, kBlock);
        QVERIFY2(node.has_value(), node ? "" : qPrintable(node.error().message));
        std::vector<float> left(kBlock, 0.1F);
        std::vector<float> right(kBlock, 0.1F);
        (*node)->process({}, AudioBlock{.left = left.data(), .right = right.data(), .frames = kBlock}, kTime);
        QVERIFY(!(*node)->takeProblems().any());
    }

    void effectPassesAudioThrough()
    {
        if (!QFileInfo::exists(kEffect)) QSKIP("The test effect is not installed");
        auto node = Vst3Node::open(kEffect, kRate, kBlock);
        QVERIFY2(node.has_value(), node ? "" : qPrintable(node.error().message));
        QVERIFY(!(*node)->isInstrument());

        std::vector<float> left(kBlock);
        std::vector<float> right(kBlock);
        float loudest = 0.0F;
        for (int block = 0; block < 20; ++block) {
            for (int i = 0; i < kBlock; ++i) {
                const double t = static_cast<double>(block * kBlock + i) / kRate;
                left.at(static_cast<std::size_t>(i)) = right.at(static_cast<std::size_t>(i)) =
                    static_cast<float>(0.5 * std::sin(2.0 * std::numbers::pi * 440.0 * t));
            }
            (*node)->process({}, AudioBlock{.left = left.data(), .right = right.data(), .frames = kBlock}, kTime);
            loudest = std::max(loudest, blockPeak(left, right));
        }
        QVERIFY2(loudest > 0.1F, "EQ swallowed the signal");
    }
};

QTEST_GUILESS_MAIN(TestVst3Node)
#include "tst_vst3_node.moc"
