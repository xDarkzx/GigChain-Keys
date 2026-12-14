#pragma once

#include "PlayedKeyFeed.h"

#include "gigchain/engine/FakeEngineFactory.h"
#include "gigchain/engine/IEngine.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace gigchain::engine {

class PluginNode;

// The demo engine, for tests and as a no-sound safety net: see
// FakeEngineFactory.h for why it exists. It plays nothing; the app's sound
// comes from RealEngine. "Fake" here is the testing word for a stand-in.
class FakeEngine final : public IEngine
{
public:
    explicit FakeEngine(Clock clock);

    using IEngine::applyPatch;
    void applyPatch(const core::SongId& song, const core::Patch& patch) override;
    void preload(const core::Setlist&) override {}
    void relinkInstances(const core::Setlist&) override {} // (demo plugins load nothing)
    void renameInstances(const std::map<QString, QString>&) override {}
    void setProgressHandler(LoadProgress) override {}
    void setControlTriggers(const ControlTriggers&) override {}
    std::vector<ControlAction> takeControlActions() override { return {}; }
    int takeProgramChange() override { return -1; } // no MIDI input
    MidiTrigger takeLearnedTrigger() override { return std::exchange(m_learned, {}); }
    uint32_t takeTransportRequests() override { return 0; }
    void panic() override {}
    [[nodiscard]] QStringList blockedPlugins() const override { return {}; }
    void unblockPlugin(const QString&) override {}
    std::vector<QString> storePluginStates(core::Setlist&) override { return {}; } // demo plugins have no settings
    std::vector<QString> storePluginStatesOf(core::Setlist&, const std::set<QString>&) override { return {}; }
    bool takePluginEdits() override { return false; }
    [[nodiscard]] std::size_t loadedPluginCount() const override { return 0; }
    [[nodiscard]] std::vector<PluginInfo> availablePlugins() const override;
    [[nodiscard]] QString pluginFolder() const override { return {}; } // its plugins are not on disk
    [[nodiscard]] QStringList pluginFolders() const override { return {}; }
    void rescanPlugins(const QStringList&) override {} // (nothing on disk to find)
    void setTuning(double a4Hz) override; // (its built-in instruments are the real ones)
    void setDropoutWarnings(bool) override {} // (no audio device: none)
    void setSilencePreviousPatch(bool) override {} // (nothing rings out in the demo)
    void setGlobalTranspose(int semitones) override { m_globalTranspose = std::clamp(semitones, -kMaxGlobalTranspose, kMaxGlobalTranspose); }
    [[nodiscard]] int globalTranspose() const override { return m_globalTranspose; }
    [[nodiscard]] LevelReading channelLevel(const core::ChannelId& id) override;
    [[nodiscard]] LevelReading masterLevel() override;
    [[nodiscard]] float cpuLoad() const override;
    [[nodiscard]] bool midiActivity() const override;
    [[nodiscard]] MidiActivity keyboardActivity() const override { return m_keyboard; }
    void setChannelVolume(const core::ChannelId& id, double volumeDb) override;
    void setChannelPan(const core::ChannelId& id, double pan) override;
    void setChannelMute(const core::ChannelId& id, bool mute) override;
    void setChannelSolo(const core::ChannelId& id, bool solo) override;
    void setMasterVolume(double volumeDb) override;
    [[nodiscard]] double masterVolume() const override;
    void setMasterMute(bool mute) override { m_masterMuted = mute; }
    void setMasterEffects(const std::vector<core::PluginSlot>& effects) override { m_masterEffects = effects; }
    std::vector<QString> storeMasterEffectStates(std::vector<core::PluginSlot>&) override { return {}; }
    bool takeMasterEdits() override { return false; }
    core::Result<std::unique_ptr<IPluginEditor>> createMasterEffectEditor(int) override
    {
        return std::unique_ptr<IPluginEditor>(); // demo plugins have no editors
    }
    void setOutputLimiter(bool, double) override {}
    bool takeLimiterActivity() override { return false; }
    [[nodiscard]] bool masterMuted() const override { return m_masterMuted; }
    void injectNote(int midiChannel, int note, int velocity) override { noteIn(midiChannel, note, velocity, false); }
    void playKey(int midiChannel, int note, int velocity) override { noteIn(midiChannel, note, velocity, true); }
    // (The demo has no instruments to hear it; a knob learned for the mixer moves it.)
    void injectController(int midiChannel, int controller, int value) override { controllerIn(midiChannel, controller, value, false); }
    // Notes and controllers as playKey / injectController, the player's (any
    // keyboard name: the demo has no keyboards to tell apart); each one logged.
    core::Result<void> injectMidi(const QString& keyboard, const QByteArray& bytes) override;
    // No audio, no clock: a timed note plays at once (its keys light), and the clock stands.
    void scheduleNote(int midiChannel, int note, int velocity, double /*quarter*/) override { injectNote(midiChannel, note, velocity); }
    void clearScheduledNotes() override {}
    [[nodiscard]] BeatClock beatClock() const override { return BeatClock{.tempo = m_tempo}; }
    std::vector<KeyPress> takeKeyPresses() override { return std::exchange(m_presses, {}); } // (played on screen)
    std::vector<PlayedKey> takePlayedKeys() override { return m_playedFeed.take(); } // (the player's, a pad's press never)
    std::vector<Notice> poll() override;
    [[nodiscard]] QString statusText() const override;
    [[nodiscard]] std::vector<AudioOutput> audioOutputs() const override;
    [[nodiscard]] AudioSetup audioSetup() const override { return m_setup; }
    core::Result<void> setAudioSetup(const AudioSetup& setup) override;
    // The inputs switched on are plugged in (none until a setup names some).
    [[nodiscard]] std::vector<MidiPort> midiInputs() const override
    {
        std::vector<MidiPort> ports(static_cast<std::size_t>(m_midiSetup.enabled.size()));
        std::ranges::transform(m_midiSetup.enabled, ports.begin(), [](const QString& name) {
            MidiPort port;
            port.name = name;
            port.enabled = true;
            return port;
        });
        return ports;
    }
    [[nodiscard]] MidiSetup midiSetup() const override { return m_midiSetup; }
    core::Result<void> setMidiSetup(const MidiSetup& setup) override
    {
        m_midiSetup = setup;
        return {};
    }
    core::Result<std::unique_ptr<IPluginEditor>> createEditor(const core::ChannelId& id) override;
    core::Result<std::unique_ptr<IPluginEditor>> createEffectEditor(const core::ChannelId&, int) override
    {
        return std::unique_ptr<IPluginEditor>(); // demo plugins have no editors
    }
    core::Result<std::unique_ptr<IPluginEditor>> createMidiPluginEditor(const core::ChannelId&, int) override
    {
        return std::unique_ptr<IPluginEditor>();
    }
    core::Result<std::unique_ptr<IPluginEditor>> createEditorForPlugin(const QString& pluginId) override;

