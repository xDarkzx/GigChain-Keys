#include "MidiRouter.h"
#include "RenderGraph.h"

#include <QtTest>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <utility>
#include <cstdlib>
#include <new>
#include <span>
#include <vector>

// Counts heap allocations made while `t_countAllocations` is set on this thread,
// so tests can prove render() never allocates. Replacing the global operator
// new takes mutable globals and malloc/free: that is what it is.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables, cppcoreguidelines-no-malloc)
namespace {
thread_local bool t_countAllocations = false;
std::atomic<int> g_allocations{0};
} // namespace

void* operator new(std::size_t size)
{
    if (t_countAllocations) g_allocations.fetch_add(1);
    if (void* p = std::malloc(size == 0 ? 1 : size)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables, cppcoreguidelines-no-malloc)

using namespace gigchain;
using namespace gigchain::engine;
using namespace Qt::StringLiterals;

namespace {

constexpr int kFrames = 64;

// Instrument that outputs a constant value while any note is held, and
// records what reaches it: events, the time, and parameter changes.
class HeldNoteNode final : public INode
{
public:
    explicit HeldNoteNode(float value) : m_value(value) {}
    core::Result<void> prepare(double, int) override { return {}; }
    void process(std::span<const MidiEvent> events, AudioBlock out, const TimeInfo& time) override
    {
        lastTime = time;
        for (const MidiEvent& e : events) {
            received.push_back(e);
            // Keys are held one by one: a note-off ends only its own note.
            const bool on = (e.status & 0xF0) == 0x90 && e.data2 > 0;
            if (on && !m_keys.at(e.data1)) ++m_held;
            if (!on && ((e.status & 0xF0) == 0x80 || (e.status & 0xF0) == 0x90) && m_keys.at(e.data1)) --m_held;
            if ((e.status & 0xF0) == 0x80 || (e.status & 0xF0) == 0x90) m_keys.at(e.data1) = on;
        }
        const float v = m_held > 0 ? m_value : 0.0F;
        std::fill_n(out.left, out.frames, v);
        std::fill_n(out.right, out.frames, v);
    }
    void queueParameter(uint32_t id, double value, int32_t) noexcept override
    {
        if (parameterCount < parameters.size()) parameters.at(parameterCount++) = {id, value};
    }
    [[nodiscard]] bool holdsNotes() const noexcept override { return m_held > 0; }
    [[nodiscard]] double parameterValue(uint32_t) const override { return shown; }
    double shown = -1.0; // every parameter's value as the plugin shows it (below 0: not known)
    std::vector<MidiEvent> received; // test-only; reserved before render
    std::array<std::pair<uint32_t, double>, 16> parameters{}; // the first 16 parameter changes
    std::size_t parameterCount = 0;
    TimeInfo lastTime;
private:
    float m_value;
    int m_held = 0;
    std::array<bool, 128> m_keys{};
};

// Effect that computes out = (in + add) * mul, so ordering is observable.
class MathEffect final : public INode
{
public:
    MathEffect(float add, float mul) : m_add(add), m_mul(mul) {}
    core::Result<void> prepare(double, int) override { return {}; }
    void process(std::span<const MidiEvent>, AudioBlock io, const TimeInfo&) override
    {
        const auto frames = static_cast<std::size_t>(io.frames);
        const auto shape = [this](float sample) { return (sample + m_add) * m_mul; };
        std::ranges::transform(std::span(io.left, frames), io.left, shape);
        std::ranges::transform(std::span(io.right, frames), io.right, shape);
    }
private:
    float m_add;
    float m_mul;
};

// A MIDI FX plugin (#132): sends out each note it is played an octave up,
// the rest as it came; its own sound (a plugin's synth) must never be heard.
class OctaveUpMidiFx final : public INode
{
public:
    core::Result<void> prepare(double, int) override { return {}; }
    void process(std::span<const MidiEvent> events, AudioBlock io, const TimeInfo&) override
    {
        ++processed;
        heard = std::max(heard, std::abs(*io.left)); // (what was in its audio when it was called)
        m_count = 0;
        for (MidiEvent e : events) {
            if ((e.status & 0xE0) == 0x80) e.data1 = static_cast<uint8_t>(e.data1 + 12); // a note on or off
            if (m_count < m_out.size()) m_out.at(m_count++) = e;
        }
        std::fill_n(io.left, io.frames, 0.9F);
        std::fill_n(io.right, io.frames, 0.9F);
    }
    [[nodiscard]] bool sendsMidi() const noexcept override { return true; }
    MidiOutTaken takeMidiOut(std::span<MidiEvent> into) noexcept override
    {
        const std::size_t count = std::min(m_count, into.size());
        std::copy_n(m_out.begin(), count, into.begin());
        return MidiOutTaken{.count = count, .dropped = m_count - count};
    }
    int processed = 0;   // blocks it was called for
    float heard = 0.0F;  // the loudest audio it was handed
private:
    std::array<MidiEvent, 64> m_out{};
    std::size_t m_count = 0;
};

// Effect that passes its audio through and keeps the time it was last given.
class ClockEffect final : public INode
{
public:
    core::Result<void> prepare(double, int) override { return {}; }
    void process(std::span<const MidiEvent>, AudioBlock, const TimeInfo& time) override { lastTime = time; }
    TimeInfo lastTime;
};

MidiEvent noteOn(uint8_t note, uint8_t channel = 0) { return MidiEvent{static_cast<uint8_t>(0x90 | channel), note, 100, 0}; }

// Any other message: a controller, a note-off.
MidiEvent cc(uint8_t status, uint8_t data1, uint8_t data2)
{
    return MidiEvent{.status = status, .data1 = data1, .data2 = data2, .sampleOffset = 0};
}

struct Output
{
    std::vector<float> left = std::vector<float>(kFrames, -1.0F);
    std::vector<float> right = std::vector<float>(kFrames, -1.0F);
    AudioBlock block() { return AudioBlock{left.data(), right.data(), kFrames}; }
};

// Renders on until a fader, pan, mute, solo or send change has glided to
// where it was set (gains glide there in about 17 ms, never jump: a click).
void settle(RenderGraph& graph, Output& out, float masterGain = 1.0F)
{
    for (int block = 0; block < 40; ++block) graph.render({}, out.block(), masterGain); // 40 x 64 frames: 53 ms
}

StripSpec strip(std::shared_ptr<INode> instrument, const RouteSettings& route = {}, double volumeDb = 0.0)
{
    StripSpec spec;
    spec.id = core::ChannelId::generate();
    spec.route = route;
    spec.instrument = std::move(instrument);
    spec.volumeDb = volumeDb;
    return spec;
}

} // namespace

class TestRenderGraph : public QObject
{
    Q_OBJECT

private slots:
    // A channel set to ignore a pedal or controller does not get it (the pad
    // that ignores the sustain pedal while the piano holds); the rest, and
    // other channels, still do.
    void aChannelIgnoresWhatItIsSetNotToTake()
    {
        using namespace midi_filter;
        const RouteSettings pad{.ignores = kSustain | kPitchBend | kAftertouch};
        const MidiEvent sustain = cc(0xB0, 64, 127);
        const MidiEvent expression = cc(0xB1, 11, 90);
        const MidiEvent modWheel = cc(0xB0, 1, 70);
        const MidiEvent bend = cc(0xE0, 0, 80);
        const MidiEvent pressure = cc(0xD0, 60, 0);
        const MidiEvent keyPressure = cc(0xA0, 60, 50);
        const MidiEvent volume = cc(0xB0, 7, 100);
        QVERIFY(!routeEvent(sustain, pad).has_value());
        QVERIFY(!routeEvent(bend, pad).has_value());
        QVERIFY(!routeEvent(pressure, pad).has_value());
        QVERIFY(!routeEvent(keyPressure, pad).has_value());
        QVERIFY(routeEvent(expression, pad).has_value()); // not ignored
        QVERIFY(routeEvent(modWheel, pad).has_value());
        QVERIFY(routeEvent(volume, pad).has_value());       // other controllers always pass
        QVERIFY(routeEvent(noteOn(60), pad).has_value()); // notes too

        const RouteSettings lead{.ignores = kExpression | kModWheel};
        QVERIFY(!routeEvent(expression, lead).has_value());
        QVERIFY(!routeEvent(modWheel, lead).has_value());
        QVERIFY(routeEvent(sustain, lead).has_value());

        const RouteSettings piano; // takes everything
        for (const MidiEvent& e : {sustain, expression, modWheel, bend, pressure, keyPressure}) QVERIFY(routeEvent(e, piano).has_value());
    }

    // Two keyboards, two sounds (issue #51): a channel set to one keyboard
    // hears only that one, its notes and its pedals; a channel set to none
    // hears both; the app's own notes (the on-screen keyboard) reach all.
    // A keyboard keeps its number by name, so it is known again when it
    // comes back.
    void aChannelHearsOnlyItsKeyboard()
    {
        const uint16_t lower = keyboardSource(u"Keystation 61 MK3"_s);
        const uint16_t upper = keyboardSource(u"Nord Stage 3 MIDI"_s);
        QVERIFY(lower != 0 && upper != 0 && lower != upper);
        QCOMPARE(keyboardSource(u"Keystation 61 MK3"_s), lower); // plugged back in: the same

        const auto from = [](MidiEvent e, uint16_t source) {
            e.source = source;
            return e;
        };
        const RouteSettings organ{.source = upper};
        const RouteSettings any;
        QVERIFY(routeEvent(from(noteOn(60), upper), organ).has_value());
        QVERIFY(!routeEvent(from(noteOn(60), lower), organ).has_value());
        QVERIFY(!routeEvent(from(cc(0xB0, 64, 127), lower), organ).has_value()); // the other's sustain pedal too
        QVERIFY(routeEvent(from(noteOn(60), 0), organ).has_value());             // the on-screen keyboard
        QVERIFY(routeEvent(from(noteOn(60), lower), any).has_value());
        QVERIFY(routeEvent(from(noteOn(60), upper), any).has_value());

        // Its keyboard while it plays; not plugged in (or buttons and knobs only): every keyboard.
        QCOMPARE(routeSourceFor(u"Nord Stage 3 MIDI"_s, {u"Nord Stage 3 MIDI"_s, u"Keystation 61 MK3"_s}), upper);
        QCOMPARE(routeSourceFor(u"Nord Stage 3 MIDI"_s, {u"Keystation 61 MK3"_s}), uint16_t{0});
        QCOMPARE(routeSourceFor(QString(), {u"Nord Stage 3 MIDI"_s}), uint16_t{0});
    }

    void routerFiltersAndTransposes()
    {
        const RouteSettings split{48, 59, 12, 0};
        QVERIFY(!routeEvent(noteOn(47), split).has_value());
        QVERIFY(!routeEvent(noteOn(60), split).has_value());
        const auto routed = routeEvent(noteOn(48), split);
        if (!routed) QFAIL("a note inside the split was not routed");
        QCOMPARE(int(routed->data1), 60);

        const RouteSettings channel2{0, 127, 0, 2};
        QVERIFY(!routeEvent(noteOn(60, 0), channel2).has_value());
        QVERIFY(routeEvent(noteOn(60, 1), channel2).has_value());

        const RouteSettings up{0, 127, 48, 0};
        QVERIFY(!routeEvent(noteOn(100), up).has_value()); // pushed past 127

        const MidiEvent sustain{0xB0, 64, 127, 0};
        const auto cc = routeEvent(sustain, split);
        if (!cc) QFAIL("a controller did not reach the layer"); // controllers reach every layer
        QCOMPARE(int(cc->data1), 64);

        const MidiEvent clock{0xF8, 0, 0, 0};
        QVERIFY(!routeEvent(clock, RouteSettings{}).has_value());
    }

    // The whole rig's transpose (stamped on the event) adds to the channel's,
    // but a split is still the keys as played: the bass keys stay the bass.
    void globalTransposeAddsAndKeepsTheSplit()
    {
        const RouteSettings bass{.keyLow = 0, .keyHigh = 59, .transpose = -12};
        MidiEvent low = noteOn(59);
        low.transpose = 2;
        const auto routed = routeEvent(low, bass);
        if (!routed) QFAIL("a bass key transposed up left the bass split");
        QCOMPARE(int(routed->data1), 59 - 12 + 2);
        MidiEvent high = noteOn(60);
        high.transpose = -2; // (60 - 2 = 58 is in range, but key 60 was played above the split)
        QVERIFY(!routeEvent(high, bass).has_value());
    }

    void emptyGraphRendersSilence()
    {
        RenderGraph graph({}, 48000.0, kFrames);
        Output out;
        graph.render({}, out.block(), 1.0F);
        QVERIFY(std::all_of(out.left.begin(), out.left.end(), [](float v) { return v == 0.0F; }));
    }

    void instrumentPlaysAtUnityAndVolumeScales()
    {
        std::vector<StripSpec> specs;
        specs.push_back(strip(std::make_shared<HeldNoteNode>(0.5F), {}, -6.0));
        RenderGraph graph(std::move(specs), 48000.0, kFrames);
        Output out;
        const MidiEvent events[] = {noteOn(60)};
        graph.render(events, out.block(), 1.0F);
        QVERIFY(std::abs(out.left[0] - 0.5F * 0.50119F) < 1e-4F);
        QVERIFY(std::abs(out.right[kFrames - 1] - out.left[0]) < 1e-6F);

        graph.strip(0)->setVolumeDb(0.0);
        settle(graph, out);
        QVERIFY2(std::abs(out.left.front() - 0.5F) < 1e-6F, qPrintable(QString::number(out.left.front(), 'g', 9)));

        graph.render({}, out.block(), 0.5F); // master gain
        QVERIFY(std::abs(out.left[0] - 0.25F) < 1e-6F);
    }

    void muteAndSoloSilence()
    {
        std::vector<StripSpec> specs;
        specs.push_back(strip(std::make_shared<HeldNoteNode>(0.25F)));
        specs.push_back(strip(std::make_shared<HeldNoteNode>(0.5F)));
        RenderGraph graph(std::move(specs), 48000.0, kFrames);
        Output out;
        const MidiEvent events[] = {noteOn(60)};
        graph.render(events, out.block(), 1.0F);
        QVERIFY(std::abs(out.left[0] - 0.75F) < 1e-6F);

        graph.strip(1)->setMute(true);
        settle(graph, out);
        QVERIFY(std::abs(out.left[0] - 0.25F) < 1e-6F);

        graph.strip(1)->setMute(false);
        graph.strip(1)->setSolo(true);
        settle(graph, out);
        QVERIFY2(std::abs(out.left.front() - 0.5F) < 1e-6F, qPrintable(QString::number(out.left.front(), 'g', 9)));
    }

    void panMovesSoundAcrossTheStereoField()
    {
        std::vector<StripSpec> specs;
        specs.push_back(strip(std::make_shared<HeldNoteNode>(1.0F)));
        RenderGraph graph(std::move(specs), 48000.0, kFrames);
        Output out;
        const MidiEvent on[] = {noteOn(60)};
        graph.render(on, out.block(), 1.0F); // centre: unity on both sides
        QVERIFY(std::abs(out.left[0] - 1.0F) < 1e-5F && std::abs(out.right[0] - 1.0F) < 1e-5F);

        graph.strip(0)->setPan(-1.0);
        settle(graph, out);
        QVERIFY(out.left[0] > 1.3F && std::abs(out.right[0]) < 1e-5F); // hard left, +3 dB law

        graph.strip(0)->setPan(0.5);
        settle(graph, out);
        QVERIFY(out.right[0] > out.left[0] && out.left[0] > 0.0F);
    }

    void effectsRunInOrder()
    {
        StripSpec spec = strip(std::make_shared<HeldNoteNode>(1.0F));
        spec.effects.push_back(std::make_shared<MathEffect>(1.0F, 1.0F)); // +1
        spec.effects.push_back(std::make_shared<MathEffect>(0.0F, 2.0F)); // *2
        std::vector<StripSpec> specs;
        specs.push_back(std::move(spec));
        RenderGraph graph(std::move(specs), 48000.0, kFrames);
        Output out;
        const MidiEvent events[] = {noteOn(60)};
        graph.render(events, out.block(), 1.0F);
        QCOMPARE(out.left[0], 4.0F); // (1 + 1) * 2, not 1 * 2 + 1
    }

    // A channel's send goes (after its fader) through the aux effects and
    // comes back into the mix beside the dry sound: none sent, none back; a
    // muted channel sends nothing; with no aux effects a send changes nothing.
    void aSendGoesThroughTheAuxEffectsIntoTheMix()
    {
        const auto build = [](double sendDb, bool withAux) {
            StripSpec spec = strip(std::make_shared<HeldNoteNode>(0.5F));
            spec.sendDb = sendDb;
            std::vector<StripSpec> specs;
            specs.push_back(std::move(spec));
            std::vector<std::shared_ptr<INode>> aux;
            if (withAux) aux.push_back(std::make_shared<MathEffect>(0.0F, 2.0F)); // the "reverb": x2
            return std::make_unique<RenderGraph>(std::move(specs), 48000.0, kFrames, std::vector<std::shared_ptr<INode>>{},
                                                 std::vector<std::shared_ptr<ChannelStrip>>{}, std::move(aux));
        };
        const std::array on{noteOn(60)};
        Output out;

        auto graph = build(0.0, true);
        graph->render(on, out.block(), 1.0F);
        QCOMPARE(out.left.front(), 1.5F); // 0.5 dry + 0.5 sent x2
        QCOMPARE(out.right.back(), 1.5F);

        graph->strip(0)->setSendDb(-96.0); // turned down: dry only
        settle(*graph, out);
        QVERIFY(std::abs(out.left.front() - 0.5F) < 1e-4F);

        graph->strip(0)->setSendDb(0.0);
        graph->strip(0)->setMute(true); // after the fader: muted sends nothing
        settle(*graph, out);
        QCOMPARE(out.left.front(), 0.0F);

        auto dry = build(0.0, false);
        dry->render(on, out.block(), 1.0F);
        QCOMPARE(out.left.front(), 0.5F);
    }

    // A channel playing a hardware synth sends its keys (split and
    // transposed) on the synth's MIDI channel. Muted, it starts no notes but
    // still ends the one held, so nothing hangs on the synth.
    void aHardwareSynthGetsTheKeysOnItsChannelAndNothingHangs()
    {
        const auto synth = std::make_shared<HardwareOut>(u"Synth"_s, 3);
        StripSpec spec = strip(nullptr, RouteSettings{.keyLow = 48, .keyHigh = 72, .transpose = 12});
        spec.hardware = synth;
        std::vector<StripSpec> specs;
        specs.push_back(std::move(spec));
        RenderGraph graph(std::move(specs), 48000.0, kFrames);
        Output out;
        const auto sent = [&synth] {
            std::vector<MidiEvent> all;
            MidiEvent e;
            while (synth->pop(e)) all.push_back(e);
            return all;
        };

        const std::array keys{noteOn(60), noteOn(30), cc(0xB0, 1, 64)}; // 30: outside its split
        graph.render(keys, out.block(), 1.0F);
        const std::vector<MidiEvent> first = sent();
        QCOMPARE(first.size(), std::size_t{2});
        QCOMPARE(int(first.front().status), 0x92); // on channel 3
        QCOMPARE(int(first.front().data1), 72);    // transposed an octave
        QCOMPARE(int(first.back().status), 0xB2);
        QVERIFY(synth->holdsNotes());

        graph.strip(0)->setMute(true);
        const std::array more{noteOn(62), MidiEvent{.status = 0x80, .data1 = 60, .data2 = 0, .sampleOffset = 0}};
        graph.render(more, out.block(), 1.0F);
        const std::vector<MidiEvent> second = sent();
        QCOMPARE(second.size(), std::size_t{1}); // the held note's end, not the new note
        QCOMPARE(int(second.front().status), 0x82);
        QCOMPARE(int(second.front().data1), 72);
        QVERIFY(!synth->holdsNotes());
    }

    // #132: a channel's MIDI FX take its keys in order, and what the last
    // sends out plays its instrument and its hardware synth; their own sound
    // is never heard. Ringing out after a patch change, its keys' ends go
    // through them too: nothing hangs.
    void aChannelsMidiFxPlayItsInstrumentInOrder()
    {
        const auto piano = std::make_shared<HeldNoteNode>(0.5F);
        piano->received.reserve(64);
        const auto synth = std::make_shared<HardwareOut>(u"Synth"_s, 2);
        StripSpec spec = strip(piano);
        spec.midiPlugins = {std::make_shared<OctaveUpMidiFx>(), std::make_shared<OctaveUpMidiFx>()};
        spec.hardware = synth;
        std::vector<StripSpec> specs;
        specs.push_back(std::move(spec));
        RenderGraph graph(std::move(specs), 48000.0, kFrames);
        Output out;

        const std::array keys{noteOn(60), cc(0xB0, 1, 64)};
        graph.render(keys, out.block(), 1.0F);
        QCOMPARE(piano->received.size(), std::size_t{2});
        QCOMPARE(int(piano->received.front().data1), 84); // two octaves up: through both
        QCOMPARE(int(piano->received.back().status), 0xB0); // the rest as it came
        MidiEvent sent;
        QVERIFY(synth->pop(sent));
        QCOMPARE(int(sent.status), 0x91);
        QCOMPARE(int(sent.data1), 84);
        QVERIFY(piano->holdsNotes());
        settle(graph, out);
        graph.render({}, out.block(), 1.0F);
        QCOMPARE(out.left.front(), 0.5F); // the piano alone: not the MIDI FX's own sound
        QCOMPARE(out.right.back(), 0.5F);

        // The next patch has no such strip: the held note rings out, and its key's end gets to it.
        RenderGraph next({}, 48000.0, kFrames, {}, graph.strips());
        const std::array letGo{MidiEvent{.status = 0x80, .data1 = 60, .data2 = 0, .sampleOffset = 0}};
        next.render(letGo, out.block(), 1.0F);
        QVERIFY(!piano->holdsNotes());
        QCOMPARE(int(piano->received.back().data1), 84);
    }

    // A MIDI FX is handed silence, never the sound of the one before it (or
    // its own from the block before): what it hears could change what it plays.
    void aMidiFxHearsNoOtherSound()
    {
        const auto first = std::make_shared<OctaveUpMidiFx>();
        const auto second = std::make_shared<OctaveUpMidiFx>();
        StripSpec spec = strip(std::make_shared<HeldNoteNode>(0.5F));
        spec.midiPlugins = {first, second};
        std::vector<StripSpec> specs;
        specs.push_back(std::move(spec));
        RenderGraph graph(std::move(specs), 48000.0, kFrames);
        Output out;
        for (int block = 0; block < 3; ++block) graph.render(std::array{noteOn(60)}, out.block(), 1.0F);
        QCOMPARE(first->processed, 3);
        QCOMPARE(first->heard, 0.0F);
        QCOMPARE(second->heard, 0.0F);
    }

    // The same MIDI FX playing the same instrument on (another strip edited,
    // the graph rebuilt): its held notes go on, as the plugin does; another
    // chain, or none, lets them go (the notes it made would never end).
    void aMidiFxPlayingOnKeepsItsInstrumentsNotes()
    {
        const auto piano = std::make_shared<HeldNoteNode>(0.5F);
        const auto arp = std::make_shared<OctaveUpMidiFx>();
        const auto specsWith = [&piano](std::vector<std::shared_ptr<INode>> plugins) {
            StripSpec spec = strip(piano);
            spec.midiPlugins = std::move(plugins);
            std::vector<StripSpec> specs;
            specs.push_back(std::move(spec));
            return specs;
        };
        const RenderGraph before(specsWith({arp}), 48000.0, kFrames);
        auto same = specsWith({arp});
        QVERIFY(!carryOver(&before, same, {}, 4).releasing.contains(piano.get()));
        auto other = specsWith({std::make_shared<OctaveUpMidiFx>()});
        QVERIFY(carryOver(&before, other, {}, 4).releasing.contains(piano.get()));
        auto none = specsWith({});
        QVERIFY(carryOver(&before, none, {}, 4).releasing.contains(piano.get()));
    }

    // The next sound plays the same MIDI FX with another instrument: the old
    // instrument rings out (its held note is still heard), and the MIDI FX
    // is played once a block, by the new strip only.
    void aMidiFxGoingOnWithAnotherInstrumentLeavesTheOldOneRinging()
    {
        const auto piano = std::make_shared<HeldNoteNode>(0.5F);
        const auto arp = std::make_shared<OctaveUpMidiFx>();
        StripSpec first = strip(piano);
        first.midiPlugins = {arp};
        std::vector<StripSpec> before;
        before.push_back(std::move(first));
        RenderGraph graph(std::move(before), 48000.0, kFrames);
        Output out;
        graph.render(std::array{noteOn(60)}, out.block(), 1.0F);
        QVERIFY(piano->holdsNotes());

        StripSpec second = strip(std::make_shared<HeldNoteNode>(0.25F));
        second.midiPlugins = {arp};
        std::vector<StripSpec> after;
        after.push_back(std::move(second));
        const CarryOver carried = carryOver(&graph, after, {}, 4);
        QVERIFY(carried.ringing.contains(piano.get()));
        RenderGraph next(std::move(after), 48000.0, kFrames, {}, carried.tails);
        const int was = arp->processed;
        next.render({}, out.block(), 1.0F);
        QCOMPARE(arp->processed, was + 1);
    }

    // A channel moved to another keyboard (#51) while a note from the first
    // is held: the new strip never hears that keyboard's note-off, so its
    // instrument lets go of its notes; the same keyboard again keeps them.
    void aChannelMovedToAnotherKeyboardLetsGoOfItsNotes()
    {
        auto piano = std::make_shared<HeldNoteNode>(0.1F);
        const auto graphOn = [&piano](uint16_t source) {
            std::vector<StripSpec> specs;
            specs.push_back(strip(piano, RouteSettings{.source = source}));
            return std::make_shared<RenderGraph>(std::move(specs), 48000.0, kFrames);
        };
        const auto onA = graphOn(keyboardSource(u"Keyboard A"_s));
        const auto specsOn = [&piano](uint16_t source) {
            std::vector<StripSpec> specs;
            specs.push_back(strip(piano, RouteSettings{.source = source}));
            return specs;
        };
        auto toB = specsOn(keyboardSource(u"Keyboard B"_s));
        QVERIFY(carryOver(onA.get(), toB, {}, 4).releasing.contains(piano.get()));
        auto stillA = specsOn(keyboardSource(u"Keyboard A"_s));
        QVERIFY(!carryOver(onA.get(), stillA, {}, 4).releasing.contains(piano.get()));
        auto toEvery = specsOn(0); // every keyboard still hears A's key-ups: its notes play on
        QVERIFY(!carryOver(onA.get(), toEvery, {}, 4).releasing.contains(piano.get()));
    }

    // The same for a channel playing a hardware synth: its held notes end.
    void aSynthChannelMovedToAnotherKeyboardLetsGoOfItsNotes()
    {
        const auto synth = std::make_shared<HardwareOut>(u"Synth"_s, 1);
        const auto specsOn = [&synth](uint16_t source) {
            std::vector<StripSpec> specs;
            StripSpec spec = strip(nullptr, RouteSettings{.source = source});
            spec.hardware = synth;
            specs.push_back(std::move(spec));
            return specs;
        };
        RenderGraph onA(specsOn(keyboardSource(u"Keyboard A"_s)), 48000.0, kFrames);
        Output out;
        MidiEvent held = noteOn(60);
        held.source = keyboardSource(u"Keyboard A"_s);
        onA.render(std::array{held}, out.block(), 1.0F);
        MidiEvent e;
        while (synth->pop(e)) {}
        QVERIFY(synth->holdsNotes());

        auto toB = specsOn(keyboardSource(u"Keyboard B"_s));
        (void)carryOver(&onA, toB, {synth.get()}, 4);
        RenderGraph onB(std::move(toB), 48000.0, kFrames);
        onB.render(std::span<const MidiEvent>{}, out.block(), 1.0F);
        QVERIFY(synth->pop(e));
        QCOMPARE(int(e.status), 0x80);
        QCOMPARE(int(e.data1), 60);
        QVERIFY(!synth->holdsNotes());
    }

    // A chord channel playing a hardware synth, rebuilt (the song's key, key
    // chords on or off): the new strip knows nothing of the chord the old one
    // sent, so the synth lets go of it.
    void aChordChannelRebuiltLetsItsSynthGo()
    {
        const auto synth = std::make_shared<HardwareOut>(u"Synth"_s, 1);
        const auto specs = [&synth] {
            std::vector<StripSpec> all;
            StripSpec spec = strip(nullptr);
            spec.hardware = synth;
            spec.midiEffects = MidiEffectSettings{.chord = static_cast<int>(core::ChordTrigger::Major)};
            all.push_back(std::move(spec));
            return all;
        };
        RenderGraph before(specs(), 48000.0, kFrames);
        Output out;
        before.render(std::array{noteOn(60)}, out.block(), 1.0F);
        MidiEvent e;
        while (synth->pop(e)) {}
        QVERIFY(synth->holdsNotes());

        auto again = specs();
        (void)carryOver(&before, again, {synth.get()}, 4);
        RenderGraph after(std::move(again), 48000.0, kFrames);
        after.render(std::span<const MidiEvent>{}, out.block(), 1.0F);
        int offs = 0;
        while (synth->pop(e)) offs += (e.status & 0xF0) == 0x80 ? 1 : 0;
        QCOMPARE(offs, 3);
        QVERIFY(!synth->holdsNotes());
    }

    // Asked to let go (the song's key changed under a key-chord channel, #50):
    // every note the synth holds ends at the next block, with no key let go.
    void aHardwareSynthLetsGoOfItsNotesWhenAsked()
    {
        const auto synth = std::make_shared<HardwareOut>(u"Synth"_s, 1);
        StripSpec spec = strip(nullptr);
        spec.hardware = synth;
        std::vector<StripSpec> specs;
        specs.push_back(std::move(spec));
        RenderGraph graph(std::move(specs), 48000.0, kFrames);
        Output out;
        graph.render(std::array{noteOn(60), noteOn(64)}, out.block(), 1.0F);
        MidiEvent e;
        while (synth->pop(e)) {}
        QVERIFY(synth->holdsNotes());

        synth->releaseHeld();
        graph.render(std::span<const MidiEvent>{}, out.block(), 1.0F);
        std::vector<int> ended;
        while (synth->pop(e)) {
            QCOMPARE(int(e.status), 0x80);
            ended.push_back(e.data1);
        }
        QCOMPARE(ended, (std::vector<int>{60, 64}));
        QVERIFY(!synth->holdsNotes());
    }

    // Two MIDI channels holding the same note both reach the synth on its one
    // channel: the note ends only when both let go, so it never hangs.
    void aHardwareSynthEndsANoteOnlyWhenEveryHolderLetsGo()
    {
        HardwareOut synth(u"Synth"_s, 1);
        const auto sent = [&synth] {
            std::vector<int> statuses;
            MidiEvent e;
            while (synth.pop(e)) statuses.push_back(e.status);
            return statuses;
        };
        synth.push(std::array{noteOn(60, 0), noteOn(60, 1)}, true);
        QCOMPARE(sent(), (std::vector<int>{0x90, 0x90}));

        synth.push(std::array{cc(0x80, 60, 0)}, true);
        QCOMPARE(sent(), std::vector<int>{}); // the second channel still holds it
        QVERIFY(synth.holdsNotes());

        synth.push(std::array{cc(0x81, 60, 0)}, true);
        QCOMPARE(sent(), (std::vector<int>{0x80}));
        QVERIFY(!synth.holdsNotes());
    }

    void splitsReceiveOnlyTheirNotes()
    {
        auto low = std::make_shared<HeldNoteNode>(0.1F);
        auto high = std::make_shared<HeldNoteNode>(0.2F);
        low->received.reserve(16);
        high->received.reserve(16);
        std::vector<StripSpec> specs;
        specs.push_back(strip(low, RouteSettings{0, 59, -12, 0}));
        specs.push_back(strip(high, RouteSettings{60, 127, 0, 0}));
        RenderGraph graph(std::move(specs), 48000.0, kFrames);
        Output out;
        const MidiEvent events[] = {noteOn(40), noteOn(72)};
        graph.render(events, out.block(), 1.0F);
        QCOMPARE(low->received.size(), std::size_t{1});
        QCOMPARE(int(low->received[0].data1), 28);
        QCOMPARE(high->received.size(), std::size_t{1});
        QCOMPARE(int(high->received[0].data1), 72);
    }

    void metersHoldPeakUntilRead()
    {
        std::vector<StripSpec> specs;
        specs.push_back(strip(std::make_shared<HeldNoteNode>(0.8F)));
        RenderGraph graph(std::move(specs), 48000.0, kFrames);
        Output out;
        const MidiEvent on[] = {noteOn(60)};
        const MidiEvent off[] = {MidiEvent{0x80, 60, 0, 0}};
        graph.render(on, out.block(), 1.0F);
        graph.render(off, out.block(), 1.0F);
        const LevelReading level = graph.strip(0)->takeLevel();
        QVERIFY(std::abs(level.peak - 0.8F) < 1e-6F); // peak survived the silent block
        QCOMPARE(graph.strip(0)->takeLevel().peak, 0.0F);
    }

    void oversizedBlockIsSilentAndCounted()
    {
        std::vector<StripSpec> specs;
        specs.push_back(strip(std::make_shared<HeldNoteNode>(0.5F)));
        RenderGraph graph(std::move(specs), 48000.0, kFrames);
        std::vector<float> left(static_cast<std::size_t>(kFrames) * 2, 1.0F);
        std::vector<float> right(static_cast<std::size_t>(kFrames) * 2, 1.0F);
        const MidiEvent events[] = {noteOn(60)};
        graph.render(events, AudioBlock{left.data(), right.data(), kFrames * 2}, 1.0F);
        QVERIFY(std::all_of(left.begin(), left.end(), [](float v) { return v == 0.0F; }));
        QCOMPARE(graph.takeOversizedBlocks(), uint64_t{1});
        QCOMPARE(graph.takeOversizedBlocks(), uint64_t{0});
    }

    void findsStripsById()
    {
        std::vector<StripSpec> specs;
        specs.push_back(strip(std::make_shared<HeldNoteNode>(0.1F)));
        const core::ChannelId id = specs[0].id;
        RenderGraph graph(std::move(specs), 48000.0, kFrames);
        QVERIFY(graph.findStrip(id) == graph.strip(0));
        QVERIFY(graph.findStrip(core::ChannelId::generate()) == nullptr);
    }

    void theTimeReachesEveryNode()
    {
        auto piano = std::make_shared<HeldNoteNode>(0.1F);
        std::vector<StripSpec> specs;
        specs.push_back(strip(piano));
        RenderGraph graph(std::move(specs), 48000.0, kFrames);
        Output out;
        const TimeInfo time{.tempo = 97.5, .sampleRate = 48000.0, .samplePosition = 4800, .ppqPosition = 3.25,
                            .barStartPpq = 0.0, .timeSigNumerator = 4, .timeSigDenominator = 4};
        graph.render({}, out.block(), 1.0F, time);
        QCOMPARE(piano->lastTime.tempo, 97.5);
        QCOMPARE(piano->lastTime.ppqPosition, 3.25);
        QCOMPARE(piano->lastTime.samplePosition, int64_t{4800});
    }

    void velocityLayersSplitByTouch()
    {
        RouteSettings soft;
        soft.velocityHigh = 63;
        RouteSettings hard;
        hard.velocityLow = 64;
        QVERIFY(routeEvent(MidiEvent{0x90, 60, 40, 0}, soft).has_value());
        QVERIFY(!routeEvent(MidiEvent{0x90, 60, 40, 0}, hard).has_value());
        QVERIFY(!routeEvent(MidiEvent{0x90, 60, 100, 0}, soft).has_value());
        QVERIFY(routeEvent(MidiEvent{0x90, 60, 100, 0}, hard).has_value());
        // Note-offs reach every layer (a key let go must never hang).
        QVERIFY(routeEvent(MidiEvent{0x80, 60, 0, 0}, soft).has_value());
        QVERIFY(routeEvent(MidiEvent{0x90, 60, 0, 0}, hard).has_value());
    }

    void aMappedKnobMovesItsParameterAndNothingElseHearsIt()
    {
        auto synth = std::make_shared<HeldNoteNode>(0.1F);
        auto effect = std::make_shared<HeldNoteNode>(0.0F);
        synth->received.reserve(16);
        StripSpec spec = strip(synth);
        spec.effects.push_back(effect);
        spec.mappings.push_back(ParameterMapping{.midiChannel = 0, .controller = 74, .target = -1, .parameter = 42,
                                                 .minimum = 0.2, .maximum = 0.6});
        spec.mappings.push_back(ParameterMapping{.midiChannel = 2, .controller = 71, .target = 0, .parameter = 7,
                                                 .minimum = 1.0, .maximum = 0.0}); // reversed
        std::vector<StripSpec> specs;
        specs.push_back(std::move(spec));
        RenderGraph graph(std::move(specs), 48000.0, kFrames);
        Output out;
        const std::array events{cc(0xB0, 74, 127), cc(0xB1, 71, 0), cc(0xB0, 71, 127), cc(0xB0, 1, 64)};
        graph.render(events, out.block(), 1.0F);
        QCOMPARE(synth->parameterCount, std::size_t{1});
        QCOMPARE(synth->parameters.at(0).first, uint32_t{42});
        QVERIFY(std::abs(synth->parameters.at(0).second - 0.6) < 1e-9);
        QCOMPARE(effect->parameterCount, std::size_t{1}); // CC 71 on channel 1 is not its knob
        QVERIFY(std::abs(effect->parameters.at(0).second - 1.0) < 1e-9);
        // Only the unmapped mod wheel reached the instrument as MIDI.
        QCOMPARE(synth->received.size(), std::size_t{2});
        QCOMPARE(int(synth->received.at(1).data1), 1);
    }

    // A strip set to one keyboard (#51): the other keyboard's knob moves
    // none of its parameters; its own keyboard's does, and so does the app's.
    void aMappedKnobOnAnotherKeyboardMovesNothing()
    {
        auto synth = std::make_shared<HeldNoteNode>(0.1F);
        StripSpec spec = strip(synth);
        const uint16_t upper = keyboardSource(u"Upper keys"_s);
        const uint16_t lower = keyboardSource(u"Lower keys"_s);
        spec.route.source = upper;
        spec.mappings.push_back(ParameterMapping{.midiChannel = 0, .controller = 74, .target = -1, .parameter = 42,
                                                 .minimum = 0.0, .maximum = 1.0, .pickup = false});
        std::vector<StripSpec> specs;
        specs.push_back(std::move(spec));
        RenderGraph graph(std::move(specs), 48000.0, kFrames);
        Output out;
        MidiEvent fromLower = cc(0xB0, 74, 127);
        fromLower.source = lower;
        graph.render(std::array{fromLower}, out.block(), 1.0F);
        QCOMPARE(synth->parameterCount, std::size_t{0});
        MidiEvent fromUpper = cc(0xB0, 74, 127);
        fromUpper.source = upper;
        graph.render(std::array{fromUpper}, out.block(), 1.0F);
        QCOMPARE(synth->parameterCount, std::size_t{1});
        graph.render(std::array{cc(0xB0, 74, 0)}, out.block(), 1.0F); // the app's own (source 0)
        QCOMPARE(synth->parameterCount, std::size_t{2});
    }

    // Pickup: a knob far from where the parameter is (0.8) moves nothing
    // until it reaches or passes it, then follows; without pickup it jumps
    // at once. A curve shapes the knob's travel (gentle start: half way is a quarter).
    void aKnobPicksItsParameterUpAndFollowsItsCurve()
    {
        auto synth = std::make_shared<HeldNoteNode>(0.1F);
        synth->shown = 0.8;
        StripSpec spec = strip(synth);
        spec.mappings.push_back(ParameterMapping{.midiChannel = 0, .controller = 74, .target = -1, .parameter = 1,
                                                 .minimum = 0.0, .maximum = 1.0, .curve = 0, .pickup = true});
        spec.mappings.push_back(ParameterMapping{.midiChannel = 0, .controller = 11, .target = -1, .parameter = 2,
                                                 .minimum = 0.0, .maximum = 1.0, .curve = 1, .pickup = false});
        std::vector<StripSpec> specs;
        specs.push_back(std::move(spec));
        RenderGraph graph(std::move(specs), 48000.0, kFrames);
        Output out;

        const std::array below{cc(0xB0, 74, 10), cc(0xB0, 74, 60)}; // turned up, still below 0.8
        graph.render(below, out.block(), 1.0F);
        QCOMPARE(synth->parameterCount, std::size_t{0}); // nothing jumped
        const std::array past{cc(0xB0, 74, 115), cc(0xB0, 74, 127)}; // past 0.8: taken over, then follows
        graph.render(past, out.block(), 1.0F);
        QCOMPARE(synth->parameterCount, std::size_t{2});
        QVERIFY(std::abs(synth->parameters.at(0).second - (115 / 127.0)) < 1e-9);
        QVERIFY(std::abs(synth->parameters.at(1).second - 1.0) < 1e-9);

        // No pickup, a gentle start: the pedal half way down moves it at once, to a quarter.
        const std::array pedal{cc(0xB0, 11, 64)};
        graph.render(pedal, out.block(), 1.0F);
        QCOMPARE(synth->parameterCount, std::size_t{3});
        QCOMPARE(synth->parameters.at(2).first, uint32_t{2});
        QVERIFY(std::abs(synth->parameters.at(2).second - ((64 / 127.0) * (64 / 127.0))) < 1e-9);

        // A new sound (a new graph) picks up again from where the parameter is.
        synth->shown = 0.2;
        std::vector<StripSpec> again;
        StripSpec next = strip(synth);
        next.mappings.push_back(ParameterMapping{.midiChannel = 0, .controller = 74, .target = -1, .parameter = 1,
                                                 .minimum = 0.0, .maximum = 1.0, .curve = 0, .pickup = true});
        again.push_back(std::move(next));
        RenderGraph second(std::move(again), 48000.0, kFrames);
        const std::array high{cc(0xB0, 74, 127)};
        second.render(high, out.block(), 1.0F);
        QCOMPARE(synth->parameterCount, std::size_t{3}); // far above 0.2: not yet
        const std::array near{cc(0xB0, 74, 26)}; // 0.205: there
        second.render(near, out.block(), 1.0F);
        QCOMPARE(synth->parameterCount, std::size_t{4});
    }

    // A channel sent to outputs 3-4 plays there (not in the mix the audience
    // hears) while the others play in the mix; sent to a pair the interface
    // does not have, it plays in the mix rather than nowhere.
    void aChannelSentToItsOwnOutputsPlaysThereNotInTheMix()
    {
        auto piano = std::make_shared<HeldNoteNode>(0.25F);
        auto guide = std::make_shared<HeldNoteNode>(0.5F);
        std::vector<StripSpec> specs;
        specs.push_back(strip(piano));
        StripSpec sent = strip(guide);
        sent.outputPair = 1;
        specs.push_back(std::move(sent));
        RenderGraph graph(std::move(specs), 48000.0, kFrames);

        std::vector<float> out3(kFrames, 0.0F);
        std::vector<float> out4(kFrames, 0.0F);
        const std::array<float*, 2> sends{out3.data(), out4.data()};
        Output mix;
        const std::array notes{noteOn(60)};
        graph.render(notes, mix.block(), 1.0F, {}, {}, {}, nullptr, sends);
        // The piano alone, as a strip plays it (fader and pan as set): the level to compare with.
        const float one = mix.left.at(10);
        QVERIFY(one > 0.0F);
        QVERIFY(std::abs(out3.at(10) - (2.0F * one)) < 1e-5F); // the guide (twice as loud) on 3-4 only
        QVERIFY(std::abs(out4.at(10) - (2.0F * one)) < 1e-5F);

        // An interface with only 1-2: everything in the mix.
        Output only;
        graph.render(notes, only.block(), 1.0F);
        QVERIFY(std::abs(only.left.at(10) - (3.0F * one)) < 1e-5F);
    }

    void anInputChannelPlaysTheAudioInput()
    {
        StripSpec spec;
        spec.id = core::ChannelId::generate();
        spec.inputLeft = 1; // the second input, mono
        std::vector<StripSpec> specs;
        specs.push_back(std::move(spec));
        RenderGraph graph(std::move(specs), 48000.0, kFrames);
        std::vector<float> in1(kFrames, 0.1F);
        std::vector<float> in2(kFrames, 0.3F);
        const std::array<const float*, 2> channels{in1.data(), in2.data()};
        Output out;
        graph.render({}, out.block(), 1.0F, {}, AudioInputs{.channels = channels, .frames = kFrames});
        QVERIFY(std::abs(out.left.front() - 0.3F) < 1e-6F && std::abs(out.right.back() - 0.3F) < 1e-6F);
        // No inputs open (none chosen, or unplugged): silence, not garbage.
        graph.render({}, out.block(), 1.0F);
        QCOMPARE(out.left.front(), 0.0F);
    }

    void aHeldNoteRingsOnAfterAPatchChange()
    {
        auto pad = std::make_shared<HeldNoteNode>(0.4F);
        auto piano = std::make_shared<HeldNoteNode>(0.1F);
        pad->received.reserve(16);
        piano->received.reserve(16);
        std::vector<StripSpec> first;
        first.push_back(strip(pad));
        RenderGraph before(std::move(first), 48000.0, kFrames);
        Output out;
        const std::array hold{noteOn(60)};
        before.render(hold, out.block(), 1.0F);

        // The next patch plays the piano; the pad carries on as a tail.
        std::vector<StripSpec> second;
        second.push_back(strip(piano));
        RenderGraph after(std::move(second), 48000.0, kFrames, {}, before.strips());
        const std::array newNote{noteOn(64)};
        after.render(newNote, out.block(), 1.0F);
        QVERIFY2(std::abs(out.left.front() - 0.5F) < 1e-6F, "the held pad and the new piano note sound together");
        QCOMPARE(pad->received.size(), std::size_t{1}); // the new note went to the piano only

        // Letting the key go ends the pad; after a quiet second the tail is done.
        const std::array release{cc(0x80, 60, 0)};
        after.render(release, out.block(), 1.0F);
        QVERIFY(std::abs(out.left.front() - 0.1F) < 1e-6F);
        QVERIFY(!after.tails().front()->tailDone());
        for (int i = 0; i < 48000 / kFrames + 1; ++i) after.render({}, out.block(), 1.0F);
        QVERIFY(after.tails().front()->tailDone());
    }

    // Sections: a strip takes new notes only in its sections, exactly from
    // the switch point; everything else still reaches it.
    void aSectionGateSendsNewNotesToItsStrips()
    {
        auto verse = std::make_shared<HeldNoteNode>(0.25F);
        auto chorus = std::make_shared<HeldNoteNode>(0.5F);
        verse->received.reserve(16);
        chorus->received.reserve(16);
        std::vector<StripSpec> specs;
        specs.push_back(strip(verse));
        specs.push_back(strip(chorus));
        RenderGraph graph(std::move(specs), 48000.0, kFrames);
        graph.strip(0)->setSections(0b01); // section 0
        graph.strip(1)->setSections(0b10); // section 1
        QCOMPARE(graph.strip(0)->sections(), uint64_t{0b01});

        MidiEvent before = noteOn(60);
        before.sampleOffset = 31;
        MidiEvent after = noteOn(64);
        after.sampleOffset = 32;
        MidiEvent release = cc(0x80, 60, 0); // the verse's key let go after the switch
        release.sampleOffset = 40;
        const std::array events{before, after, release};
        Output out;
        graph.render(events, out.block(), 1.0F, {}, {}, SectionGate{.before = 0, .after = 1, .switchAt = 32});

        QCOMPARE(verse->received.size(), std::size_t{2}); // its note, and its note-off
        QCOMPARE(verse->received.at(0).data1, uint8_t{60});
        QCOMPARE(verse->received.at(1).status, uint8_t{0x80});
        QCOMPARE(chorus->received.size(), std::size_t{2}); // its note (note-offs reach every strip: harmless)
        QCOMPARE(chorus->received.at(0).data1, uint8_t{64});
        QCOMPARE(chorus->received.at(1).status, uint8_t{0x80});
        QCOMPARE(out.left.at(kFrames - 1), 0.5F); // the verse's key was let go; the chorus sounds
    }

    // Outside any section (a song without sections), a strip held back takes
    // no new notes (a sound playing one channel at a time); its note-offs
    // still arrive, so a note held from before ends.
    void aStripHeldBackOutsideSectionsTakesNoNewNotes()
    {
        auto picked = std::make_shared<HeldNoteNode>(0.25F);
        auto other = std::make_shared<HeldNoteNode>(0.5F);
        picked->received.reserve(16);
        other->received.reserve(16);
        std::vector<StripSpec> specs;
        specs.push_back(strip(picked));
        specs.push_back(strip(other));
        RenderGraph graph(std::move(specs), 48000.0, kFrames);
        QVERIFY(graph.strip(1)->unsectioned());
        graph.strip(1)->setUnsectioned(false);
        const std::array events{noteOn(60), cc(0x80, 62, 0)};
        Output out;
        graph.render(events, out.block(), 1.0F, {}, {}, SectionGate{});
        QCOMPARE(picked->received.size(), std::size_t{2});
        QCOMPARE(other->received.size(), std::size_t{1}); // the note-off only
        QCOMPARE(other->received.at(0).status, uint8_t{0x80});
    }

    // A full block (a mod wheel swept) all arrives. Past what a strip holds,
    // the events left out are counted, never lost unseen.
    void aFullBlockCountsWhatItLeavesOut()
    {
        auto verse = std::make_shared<HeldNoteNode>(0.25F);
        verse->received.reserve(1024);
        std::vector<StripSpec> specs;
        specs.push_back(strip(verse));
        RenderGraph graph(std::move(specs), 48000.0, kFrames);
        std::vector<MidiEvent> full(static_cast<std::size_t>(kMaxEventsPerBlock));
        for (std::size_t i = 0; i < full.size(); ++i) full.at(i) = cc(0xB0, 1, static_cast<uint8_t>(i % 128));
        Output out;
        graph.render(full, out.block(), 1.0F);
        QCOMPARE(verse->received.size(), full.size());
        QCOMPARE(graph.takeDroppedEvents(), uint64_t{0});

        // More than a strip ever takes in one block: counted.
        full.resize(static_cast<std::size_t>(kMaxStripEventsPerBlock) + 3, cc(0xB0, 1, 0));
        graph.render(full, out.block(), 1.0F);
        QCOMPARE(graph.takeDroppedEvents(), uint64_t{3});
        QCOMPARE(graph.takeDroppedEvents(), uint64_t{0}); // taken
    }

    void withoutSectionsEveryStripPlays()
    {
        auto a = std::make_shared<HeldNoteNode>(0.25F);
        auto b = std::make_shared<HeldNoteNode>(0.5F);
        std::vector<StripSpec> specs;
        specs.push_back(strip(a));
        specs.push_back(strip(b));
        RenderGraph graph(std::move(specs), 48000.0, kFrames);
        graph.strip(0)->setSections(0);
        graph.strip(1)->setSections(0);
        const std::array events{noteOn(60)};
        Output out;
        graph.render(events, out.block(), 1.0F); // no gate: no sections
        QCOMPARE(a->received.size(), std::size_t{1});
        QCOMPARE(b->received.size(), std::size_t{1});
        QCOMPARE(out.left.at(0), 0.75F);
    }

    void aGatedStripStillHearsPedalsAndKnobs()
    {
        auto node = std::make_shared<HeldNoteNode>(0.25F);
        std::vector<StripSpec> specs;
        specs.push_back(strip(node));
        RenderGraph graph(std::move(specs), 48000.0, kFrames);
        graph.strip(0)->setSections(0b10); // not in section 0
        const std::array events{noteOn(60), cc(0xB0, 64, 127), cc(0xE0, 0, 80), cc(0x90, 60, 0)};
        Output out;
        graph.render(events, out.block(), 1.0F, {}, {}, SectionGate{.before = 0, .after = 0, .switchAt = 0});
        QCOMPARE(node->received.size(), std::size_t{3}); // sustain, bend, the note-on with velocity 0 (a note-off)
        QCOMPARE(node->received.at(0).status, uint8_t{0xB0});
        QCOMPARE(out.left.at(0), 0.0F); // no note sounded
    }

    // #133: outside its sections a strip's plugins hear the song stopped, so
    // a sequencer that follows the clock (a guitar riff) stops with its
    // section; in them, playing. The tempo and position still reach them.
    void aStripOutsideItsSectionHearsTheSongStopped()
    {
        auto verse = std::make_shared<HeldNoteNode>(0.25F);
        auto chorus = std::make_shared<HeldNoteNode>(0.5F);
        auto verseEffect = std::make_shared<ClockEffect>();
        std::vector<StripSpec> specs;
        specs.push_back(strip(verse));
        specs.back().effects.push_back(verseEffect);
        specs.push_back(strip(chorus));
        RenderGraph graph(std::move(specs), 48000.0, kFrames);
        graph.strip(0)->setSections(0b01); // section 0
        graph.strip(1)->setSections(0b10); // section 1
        const TimeInfo time{.tempo = 96.0, .sampleRate = 48000.0, .samplePosition = 4800, .ppqPosition = 0.4,
                            .barStartPpq = 0.0, .timeSigNumerator = 4, .timeSigDenominator = 4};
        Output out;
        graph.render({}, out.block(), 1.0F, time, {}, SectionGate{.before = 0, .after = 0, .switchAt = 0});
        QVERIFY(verse->lastTime.playing);
        QVERIFY(verseEffect->lastTime.playing);
        QVERIFY(!chorus->lastTime.playing);
        QCOMPARE(chorus->lastTime.tempo, 96.0);
        QCOMPARE(chorus->lastTime.ppqPosition, 0.4);

        // The chorus comes in during this block: from it on, the verse is out.
        graph.render({}, out.block(), 1.0F, time, {}, SectionGate{.before = 0, .after = 1, .switchAt = 32});
        QVERIFY(!verse->lastTime.playing);
        QVERIFY(!verseEffect->lastTime.playing);
        QVERIFY(chorus->lastTime.playing);

        // A song without sections: every strip plays, but one held back (a
        // sound playing one of its channels at a time) hears it stopped.
        graph.render({}, out.block(), 1.0F, time);
        QVERIFY(verse->lastTime.playing);
        QVERIFY(chorus->lastTime.playing);
        graph.strip(1)->setUnsectioned(false);
        graph.render({}, out.block(), 1.0F, time);
        QVERIFY(verse->lastTime.playing);
        QVERIFY(!chorus->lastTime.playing);
    }

    // A strip the new sound does not have rings out as a tail, and hears the
    // song stopped: its sequencer does not play on into the next sound.
    void aTailHearsTheSongStopped()
    {
        auto riff = std::make_shared<HeldNoteNode>(0.4F);
        auto piano = std::make_shared<HeldNoteNode>(0.1F);
        std::vector<StripSpec> first;
        first.push_back(strip(riff));
        RenderGraph before(std::move(first), 48000.0, kFrames);
        Output out;
        const std::array hold{noteOn(60)};
        before.render(hold, out.block(), 1.0F);
        QVERIFY(riff->lastTime.playing);

        std::vector<StripSpec> second;
        second.push_back(strip(piano));
        RenderGraph after(std::move(second), 48000.0, kFrames, {}, before.strips());
        QCOMPARE(after.tails().size(), std::size_t{1});
        after.render({}, out.block(), 1.0F);
        QVERIFY(!riff->lastTime.playing);
        QVERIFY(piano->lastTime.playing);
    }

    // #108: a keyboard knob the app has not learned reaches only the selected
    // channel (the instrument being played or set up): each plugin maps a
    // knob to something of its own, so on every channel it moved what the
    // player never touched (a piano's reverb to full). What is played on every
    // layer still reaches every channel: keys, pedals, the wheels, bend,
    // pressure, volume and the channel messages; and a knob learned in the app
    // moves its parameter whichever channel is selected.
    void anUnlearnedKnobReachesOnlyTheSelectedChannel()
    {
        auto piano = std::make_shared<HeldNoteNode>(0.1F);
        auto pad = std::make_shared<HeldNoteNode>(0.2F);
        piano->received.reserve(16);
        pad->received.reserve(16);
        StripSpec padSpec = strip(pad);
        padSpec.mappings.push_back(ParameterMapping{.controller = 20, .parameter = 5, .pickup = false});
        std::vector<StripSpec> specs;
        specs.push_back(strip(piano));
        specs.push_back(std::move(padSpec));
        RenderGraph graph(std::move(specs), 48000.0, kFrames);
        QVERIFY(graph.strip(1)->takesKnobs()); // (every channel, until one is selected)
        graph.strip(1)->setTakesKnobs(false);  // the piano is selected
        const std::array events{cc(0xB0, 74, 127), cc(0xB0, 91, 127), cc(0xB0, 64, 127), cc(0xB0, 1, 64), cc(0xB0, 11, 90),
                                cc(0xB0, 7, 100),  cc(0xE0, 0, 80),   cc(0xD0, 60, 0),   cc(0xB0, 123, 0), cc(0xB0, 20, 127),
                                noteOn(60)};
        Output out;
        graph.render(events, out.block(), 1.0F);
        QCOMPARE(piano->received.size(), events.size()); // the selected one: everything (CC 20 is not its knob)
        const auto knob = [](const MidiEvent& e, int number) { return (e.status & 0xF0) == 0xB0 && std::cmp_equal(e.data1, number); };
        QVERIFY(std::ranges::none_of(pad->received, [&](const MidiEvent& e) { return knob(e, 74) || knob(e, 91) || knob(e, 20); }));
        QCOMPARE(pad->received.size(), std::size_t{8}); // sustain, mod, expression, volume, bend, pressure, all notes off, the note
        QCOMPARE(pad->parameterCount, std::size_t{1});  // its learned knob, though not selected
        QCOMPARE(pad->parameters.at(0).first, uint32_t{5});
    }

    void renderDoesNotAllocate()
    {
        auto first = std::make_shared<HeldNoteNode>(0.3F);
        auto second = std::make_shared<HeldNoteNode>(0.2F);
        first->received.reserve(1024); // the test node's own bookkeeping must not count
        second->received.reserve(1024);
        // A tail from an earlier patch rings while the new graph plays.
        auto tailNode = std::make_shared<HeldNoteNode>(0.2F);
        tailNode->received.reserve(1024);
        std::vector<StripSpec> tailSpecs;
        tailSpecs.push_back(strip(tailNode));
        RenderGraph old(std::move(tailSpecs), 48000.0, kFrames);
        StripSpec spec = strip(first, RouteSettings{0, 127, 5, 0});
        spec.effects.push_back(std::make_shared<MathEffect>(0.0F, 0.5F));
        spec.midiPlugins.push_back(std::make_shared<OctaveUpMidiFx>()); // #132
        spec.mappings.push_back(ParameterMapping{.midiChannel = 0, .controller = 74, .target = -1, .parameter = 3,
                                                 .minimum = 0.0, .maximum = 1.0});
        std::vector<StripSpec> specs;
        specs.push_back(std::move(spec));
        specs.push_back(strip(second));
        RenderGraph graph(std::move(specs), 48000.0, kFrames, {}, old.strips());
        Output out;
        const std::array events{noteOn(60), noteOn(61), cc(0xB0, 64, 127), cc(0xB0, 74, 90)};
        const TimeInfo time{.tempo = 128.0, .sampleRate = 48000.0, .samplePosition = 0, .ppqPosition = 0.0,
                            .barStartPpq = 0.0, .timeSigNumerator = 4, .timeSigDenominator = 4};

        g_allocations = 0;
        t_countAllocations = true;
        for (int i = 0; i < 100; ++i) {
            graph.render(events, out.block(), 1.0F, time);
            (void)graph.strip(0)->takeLevel();
        }
        t_countAllocations = false;
        QCOMPARE(g_allocations.load(), 0);
    }
};

QTEST_GUILESS_MAIN(TestRenderGraph)
#include "tst_render_graph.moc"
