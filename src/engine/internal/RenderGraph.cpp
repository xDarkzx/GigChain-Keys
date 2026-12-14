#include "RenderGraph.h"

#include "GlidingGain.h"
#include "LoopStation.h"

#include "gigchain/core/Limits.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <numbers>
#include <numeric>
#include <span>

namespace gigchain::engine {
namespace {

void atomicMax(std::atomic<float>& target, float value) noexcept
{
    float current = target.load(std::memory_order_relaxed);
    while (value > current && !target.compare_exchange_weak(current, value, std::memory_order_relaxed)) {
    }
}

// Below this a tail counts as silent (-80 dB).
constexpr float kQuietLevel = 1.0e-4F;
// A tail stops after this long quiet with nothing held...
constexpr double kQuietSeconds = 1.0;
// ... or this long with nothing held at all (a drone that never fades).
constexpr double kLongestTailSeconds = 30.0;

bool isNoteOff(const MidiEvent& e)
{
    const int type = e.status & 0xF0;
    return type == 0x80 || (type == 0x90 && e.data2 == 0);
}

bool isSustain(const MidiEvent& e)
{
    return (e.status & 0xF0) == 0xB0 && e.data1 == 64;
}

} // namespace

float dbToGain(double volumeDb)
{
    if (!std::isfinite(volumeDb) || volumeDb <= core::limits::kMinVolumeDb) return 0.0F;
    return static_cast<float>(std::pow(10.0, std::min(volumeDb, core::limits::kMaxVolumeDb) / 20.0));
}

ChannelStrip::ChannelStrip(StripSpec spec, int maxBlock)
    : m_id(std::move(spec.id)),
      m_route(spec.route),
      m_instrument(std::move(spec.instrument)),
      m_effects(std::move(spec.effects)),
      m_mappings(std::move(spec.mappings)),
      m_mappedNow(m_mappings.size()),
      m_pickups(m_mappings.size()),
      m_inputLeft(spec.inputLeft),
      m_inputRight(spec.inputRight),
      m_left(static_cast<std::size_t>(maxBlock), 0.0F),
      m_right(static_cast<std::size_t>(maxBlock), 0.0F),
      m_routed(static_cast<std::size_t>(kMaxStripEventsPerBlock)),
      m_midiEffects(spec.midiEffects),
      m_effected(spec.midiEffects.any() ? static_cast<std::size_t>(kMaxStripEventsPerBlock) : 0),
      m_midiPlugins(std::move(spec.midiPlugins)),
      m_hardware(std::move(spec.hardware)),
      m_levels(spec.levels ? std::move(spec.levels) : std::make_shared<StripLevels>())
{
    m_outputPair = std::max(spec.outputPair, 0);
    if (!m_midiPlugins.empty()) { // (made here, never on the audio thread)
        for (auto& out : m_midiPluginOut) out.resize(static_cast<std::size_t>(kMaxStripEventsPerBlock));
        m_midiPluginLeft.resize(static_cast<std::size_t>(maxBlock));
        m_midiPluginRight.resize(static_cast<std::size_t>(maxBlock));
    }
    for (auto& now : m_mappedNow) now.store(-1.0F, std::memory_order_relaxed); // not known until refreshed
    refreshMappedValues();
    setVolumeDb(spec.volumeDb);
    setSendDb(spec.sendDb);
    setPan(spec.pan);
    m_mute.store(spec.mute, std::memory_order_relaxed);
    m_solo.store(spec.solo, std::memory_order_relaxed);
}

void ChannelStrip::setVolumeDb(double volumeDb)
{
    if (!std::isfinite(volumeDb)) return;
    m_gain.store(dbToGain(volumeDb), std::memory_order_relaxed);
}

void ChannelStrip::setSendDb(double sendDb)
{
    if (!std::isfinite(sendDb)) return;
    m_send.store(dbToGain(sendDb), std::memory_order_relaxed);
}

void ChannelStrip::addSend(const AudioBlock& aux) noexcept
{
    const float target = m_send.load(std::memory_order_relaxed);
    float send = m_levels->send.load(std::memory_order_relaxed);
    if (send < 0.0F) send = target; // its first block: where the knob is
    if (m_sentFrames <= 0 || aux.frames < m_sentFrames) return;
    if (send <= 0.0F && target <= 0.0F) return; // nothing sent, nothing gliding
    // Its sound after its fader and pan (what mixInto left in its buffers),
    // at the send gliding to the knob's level.
    const auto frames = static_cast<std::size_t>(m_sentFrames);
    const std::span<float> left(aux.left, frames);
    const std::span<float> right(aux.right, frames);
    auto fromRight = m_right.begin();
    auto toRight = right.begin();
    auto fromLeft = m_left.begin();
    for (float& bus : left) {
        send = glideTo(send, target, m_glide);
        bus += *fromLeft++ * send;
        *toRight++ += *fromRight++ * send;
    }
    m_levels->send.store(send, std::memory_order_relaxed);
}

void ChannelStrip::setPan(double pan)
{
    if (!std::isfinite(pan)) return;
    m_pan.store(static_cast<float>(std::clamp(pan, -1.0, 1.0)), std::memory_order_relaxed);
}

LevelReading ChannelStrip::takeLevel()
{
    return LevelReading{.peak = m_peak.exchange(0.0F, std::memory_order_relaxed), .rms = m_rms.load(std::memory_order_relaxed)};
}

std::vector<const INode*> ChannelStrip::nodes() const
{
    std::vector<const INode*> all;
    if (m_instrument) all.push_back(m_instrument.get());
    std::ranges::transform(m_effects, std::back_inserter(all), [](const auto& effect) { return effect.get(); });
    std::ranges::transform(m_midiPlugins, std::back_inserter(all), [](const auto& midi) { return midi.get(); });
    return all;
}

std::shared_ptr<ChannelStrip> ChannelStrip::effectsTail(std::vector<std::shared_ptr<INode>> dropped) const
{
    const auto toDb = [](float gain) {
        return gain > 0.0F ? 20.0 * std::log10(static_cast<double>(gain)) : core::limits::kMinVolumeDb;
    };
    StripSpec spec;
    spec.id = m_id;
    spec.route = m_route;
    spec.effects = std::move(dropped);
    spec.volumeDb = toDb(m_gain.load(std::memory_order_relaxed));
    spec.pan = m_pan.load(std::memory_order_relaxed);
    spec.mute = m_mute.load(std::memory_order_relaxed);
    spec.outputPair = m_outputPair;
    spec.sendDb = toDb(m_send.load(std::memory_order_relaxed));
    // Its own levels, from this strip's now (this strip plays on in the new patch).
    spec.levels = std::make_shared<StripLevels>();
    spec.levels->left.store(m_levels->left.load(std::memory_order_relaxed), std::memory_order_relaxed);
    spec.levels->right.store(m_levels->right.load(std::memory_order_relaxed), std::memory_order_relaxed);
    spec.levels->send.store(m_levels->send.load(std::memory_order_relaxed), std::memory_order_relaxed);
    return std::make_shared<ChannelStrip>(std::move(spec), maxBlock());
}

CarryOver carryOver(const RenderGraph* previous, std::vector<StripSpec>& specs, const std::set<const HardwareOut*>& hardwareUsed,
                    std::size_t maxTails)
{
    CarryOver carried;
    std::set<const INode*> playing;
    for (const StripSpec& spec : specs) {
        if (spec.instrument) playing.insert(spec.instrument.get());
        std::ranges::transform(spec.effects, std::inserter(playing, playing.end()), [](const auto& e) { return e.get(); });
        std::ranges::transform(spec.midiPlugins, std::inserter(playing, playing.end()), [](const auto& m) { return m.get(); });
    }
    if (previous == nullptr) return carried;

    // A new strip playing on an old strip's instrument (or audio input) starts
    // at its levels: a playing strip's, else a tail's (the sound coming back).
    for (StripSpec& spec : specs) {
        const auto plays = [&spec](const auto& old) {
            if (spec.instrument) return old->instrument() == spec.instrument.get();
            return spec.inputLeft >= 0 && old->inputLeft() == spec.inputLeft;
        };
        for (const auto* strips : {&previous->strips(), &previous->tails()}) {
            const auto same = std::ranges::find_if(*strips, plays);
            if (same == strips->end() || spec.levels) continue;
            spec.levels = (*same)->levels();
        }
    }

    for (const auto* strips : {&previous->strips(), &previous->tails()}) {
        for (const auto& strip : *strips) {
            const std::vector<const INode*> nodes = strip->nodes();
            const auto playsOn = [&playing](const INode* n) { return playing.contains(n); };
            // Its sound (its instrument or an effect) plays on in the new patch.
            // (Its MIDI FX playing on make no sound of their own: its sound still rings out.)
            const bool shared = (strip->instrument() != nullptr && playsOn(strip->instrument()))
                                || std::ranges::any_of(strip->effects(), [&playsOn](const auto& e) { return playsOn(e.get()); });
            // A strip whose MIDI effects made notes (a chord's, an arpeggio's), going
            // while its instrument plays on: its notes go too, as nothing else would
            // end them: the chord trigger's and arpeggiator's state does not carry
            // over. A MIDI FX plugin's does (it is the plugin): the same ones
            // playing the same instrument on keep its notes.
            const bool sameMidiFx = std::ranges::any_of(specs, [&strip](const StripSpec& s) {
                return s.instrument != nullptr && s.instrument.get() == strip->instrument() && s.midiPlugins == strip->midiPlugins();
            });
            const bool notesWouldHang = strip->hasBuiltInMidiEffects() || (!strip->midiPlugins().empty() && !sameMidiFx);
            if (shared && notesWouldHang && !nodes.empty()) carried.releasing.insert(nodes.front());
            // The same for its hardware synth, when the new patch plays it (the new strip would never
            // end the chord this one sent; otherwise this one rings on as a tail and ends it itself).
            if (strip->hasMidiEffects() && strip->hardware() && hardwareUsed.contains(strip->hardware().get())) {
                strip->hardware()->releaseHeld();
            }
            // A strip moved to another keyboard (#51): it hears only the new one, so the
            // notes held from the old one would never get their note-off; they go too, its
            // instrument's and its hardware synth's. (Moved to every keyboard: it still hears them.)
            const uint16_t was = strip->route().source;
            const bool otherKeyboard = std::ranges::any_of(specs, [&](const StripSpec& s) {
                const bool same = (!nodes.empty() && s.instrument.get() == nodes.front()) ||
                                  (s.hardware != nullptr && s.hardware == strip->hardware());
                return same && s.route.source != 0 && s.route.source != was;
            });
            if (otherKeyboard) {
                if (shared && !nodes.empty()) carried.releasing.insert(nodes.front());
                if (strip->hardware()) strip->hardware()->releaseHeld();
            }
            if (strip->tailDone() || carried.tails.size() >= maxTails) continue;
            if (shared) {
                // Its sound plays on in the new patch; the effects it plays on without ring out.
                std::vector<std::shared_ptr<INode>> dropped;
                std::ranges::copy_if(strip->effects(), std::back_inserter(dropped),
                                     [&playing](const auto& effect) { return !playing.contains(effect.get()); });
                if (dropped.empty()) continue;
                for (const auto& effect : dropped) carried.ringing.insert(effect.get());
                carried.tails.push_back(strip->effectsTail(std::move(dropped)));
                continue;
            }
            // A hardware synth's notes held when the patch changes end with their keys
            // (unless the new patch plays that synth from the same channel: it ends them).
            const bool synthHeld = strip->holdsHardwareNotes() && !hardwareUsed.contains(strip->hardware().get());
            if (nodes.empty() && !synthHeld) continue;
            // Its MIDI FX playing on in the new patch are the new strip's to play.
            const bool midiFxGoOn = std::ranges::any_of(strip->midiPlugins(), [&playsOn](const auto& m) { return playsOn(m.get()); });
            if (midiFxGoOn) strip->leaveMidiPlugins();
            carried.tails.push_back(strip);
            std::ranges::copy_if(nodes, std::inserter(carried.ringing, carried.ringing.end()),
                                 [&](const INode* n) { return !midiFxGoOn || !std::ranges::any_of(strip->midiPlugins(), [n](const auto& m) { return m.get() == n; }); });
        }
    }
    return carried;
}

std::span<const MidiEvent> ChannelStrip::effected(std::size_t count, int frames, const TimeInfo& time) noexcept
{
    std::span<const MidiEvent> heard(m_routed.data(), count);
    if (!m_effected.empty()) heard = {m_effected.data(), m_midiEffects.process(heard, m_effected, frames, time)};
    // Its MIDI FX plugins (#132), in order: each plays what the one before sent
    // out (into the other buffer); their own sound is dropped.
    std::size_t into = 0;
    if (m_midiPluginsLeft.load(std::memory_order_relaxed)) return heard; // (they play in the new patch's strip)
    for (const auto& plugin : m_midiPlugins) {
        // Silence each time: never the one before's sound, nor its own from the
        // last block (a plugin reading its input could play differently).
        std::fill_n(m_midiPluginLeft.begin(), frames, 0.0F);
        std::fill_n(m_midiPluginRight.begin(), frames, 0.0F);
        plugin->process(heard, AudioBlock{.left = m_midiPluginLeft.data(), .right = m_midiPluginRight.data(), .frames = frames},
                        time);
        std::vector<MidiEvent>& out = m_midiPluginOut.at(into);
        const MidiOutTaken taken = plugin->takeMidiOut(out);
        if (taken.dropped > 0) m_droppedEvents.fetch_add(taken.dropped, std::memory_order_relaxed);
        heard = {out.data(), std::min(taken.count, out.size())};
        into = 1 - into;
    }
    return heard;
}

INode* ChannelStrip::mappingTarget(const ParameterMapping& m) const noexcept
{
    if (m.target < 0) return m_instrument.get();
    return std::cmp_less(m.target, m_effects.size()) ? m_effects.at(static_cast<std::size_t>(m.target)).get() : nullptr;
}

void ChannelStrip::refreshMappedValues()
{
    for (std::size_t i = 0; i < m_mappings.size(); ++i) {
        const ParameterMapping& m = m_mappings.at(i);
        const INode* target = mappingTarget(m);
        const double now = target != nullptr ? target->parameterValue(m.parameter) : -1.0;
        m_mappedNow.at(i).store(static_cast<float>(now), std::memory_order_relaxed);
    }
}

void ChannelStrip::produce(std::span<const MidiEvent> routed, int frames, const TimeInfo& time,
                           const AudioInputs& inputs) noexcept
{
    AudioBlock block{.left = m_left.data(), .right = m_right.data(), .frames = frames};
    const auto count = static_cast<std::size_t>(frames);
    // An input channel's samples for this block, or nullptr when there is
    // no such input (unplugged, or the device has fewer inputs).
    const auto input = [&inputs, frames](int channel) -> const float* {
        return channel >= 0 && std::cmp_less(channel, inputs.channels.size()) && inputs.frames >= frames
                   ? inputs.channels.subspan(static_cast<std::size_t>(channel)).front()
                   : nullptr;
    };
    if (const float* left = input(m_inputLeft); left != nullptr) {
        const float* right = input(m_inputRight);
        std::copy_n(left, count, block.left);
        std::copy_n(right != nullptr ? right : left, count, block.right); // mono: on both sides
    } else if (m_instrument) {
        m_instrument->process(routed, block, time);
    } else {
        std::fill_n(block.left, count, 0.0F);
        std::fill_n(block.right, count, 0.0F);
    }
    for (const auto& effect : m_effects) {
        effect->process(effect->wantsNotes() ? routed : std::span<const MidiEvent>{}, block, time);
    }
}

float ChannelStrip::mixInto(const AudioBlock& mix, float gain, double sampleRate, LoopStation* loops) noexcept
{
    const auto frames = static_cast<std::size_t>(mix.frames);
    // Constant-power pan, normalised so the centre is unity on both sides.
    const double angle = (static_cast<double>(m_pan.load(std::memory_order_relaxed)) + 1.0) * std::numbers::pi / 4.0;
    const float leftTarget = gain * static_cast<float>(std::cos(angle) * std::numbers::sqrt2);
    const float rightTarget = gain * static_cast<float>(std::sin(angle) * std::numbers::sqrt2);
    // Where the gains are now (its first block: where its controls say), gliding to those.
    m_glide = glideStep(sampleRate);
    float leftGain = m_levels->left.load(std::memory_order_relaxed);
    float rightGain = m_levels->right.load(std::memory_order_relaxed);
    if (leftGain < 0.0F || rightGain < 0.0F) {
        leftGain = leftTarget;
        rightGain = rightTarget;
    }

    m_sentFrames = mix.frames; // its buffers hold this block, faded: its send
    float peak = 0.0F;
    double sumSquares = 0.0;
    // The strip's own buffers (the fader and pan go on them: what is heard
    // of the strip, for its loop too) and the mix, each `frames` long
    // (checked by the graph).
    const std::span<float> fromLeft(m_left.data(), frames);
    const std::span<float> fromRight(m_right.data(), frames);
    const std::span<float> toLeft(mix.left, frames);
    const std::span<float> toRight(mix.right, frames);
    auto inRight = fromRight.begin();
    auto outLeft = toLeft.begin();
    auto outRight = toRight.begin();
    for (auto inLeft = fromLeft.begin(); inLeft != fromLeft.end(); ++inLeft, ++inRight, ++outLeft, ++outRight) {
        leftGain = glideTo(leftGain, leftTarget, m_glide);
        rightGain = glideTo(rightGain, rightTarget, m_glide);
        const float left = *inLeft * leftGain;
        const float right = *inRight * rightGain;
        *inLeft = left;
        *inRight = right;
        *outLeft += left;
        *outRight += right;
        peak = std::max({peak, std::abs(left), std::abs(right)});
        sumSquares += 0.5 * (static_cast<double>(left) * left + static_cast<double>(right) * right);
    }
    m_levels->left.store(leftGain, std::memory_order_relaxed);
    m_levels->right.store(rightGain, std::memory_order_relaxed);
    m_rms.store(frames > 0 ? static_cast<float>(std::sqrt(sumSquares / static_cast<double>(frames))) : 0.0F,
                std::memory_order_relaxed);
    if (const int slot = m_loopSlot.load(std::memory_order_relaxed); loops != nullptr && slot >= 0) {
        loops->record(slot, m_left.data(), m_right.data(), mix.frames);
    }
    return peak;
}

void ChannelStrip::render(std::span<const MidiEvent> events, const AudioBlock& mix, bool anySolo, const TimeInfo& time,
                          const AudioInputs& inputs, const SectionGate& gate, LoopStation* loops) noexcept
{
    m_sentFrames = 0; // nothing to send until it mixes this block
    const uint64_t mask = m_sections.load(std::memory_order_relaxed);
    const bool outside = m_unsectioned.load(std::memory_order_relaxed);
    // Whether this strip plays in `section` (none: as set for outside any
    // section; out of range: every strip does).
    const auto inSection = [mask, outside](int section) {
        if (section < 0) return outside;
        return section >= 64 || ((mask >> section) & 1U) != 0;
    };
    // Whether a new note at `offset` is for this strip: its section is in force.
    const auto plays = [&gate, &inSection](int offset) {
        return inSection(offset < gate.switchAt ? gate.before : gate.after);
    };
    std::size_t routedCount = 0;
    uint64_t dropped = 0; // no room left in the block (counted, never unseen)
    for (const MidiEvent& event : events) {
        const bool newNote = (event.status & 0xF0) == 0x90 && event.data2 > 0;
        if (newNote && !plays(event.sampleOffset)) continue;
        // Another keyboard than this strip's: neither its notes nor its knobs (the app's own reach it).
        if (m_route.source != 0 && event.source != 0 && event.source != m_route.source) continue;
        // A controller mapped to a parameter moves it, and nothing else hears it.
        bool mapped = false;
        if ((event.status & 0xF0) == 0xB0) {
            const int channel = (event.status & 0x0F) + 1;
            for (std::size_t i = 0; i < m_mappings.size(); ++i) {
                const ParameterMapping& m = m_mappings.at(i);
                if (std::cmp_not_equal(m.controller, event.data1) || (m.midiChannel != 0 && m.midiChannel != channel)) continue;
                INode* target = mappingTarget(m);
                if (target == nullptr) continue;
                mapped = true;
                const double value = m.minimum + ((m.maximum - m.minimum) * core::shapeKnob(event.data2, m.curve));
                // With pickup, a knob that is not where the parameter is moves nothing until it gets there.
                if (m.pickup && !m_pickups.at(i).take(value, m_mappedNow.at(i).load(std::memory_order_relaxed))) continue;
                target->queueParameter(m.parameter, value, event.sampleOffset);
            }
        }
        if (mapped) continue;
        // A knob the app has not learned: the selected channel's only (#108).
        if (!reachesEveryChannel(event) && !m_takesKnobs.load(std::memory_order_relaxed)) continue;
        const auto routed = routeEvent(event, m_route);
        if (!routed) continue;
        if (routedCount == m_routed.size()) {
            ++dropped;
            continue;
        }
        m_routed.at(routedCount++) = *routed; // room checked above
    }
    if (dropped > 0) m_droppedEvents.fetch_add(dropped, std::memory_order_relaxed);
    // Its plugins hear the song playing only while its section is in force
    // (from the switch on, for this block): outside it a sequencer following
    // the clock stops, as the player set the section up (#133).
    TimeInfo clock = time;
    clock.playing = time.playing && inSection(gate.after);
    // Silenced strips still process so instruments and effect tails keep state.
    const bool audible = !m_mute.load(std::memory_order_relaxed) && (!anySolo || m_solo.load(std::memory_order_relaxed));
    const std::span<const MidiEvent> heard = effected(routedCount, mix.frames, clock);
    if (m_hardware) m_hardware->push(heard, audible); // a silenced strip starts no notes on the synth either
    produce(heard, mix.frames, clock, inputs);

    atomicMax(m_peak, mixInto(mix, audible ? m_gain.load(std::memory_order_relaxed) : 0.0F, time.sampleRate, loops));
}

void ChannelStrip::renderTail(std::span<const MidiEvent> events, const AudioBlock& mix, const TimeInfo& time,
                              LoopStation* loops) noexcept
{
    m_sentFrames = 0; // nothing to send until it mixes this block
    if (m_tailDone.load(std::memory_order_relaxed)) return;
    std::size_t routedCount = 0;
    for (const MidiEvent& event : events) {
        if (!isNoteOff(event) && !isSustain(event)) continue; // new notes belong to the new patch
        const auto routed = routeEvent(event, m_route);
        if (!routed) continue;
        if (routedCount == m_routed.size()) {
            m_droppedEvents.fetch_add(1, std::memory_order_relaxed);
            continue;
        }
        m_routed.at(routedCount++) = *routed; // room checked above
    }
    // Its sound is over: its plugins hear the song stopped, so a sequencer
    // does not play on into the next one (#133). Held notes still ring.
    TimeInfo clock = time;
    clock.playing = false;
    // (Through its MIDI effects too: a chord's other notes and an arpeggio end with the keys.)
    const std::span<const MidiEvent> heard = effected(routedCount, mix.frames, clock);
    if (m_hardware) m_hardware->push(heard, false); // the synth's held notes end with their keys
    produce(heard, mix.frames, clock, {});
    const float gain = m_mute.load(std::memory_order_relaxed) ? 0.0F : m_gain.load(std::memory_order_relaxed);
    const float peak = mixInto(mix, gain, time.sampleRate, loops);

    // Done after a second of silence with nothing held, or when it has
    // droned on long after every key was let go.
    if ((m_instrument && m_instrument->holdsNotes()) || holdsHardwareNotes()) {
        m_quietSamples = 0;
        m_releasedSamples = 0;
        return;
    }
    m_releasedSamples += mix.frames;
    m_quietSamples = peak < kQuietLevel ? m_quietSamples + mix.frames : 0;
    const auto quietEnough = static_cast<int64_t>(kQuietSeconds * time.sampleRate);
    const auto longest = static_cast<int64_t>(kLongestTailSeconds * time.sampleRate);
    if (m_quietSamples >= quietEnough || m_releasedSamples >= longest) m_tailDone.store(true, std::memory_order_relaxed);
}

RenderGraph::RenderGraph(std::vector<StripSpec> specs, double sampleRate, int maxBlock,
                         std::vector<std::shared_ptr<INode>> masterEffects, std::vector<std::shared_ptr<ChannelStrip>> tails,
                         std::vector<std::shared_ptr<INode>> auxEffects)
    : m_tails(std::move(tails)),
      m_masterEffects(std::move(masterEffects)),
      m_auxEffects(std::move(auxEffects)),
      m_auxLeft(m_auxEffects.empty() ? 0 : static_cast<std::size_t>(std::max(maxBlock, 0)), 0.0F),
      m_auxRight(m_auxLeft.size(), 0.0F),
      m_sampleRate(sampleRate),
      m_maxBlock(maxBlock)
{
    m_strips.reserve(specs.size());
    std::ranges::transform(specs, std::back_inserter(m_strips), [maxBlock](StripSpec& spec) {
        return std::make_shared<ChannelStrip>(std::move(spec), maxBlock);
    });
}

void RenderGraph::render(std::span<const MidiEvent> events, AudioBlock out, float masterGain, const TimeInfo& time,
                         const AudioInputs& inputs, const SectionGate& gate, LoopStation* loops,
                         std::span<float* const> sends) noexcept
{
    const auto frames = static_cast<std::size_t>(std::max(out.frames, 0));
    std::fill_n(out.left, frames, 0.0F);
    std::fill_n(out.right, frames, 0.0F);
    if (out.frames > m_maxBlock) {
        m_oversizedBlocks.fetch_add(1, std::memory_order_relaxed); // never overrun strip buffers
        return;
    }
    if (out.frames <= 0) return;

    // A strip sent to outputs of its own plays there directly (its fader, not
    // the master's); a pair the device does not have: the mix.
    const auto blockFor = [&out, &sends](int pair) { return sendPair(sends, pair, out); };
    const bool anySolo = std::ranges::any_of(m_strips, [](const auto& s) { return s->solo(); });
    for (const auto& channel : m_strips) {
        channel->render(events, blockFor(channel->outputPair()), anySolo, time, inputs, gate, loops);
    }
    for (const auto& tail : m_tails) {
        if (out.frames <= tail->maxBlock()) tail->renderTail(events, blockFor(tail->outputPair()), time, loops);
    }
    // The aux bus: every strip's send (tails' too: a reverb tail rings on)
    // through its effects, into the mix.
    if (!m_auxEffects.empty()) {
        const AudioBlock aux{.left = m_auxLeft.data(), .right = m_auxRight.data(), .frames = out.frames};
        std::fill_n(m_auxLeft.begin(), frames, 0.0F);
        std::fill_n(m_auxRight.begin(), frames, 0.0F);
        for (const auto& channel : m_strips) channel->addSend(aux);
        for (const auto& tail : m_tails) tail->addSend(aux);
        for (const auto& effect : m_auxEffects) effect->process({}, aux, time);
        const auto add = [](float mix, float bus) { return mix + bus; };
        const std::span<float> mixLeft(out.left, frames);
        const std::span<float> mixRight(out.right, frames);
        std::ranges::transform(mixLeft, std::span<const float>(m_auxLeft).first(frames), mixLeft.begin(), add);
        std::ranges::transform(mixRight, std::span<const float>(m_auxRight).first(frames), mixRight.begin(), add);
    }
    // The loops, whatever patch is playing, through the master effects.
    if (loops != nullptr) loops->play(out.left, out.right, out.frames);
    for (const auto& effect : m_masterEffects) {
        effect->process({}, out, time);
    }
    const auto gain = [masterGain](float sample) { return sample * masterGain; };
    const std::span<float> left(out.left, frames);
    const std::span<float> right(out.right, frames);
    std::ranges::transform(left, left.begin(), gain);
    std::ranges::transform(right, right.begin(), gain);
}

ChannelStrip* RenderGraph::strip(std::size_t index)
{
    return index < m_strips.size() ? m_strips.at(index).get() : nullptr;
}

uint64_t RenderGraph::takeDroppedEvents()
{
    const auto take = [](uint64_t sum, const std::shared_ptr<ChannelStrip>& one) { return sum + one->takeDroppedEvents(); };
    const uint64_t live = std::accumulate(m_strips.begin(), m_strips.end(), uint64_t{0}, take);
    return std::accumulate(m_tails.begin(), m_tails.end(), live, take);
}

ChannelStrip* RenderGraph::findStrip(const core::ChannelId& id)
{
    const auto it = std::ranges::find_if(m_strips, [&id](const auto& s) { return s->id() == id; });
    return it == m_strips.end() ? nullptr : it->get();
}

} // namespace gigchain::engine