    void setTempo(double bpm) override
    {
        if (bpm >= 20.0 && bpm <= 400.0) m_tempo = bpm;
    }
    [[nodiscard]] double tempo() const override { return m_tempo; }
    void setClick(bool on, double) override { m_click = on; }
    void setClickOutput(int) override {}
    void setAuxEffects(const std::vector<core::PluginSlot>& effects) override { m_auxEffects = effects; }
    std::vector<QString> storeAuxEffectStates(std::vector<core::PluginSlot>&) override { return {}; }
    bool takeAuxEdits() override { return false; }
    core::Result<std::unique_ptr<IPluginEditor>> createAuxEffectEditor(int) override
    {
        return std::unique_ptr<IPluginEditor>(); // demo plugins have no editors
    }
    void setChannelSend(const core::ChannelId&, double) override {}
    // (The demo makes no sound: nothing to record.)
    core::Result<void> startRecording(const QString&) override
    {
        return core::fail(core::ErrorCode::DeviceUnavailable, QStringLiteral("Nothing to record: running without sound"));
    }
    core::Result<double> stopRecording() override { return core::fail(core::ErrorCode::InvalidData, QStringLiteral("Not recording")); }
    [[nodiscard]] bool recording() const override { return false; }
    [[nodiscard]] QString recordingPath() const override { return {}; }
    // (As an 8-output interface, so the output choices can be seen and tested.)
    [[nodiscard]] int outputChannels() const override { return 8; }
    [[nodiscard]] bool clickOn() const override { return m_click; }
    void setClickOnlyWhilePlaying(bool only) override { m_clickOnlyWhilePlaying = only; }
    [[nodiscard]] bool clickOnlyWhilePlaying() const override { return m_clickOnlyWhilePlaying; }
    void setPractising(bool playing) override { m_practising = playing; }
    [[nodiscard]] bool practising() const { return m_practising; }
    // The demo "reads" any track at once, as three minutes long.
    void setBackingTrack(const QString& path) override
    {
        if (path == m_track.path) return;
        m_track = BackingTrackState{.path = path, .loading = false, .loaded = !path.isEmpty(), .playing = false,
                                    .position = 0.0, .length = path.isEmpty() ? 0.0 : 180.0};
    }
    void setBackingStems(const std::vector<BackingStemFile>&) override {}
    void playBackingTrack(bool play) override { m_track.playing = play && m_track.loaded; }
    void rewindBackingTrack() override { m_track.position = 0.0; }
    void seekBackingTrack(double seconds) override
    {
        if (m_track.loaded) m_track.position = std::clamp(seconds, 0.0, m_track.length);
    }
    void setBackingTrackVolume(double) override {}
    [[nodiscard]] BackingTrackState backingTrack() const override { return m_track; }
    void setSustainPads(const SustainPadsSettings& settings) override { m_sustainPads = settings; }
    core::Result<void> setSustainPadsInstrument(const QString& pluginId, const QByteArray& state) override
    {
        m_sustainPadsInstrument = pluginId;
        m_sustainPadsState = pluginId.isEmpty() ? QByteArray{} : state;
        return {};
    }
    [[nodiscard]] core::Result<QByteArray> sustainPadsInstrumentState() const override { return m_sustainPadsState; }
    core::Result<std::unique_ptr<IPluginEditor>> createSustainPadsEditor() override { return std::unique_ptr<IPluginEditor>{}; }
    bool takeSustainPadsEdits() override { return false; }
    void setSustainPadsEffects(const std::vector<core::PluginSlot>& effects) override { m_sustainPadsEffects = effects; }
    std::vector<QString> storeSustainPadsEffectStates(std::vector<core::PluginSlot>&) override { return {}; }
    bool takeSustainPadsEffectEdits() override { return false; }
    core::Result<std::unique_ptr<IPluginEditor>> createSustainPadsEffectEditor(int) override { return std::unique_ptr<IPluginEditor>{}; }
    [[nodiscard]] LevelReading sustainPadsLevel() override
    {
        return m_sustainPads.active ? LevelReading{.peak = 0.3F, .rms = 0.1F} : LevelReading{};
    }
    // Saw Stack Pro's own (its type and knobs, as the real one has them);
    // any other instrument: two made-up ones.
    [[nodiscard]] std::vector<PluginParameter> pluginParameters(const core::ChannelId& id, int target) const override;
    std::optional<PluginParameter> takeTouchedParameter(const core::ChannelId&, int) override { return std::nullopt; }
    [[nodiscard]] double pluginParameterValue(const core::ChannelId& id, int target, uint32_t parameter) const override;
    // The app's own instruments: their settings go through the real (unprepared)
    // instrument, so a type brings its own; a reading (not a setting) is kept as set.
    core::Result<void> setPluginParameter(const core::ChannelId& id, int target, uint32_t parameter, double value) override;
    // Kept as chosen, per channel (nothing is read).
    [[nodiscard]] QString instrumentFile(const core::ChannelId& id) const override;
    core::Result<void> setInstrumentFile(const core::ChannelId& id, const QString& path) override;
    std::optional<std::pair<int, int>> takeMovedController() override { return std::exchange(m_moved, std::nullopt); }
    [[nodiscard]] std::vector<AudioInputDevice> audioInputDevices() const override
    {
        return {{.driver = AudioDriver::System, .name = QStringLiteral("Demo input"), .channels = 2}};
    }
    [[nodiscard]] int audioInputChannels() const override { return m_setup.inputDevice.isEmpty() ? 0 : 2; }
    [[nodiscard]] QStringList midiOutputs() const override { return {}; }

    // The demo does not count bars: Play shows the first bar of the section.
    void setTimeSignature(int, int) override {}
    void setSongKey(int, bool) override {} // (the demo plays no MIDI effects)
    void setKeyChordsOn(bool on) override { m_keyChordsOn = on; }
    [[nodiscard]] bool keyChordsOn() const override { return m_keyChordsOn; }
    bool m_keyChordsOn = true;
    void setSongSections(const SongSections& sections) override
    {
        SongSections sameSelection = sections;
        sameSelection.selected = m_sections.selected;
        const bool onlyTheSelection = sameSelection == m_sections; // (the song plays on as it is)
        m_sections = sections;
        if (!onlyTheSelection) m_position = SongPosition{.section = sections.sections.empty() ? -1 : 0};
    }
    void playSong(int fromSection, bool) override
    {
        fromSection = std::max(fromSection, 0); // (-1: the top)
        if (std::cmp_greater_equal(fromSection, m_sections.sections.size())) return;
        m_position = SongPosition{.playing = true, .countingIn = false, .section = fromSection, .bar = 1,
                                  .bars = m_sections.sections.at(static_cast<std::size_t>(fromSection)).bars,
                                  .part = fromSection};
    }
    void stopSong() override
    {
        m_position.playing = false;
        m_position.bar = 0;
    }
    void jumpToSection(int section) override
    {
        if (section < 0 || std::cmp_greater_equal(section, m_sections.sections.size())) return;
        m_position.section = section;
        m_position.bars = m_sections.sections.at(static_cast<std::size_t>(section)).bars;
        m_position.bar = m_position.playing ? 1 : 0;
        // The part: the section's first in the flow (or, without one, the section itself).
        const auto first = std::ranges::find(m_sections.parts, section);
        m_position.part = m_sections.parts.empty() ? section
                          : first != m_sections.parts.end() ? static_cast<int>(first - m_sections.parts.begin()) : -1;
    }
    // (No count runs here: what is queued is only shown.)
    void queueNextPart() override { m_position.queuedPart = m_position.queuedPart >= 0 ? -1 : m_position.part + 1; }
    void queuePart(int part) override
    {
        // Stopped: that part is where the song is (its section, the parts' order or the sections').
        if (!m_position.playing) {
            const bool listed = part >= 0 && std::cmp_less(part, m_sections.parts.size());
            jumpToSection(listed ? m_sections.parts.at(static_cast<std::size_t>(part)) : part);
            m_position.part = part;
            return;
        }
        m_position.queuedPart = m_position.queuedPart == part ? -1 : part;
    }
    void repeatPart() override { ++m_position.repeats; }
    void toggleHoldPart() override { m_position.hold = !m_position.hold; }
    void toggleStopAtEndOfPart() override { m_position.stopAtEnd = !m_position.stopAtEnd; }
    void cancelQueuedParts() override
    {
        m_position.queuedPart = -1;
        m_position.repeats = 0;
        m_position.hold = false;
        m_position.stopAtEnd = false;
    }
    [[nodiscard]] SongPosition songPosition() const override { return m_position; }

    // The demo's loops change state at once (no sound, no bars): a 4-bar loop.
    void loopCommand(const core::ChannelId& channel, LoopCommand command) override
    {
        auto it = std::ranges::find_if(m_loops, [&channel](const ChannelLoop& l) { return l.channel == channel; });
        if (it == m_loops.end()) {
            if (command != LoopCommand::Record) return;
            m_loops.push_back(ChannelLoop{.channel = channel});
            it = std::prev(m_loops.end());
        }
        ChannelLoop& loop = *it;
        using S = LoopState;
        switch (command) {
        case LoopCommand::Record:
            if (loop.state == S::Empty) loop.state = S::Recording;
            else if (loop.state == S::Recording) loop = ChannelLoop{.channel = channel, .state = S::Playing, .progress = 0.0, .bar = 1, .bars = 4, .layers = 0};
            else if (loop.state == S::Playing) loop.state = S::Overdubbing;
            else if (loop.state == S::Overdubbing) {
                loop.state = S::Playing;
                ++loop.layers;
            }
            break;
        case LoopCommand::PlayStop:
            if (loop.state == S::Playing || loop.state == S::Overdubbing) loop.state = S::Stopped;
            else if (loop.state == S::Stopped) loop.state = S::Playing;
            else if (loop.state == S::Recording) loop = ChannelLoop{.channel = channel, .state = S::Playing, .progress = 0.0, .bar = 1, .bars = 4, .layers = 0};
            break;
        case LoopCommand::Undo:
            if (loop.state == S::Overdubbing) loop.state = S::Playing;
            else if (loop.layers > 0) --loop.layers;
            break;
        case LoopCommand::Stop:
            if (loop.state == S::Recording) m_loops.erase(it);
            else loop.state = S::Stopped;
            break;
        case LoopCommand::Clear: m_loops.erase(it); break;
        }
        // (Started now when it has just begun playing: loops() counts from here.)
        const auto now = std::ranges::find_if(m_loops, [&channel](const ChannelLoop& l) { return l.channel == channel; });
        const bool going = now != m_loops.end() && (now->state == LoopState::Playing || now->state == LoopState::Overdubbing);
        if (going && !m_loopStarted.contains(channel.value())) m_loopStarted[channel.value()] = m_clock();
        if (!going) m_loopStarted.erase(channel.value());
    }
    void setLoopSync(bool) override {}
    void setLoopBars(int) override {}
    void setTempoFromFirstLoop(bool) override {}
    void stopAllLoops() override
    {
        std::erase_if(m_loops, [](const ChannelLoop& l) { return l.state == LoopState::Recording; });
        for (ChannelLoop& loop : m_loops) loop.state = LoopState::Stopped;
        m_loopStarted.clear();
    }
    void clearAllLoops() override
    {
        m_loops.clear();
        m_loopStarted.clear();
    }
    // A playing loop goes round at the tempo, as a real one does (so the demo
    // and its videos show it moving): where it is, from when it last started.
    [[nodiscard]] std::vector<ChannelLoop> loops() const override
    {
        std::vector<ChannelLoop> now = m_loops;
        const double clock = m_clock();
        for (ChannelLoop& loop : now) {
            if (loop.state != LoopState::Playing && loop.state != LoopState::Overdubbing) continue;
            const auto started = m_loopStarted.find(loop.channel.value());
            if (started == m_loopStarted.end() || loop.bars <= 0) continue;
            const double seconds = clock - started->second;
            const double bars = seconds * m_tempo / 60.0 / 4.0; // (4/4)
            loop.progress = std::fmod(bars, loop.bars) / loop.bars;
            loop.bar = 1 + static_cast<int>(std::fmod(bars, loop.bars));
        }
        return now;
    }
    // The demo has no MIDI input: nothing is ever pressed or turned.
    void setLoopControls(const LoopTriggers&, const SelectorKnob&) override {}
    std::vector<LoopAction> takeLoopActions() override { return {}; }
    SelectorMove takeSelectorMove() override { return {}; }
    // A pad assigned to the panel, played (injectNote): a press of its button.
    void setPanelControls(const PanelTriggers& triggers) override { m_panel = triggers; }
    std::vector<PanelPress> takePanelPresses() override { return std::exchange(m_panelPresses, {}); }
    std::optional<std::array<int, 3>> takeControllerMove() override { return std::nullopt; }
    void setAppKnobs(const AppKnobs& knobs) override { m_appKnobs = knobs; }
    AppKnobValues takeAppKnobValues() override
    {
        AppKnobValues none{};
        none.fill(-1);
        return std::exchange(m_appKnobValues, none);
    }

private:
    // A note or controller in: `fromPlayer` (playKey, injectMidi) also goes
    // in the history's feed, unless a pad or a mixer knob took it.
    void noteIn(int midiChannel, int note, int velocity, bool fromPlayer);
    void controllerIn(int midiChannel, int controller, int value, bool fromPlayer);

    int m_globalTranspose = 0;
    std::optional<std::pair<int, int>> m_moved; // the last controller injected (channel 1-16, number), not yet taken
    std::map<uint32_t, double> m_parameterValues; // set through setPluginParameter (any plugin; the built-ins' readings)
    std::map<QString, QString> m_instrumentFiles;  // set through setInstrumentFile, by channel id
    std::map<QString, std::shared_ptr<PluginNode>> m_builtins; // each built-in channel's instrument (never played), by channel id
    // The app's own effects in a channel's effects (never played), by
    // "channel id/index/plugin id": their windows show their real settings.
    std::map<QString, std::shared_ptr<PluginNode>> m_builtinEffects;
    std::map<QString, std::vector<QString>> m_effectIds; // each channel's effects' plugin ids, in order (the patch's)
    MidiTrigger m_learned;                      // the last pad, key or button pressed, not yet taken (Learn)
    PanelTriggers m_panel;                      // the panel's pads
    std::vector<PanelPress> m_panelPresses;     // pressed since last asked
    AppKnobs m_appKnobs{};
    AppKnobValues m_appKnobValues = [] {
        AppKnobValues none{};
        none.fill(-1);
        return none;
    }();
    std::vector<ChannelLoop> m_loops;
    std::map<QString, double> m_loopStarted; // when each playing loop began (m_clock's seconds)
    SongSections m_sections;
    SongPosition m_position;
    std::vector<KeyPress> m_presses; // keys played on screen, not yet taken
    PlayedKeyFeed m_playedFeed{kMostPlayedKeys}; // the player's keys and pedal, for the history (as the real engine's)
    double m_tempo = 120.0;
    bool m_click = false;
    bool m_clickOnlyWhilePlaying = false;
    bool m_practising = false;
    SustainPadsSettings m_sustainPads;
    QString m_sustainPadsInstrument;
    std::vector<core::PluginSlot> m_sustainPadsEffects;
    QByteArray m_sustainPadsState;
    MidiActivity m_keyboard; // notes played on screen (the demo has no MIDI input)
    BackingTrackState m_track;
    struct ChannelState
    {
        core::ChannelId id;
        double volumeDb = 0.0;
        bool mute = false;
        bool solo = false;
        QString builtin; // plays one of the app's own instruments (this id): its real knobs are shown
    };

    ChannelState* find(const core::ChannelId& id);
    // The channel's own instrument (Saw Stack Pro, Piano Pro), or nullptr.
    [[nodiscard]] PluginNode* builtinOf(const core::ChannelId& id, int target) const;

    Clock m_clock;
    std::vector<ChannelState> m_channels;
    double m_masterDb = 0.0;
    bool m_masterMuted = false;
    std::vector<core::PluginSlot> m_masterEffects;
    std::vector<core::PluginSlot> m_auxEffects;
    AudioSetup m_setup{.driver = AudioDriver::System, .device = QStringLiteral("Demo output"), .sampleRate = 48000,
                       .bufferFrames = 256, .inputDevice = {}};
    MidiSetup m_midiSetup;
};

} // namespace gigchain::engine
