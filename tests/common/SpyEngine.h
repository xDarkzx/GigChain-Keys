#pragma once

#include "gigchain/core/PluginSharing.h"
#include "gigchain/engine/IEngine.h"
#include "gigchain/engine/IPluginEditor.h"

#include <algorithm>
#include <array>
#include <map>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace gigchain::test {

// A plugin's window that draws nothing, counted while it lives: how many of
// each channel's plugin windows are open, and the most ever open at once.
class SpyEditor final : public engine::IPluginEditor
{
public:
    SpyEditor(QString channel, std::map<QString, int>& open, std::map<QString, int>& most)
        : m_channel(std::move(channel)), m_open(open), m_most(most)
    {
        const int now = ++m_open[m_channel];
        m_most[m_channel] = std::max(m_most[m_channel], now);
    }
    ~SpyEditor() override { --m_open[m_channel]; }
    SpyEditor(const SpyEditor&) = delete;
    SpyEditor& operator=(const SpyEditor&) = delete;
    SpyEditor(SpyEditor&&) = delete;
    SpyEditor& operator=(SpyEditor&&) = delete;

    [[nodiscard]] QString title() const override { return m_channel; }
    [[nodiscard]] QSize preferredSize() const override { return {640, 400}; }
    [[nodiscard]] bool isAttached() const override { return m_attached; }
    core::Result<void> attach(engine::NativeParent) override
    {
        m_attached = true;
        return {};
    }
    void detach() override { m_attached = false; }
    void setFitter(Fitter fitter) override { m_fitter = std::move(fitter); }
    void setContentScale(double) override {}
    void updateGeometry() override
    {
        if (m_fitter) m_fitter(preferredSize());
    }

private:
    QString m_channel;
    std::map<QString, int>& m_open;
    std::map<QString, int>& m_most;
    bool m_attached = false;
    Fitter m_fitter;
};

// An IEngine that records what the UI asked of it.
class SpyEngine final : public engine::IEngine
{
public:
    int applyCount = 0;
    core::Patch lastPatch;
    std::map<QString, double> volumes;
    std::map<QString, double> pans;
    std::map<QString, bool> mutes;
    std::map<QString, bool> solos;
    double master = 0.0;
    std::vector<std::array<int, 3>> notes;
    std::vector<engine::Notice> pendingNotices;

    using engine::IEngine::applyPatch;
    int preloadCount = 0;
    void preload(const core::Setlist&) override { ++preloadCount; }
    int relinkCount = 0;
    void relinkInstances(const core::Setlist&) override { ++relinkCount; }
    std::map<QString, QString> renamedInstances; // every rename asked for, old key -> new
    void renameInstances(const std::map<QString, QString>& renamed) override { renamedInstances.insert(renamed.begin(), renamed.end()); }
    void setProgressHandler(engine::LoadProgress) override {}
    [[nodiscard]] std::size_t loadedPluginCount() const override { return 0; }
    QStringList blocked;
    [[nodiscard]] QStringList blockedPlugins() const override { return blocked; }
    void unblockPlugin(const QString& pluginId) override { blocked.removeAll(pluginId); }
    engine::ControlTriggers triggers{};
    void setControlTriggers(const engine::ControlTriggers& chosen) override { triggers = chosen; }
    std::vector<engine::ControlAction> pendingActions;
    std::vector<engine::ControlAction> takeControlActions() override { return std::exchange(pendingActions, {}); }
    int pendingProgram = -1;
    int takeProgramChange() override { return std::exchange(pendingProgram, -1); }
    engine::MidiTrigger learned;
    engine::MidiTrigger takeLearnedTrigger() override { return std::exchange(learned, {}); }
    uint32_t transportRequests = 0; // what the next poll takes (transport::k*)
    uint32_t takeTransportRequests() override { return std::exchange(transportRequests, 0U); }
    int panics = 0;
    void panic() override { ++panics; }
    int storeCount = 0;
    std::vector<QString> storeProblems;
    // Plugins (by id) whose settings cannot be read when asked for by key.
    std::set<QString> brokenPlugins;
    std::vector<QString> storePluginStatesOf(core::Setlist& setlist, const std::set<QString>& keys) override
    {
        ++storeCount;
        std::vector<QString> problems;
        for (auto& song : setlist.songs) {
            for (auto& patch : song.patches) {
                for (const core::PluginUse& use : core::pluginUses(song.id, patch)) {
                    if (!keys.contains(use.key)) continue;
                    if (brokenPlugins.contains(use.slot->pluginId)) {
                        problems.push_back(QStringLiteral("The settings of %1 could not be saved: busy").arg(use.slot->displayName));
                        continue;
                    }
                    auto& channel = patch.channels.at(static_cast<std::size_t>(use.channel));
                    const auto at = static_cast<std::size_t>(use.index);
                    core::PluginSlot& slot = use.place == core::PluginUse::Place::Instrument ? *channel.instrument
                                             : use.place == core::PluginUse::Place::Effect   ? channel.effects.at(at)
                                                                                             : channel.midiPlugins.at(at);
                    slot.state = "spy settings: " + slot.pluginId.toUtf8();
                }
            }
        }
        return problems;
    }
    std::vector<QString> storePluginStates(core::Setlist& setlist) override
    {
        ++storeCount;
        for (auto& song : setlist.songs) {
            for (auto& patch : song.patches) {
                for (auto& channel : patch.channels) {
                    if (channel.instrument) channel.instrument->state = "spy settings: " + channel.instrument->pluginId.toUtf8();
                }
            }
        }
        return storeProblems;
    }
    bool pluginEdited = false;
    bool takePluginEdits() override { return std::exchange(pluginEdited, false); }
    void applyPatch(const core::SongId&, const core::Patch& patch) override
    {
        ++applyCount;
        calls.push_back(QStringLiteral("patch"));
        lastPatch = patch;
    }
    [[nodiscard]] QString pluginFolder() const override { return {}; } // its plugins are not on disk
    bool silencePrevious = false;
    void setSilencePreviousPatch(bool silence) override { silencePrevious = silence; }
    bool dropoutWarnings = true;
    void setDropoutWarnings(bool on) override { dropoutWarnings = on; }
    double tuningHz = 440.0; // the last setTuning
    int transpose = 0;       // setGlobalTranspose
    void setTuning(double a4Hz) override { tuningHz = a4Hz; }
    void setGlobalTranspose(int semitones) override { transpose = semitones; }
    [[nodiscard]] int globalTranspose() const override { return transpose; }
    QStringList standardFolders;   // what pluginFolders() gives before the user's own
    QStringList userFolders;       // the last rescanPlugins' folders
    int rescans = 0;
    [[nodiscard]] QStringList pluginFolders() const override { return standardFolders + userFolders; }
    void rescanPlugins(const QStringList& folders) override
    {
        ++rescans;
        userFolders = folders;
    }
    [[nodiscard]] std::vector<engine::PluginInfo> availablePlugins() const override
    {
        return {
            {.id = QStringLiteral("spy/Piano.vst3"), .name = QStringLiteral("Spy Piano"), .vendor = QStringLiteral("Spy"),
             .kind = engine::PluginKind::Instrument, .subCategories = QStringLiteral("Instrument|Piano"),
             .version = QStringLiteral("1.0"), .classId = {}, .website = QStringLiteral("https://spy.example"),
             .email = QStringLiteral("help@spy.example"), .sdkVersion = QStringLiteral("VST 3.8.0")},
            // Its "website" would start a program: the app must never open it.
            {.id = QStringLiteral("spy/Pad.vst3"), .name = QStringLiteral("Spy Pad"), .vendor = QStringLiteral("Spy"),
             .kind = engine::PluginKind::Instrument, .subCategories = QStringLiteral("Instrument|Synth"),
             .version = QStringLiteral("1.0"), .classId = {}, .website = QStringLiteral("file:///C:/Windows/System32/calc.exe"),
             .email = {}, .sdkVersion = {}},
            {.id = QStringLiteral("spy/Reverb.vst3"), .name = QStringLiteral("Spy Reverb"), .vendor = QStringLiteral("Other"),
             .kind = engine::PluginKind::Effect, .subCategories = QStringLiteral("Fx|Reverb"),
             .version = QStringLiteral("1.0"), .classId = {}, .website = {}, .email = {}, .sdkVersion = {}},
        };
    }
    [[nodiscard]] engine::LevelReading channelLevel(const core::ChannelId&) override { return {0.5F, 0.25F}; }
    // A peak that came before (the engine reports the peak since the last reading): given once, then 0.4.
    float earlierPeak = 0.0F;
    [[nodiscard]] engine::LevelReading masterLevel() override { return {std::max(std::exchange(earlierPeak, 0.0F), 0.4F), 0.2F}; }
    [[nodiscard]] float cpuLoad() const override { return 0.25F; }
    [[nodiscard]] bool midiActivity() const override { return true; }
    engine::MidiActivity keyboard;
    [[nodiscard]] engine::MidiActivity keyboardActivity() const override { return keyboard; }
    void setChannelVolume(const core::ChannelId& id, double db) override { volumes[id.value()] = db; }
    void setChannelPan(const core::ChannelId& id, double pan) override { pans[id.value()] = pan; }
    void setChannelMute(const core::ChannelId& id, bool mute) override { mutes[id.value()] = mute; }
    void setChannelSolo(const core::ChannelId& id, bool solo) override { solos[id.value()] = solo; }
    void setMasterVolume(double db) override { master = db; }
    [[nodiscard]] double masterVolume() const override { return master; }
    std::vector<core::PluginSlot> masterEffects;
    int masterEffectChanges = 0;
    void setMasterEffects(const std::vector<core::PluginSlot>& effects) override
    {
        ++masterEffectChanges;
        masterEffects = effects;
    }
    std::vector<QString> storeMasterEffectStates(std::vector<core::PluginSlot>& effects) override
    {
        for (auto& slot : effects) slot.state = "spy master settings: " + slot.pluginId.toUtf8();
        return {};
    }
    bool masterEdited = false;
    bool takeMasterEdits() override { return std::exchange(masterEdited, false); }
    std::vector<int> masterEditorRequests;
    core::Result<std::unique_ptr<engine::IPluginEditor>> createMasterEffectEditor(int effect) override
    {
        masterEditorRequests.push_back(effect);
        return core::fail(core::ErrorCode::InvalidData, QStringLiteral("Spy effects have no window"));
    }
    std::vector<core::PluginSlot> auxEffects;
    void setAuxEffects(const std::vector<core::PluginSlot>& effects) override { auxEffects = effects; }
    std::vector<QString> storeAuxEffectStates(std::vector<core::PluginSlot>& effects) override
    {
        for (auto& slot : effects) slot.state = "spy aux settings: " + slot.pluginId.toUtf8();
        return {};
    }
    bool takeAuxEdits() override { return false; }
    core::Result<std::unique_ptr<engine::IPluginEditor>> createAuxEffectEditor(int) override
    {
        return core::fail(core::ErrorCode::InvalidData, QStringLiteral("Spy effects have no window"));
    }
    std::map<QString, double> sends;
    void setChannelSend(const core::ChannelId& id, double sendDb) override { sends[id.value()] = sendDb; }
    bool limiterOn = true;
    double limiterCeiling = -1.0;
    void setOutputLimiter(bool enabled, double ceilingDb) override
    {
        limiterOn = enabled;
        limiterCeiling = ceilingDb;
    }
    bool limiterActivity = false;
    bool takeLimiterActivity() override { return std::exchange(limiterActivity, false); }
    bool muted = false;
    void setMasterMute(bool mute) override { muted = mute; }
    [[nodiscard]] bool masterMuted() const override { return muted; }
    void injectNote(int channel, int note, int velocity) override { notes.push_back({channel, note, velocity}); }
    std::vector<std::array<int, 3>> keysPlayed; // playKey(): {channel, note, velocity}, the player's
    void playKey(int channel, int note, int velocity) override { keysPlayed.push_back({channel, note, velocity}); }
    void injectController(int, int, int) override {}
    core::Result<void> injectMidi(const QString&, const QByteArray&) override { return {}; }
    struct TimedNote
    {
        int channel = 0;
        int note = 0;
        int velocity = 0;
        double quarter = 0.0;
    };
    std::vector<TimedNote> scheduled; // scheduleNote(), in the order asked
    int scheduledClears = 0;
    void scheduleNote(int channel, int note, int velocity, double quarter) override { scheduled.push_back({channel, note, velocity, quarter}); }
    void clearScheduledNotes() override { ++scheduledClears; }
    engine::BeatClock clock{}; // what beatClock() says (running: false, as with no audio)
    [[nodiscard]] engine::BeatClock beatClock() const override { return clock; }
    std::vector<engine::KeyPress> keyPresses; // what takeKeyPresses() hands over next
    std::vector<engine::KeyPress> takeKeyPresses() override { return std::exchange(keyPresses, {}); }
    std::vector<engine::PlayedKey> playedKeys; // what takePlayedKeys() hands over next
    std::vector<engine::PlayedKey> takePlayedKeys() override { return std::exchange(playedKeys, {}); }
    engine::AppKnobs appKnobs{};
    engine::AppKnobValues appKnobValues = [] {
        engine::AppKnobValues none{};
        none.fill(-1);
        return none;
    }();
    void setAppKnobs(const engine::AppKnobs& knobs) override { appKnobs = knobs; }
    engine::AppKnobValues takeAppKnobValues() override
    {
        engine::AppKnobValues taken = appKnobValues;
        appKnobValues.fill(-1);
        return taken;
    }
    std::vector<engine::Notice> poll() override
    {
        std::vector<engine::Notice> out;
        out.swap(pendingNotices);
        return out;
    }
    [[nodiscard]] QString statusText() const override { return QStringLiteral("Spy engine"); }
    core::Result<std::unique_ptr<engine::IPluginEditor>> createEditor(const core::ChannelId& id) override
    {
        editorRequests.push_back(id.value());
        if (editorsWithWindows) return std::unique_ptr<engine::IPluginEditor>(std::make_unique<SpyEditor>(id.value(), openEditors, mostEditors));
        return std::unique_ptr<engine::IPluginEditor>();
    }
    std::vector<QString> editorRequests;
    bool editorsWithWindows = false;     // instruments have windows (SpyEditor), counted:
    std::map<QString, int> openEditors;  // by channel id, now
    std::map<QString, int> mostEditors;  // by channel id, the most at once
    std::vector<std::pair<QString, int>> effectEditorRequests;
    core::Result<std::unique_ptr<engine::IPluginEditor>> createEffectEditor(const core::ChannelId& id, int effect) override
    {
        effectEditorRequests.emplace_back(id.value(), effect);
        return core::fail(core::ErrorCode::InvalidData, QStringLiteral("Spy effects have no window"));
    }
    std::vector<std::pair<QString, int>> midiPluginEditorRequests;
    core::Result<std::unique_ptr<engine::IPluginEditor>> createMidiPluginEditor(const core::ChannelId& id, int index) override
    {
        midiPluginEditorRequests.emplace_back(id.value(), index);
        return core::fail(core::ErrorCode::InvalidData, QStringLiteral("Spy MIDI FX have no window"));
    }
    core::Result<std::unique_ptr<engine::IPluginEditor>> createEditorForPlugin(const QString& pluginId) override
    {
        pluginEditorRequests.push_back(pluginId);
        return std::unique_ptr<engine::IPluginEditor>();
    }
    std::vector<QString> pluginEditorRequests;

    engine::AudioSetup setup{.driver = engine::AudioDriver::System, .device = QStringLiteral("Spy Speakers"),
                             .sampleRate = 48000, .bufferFrames = 256, .inputDevice = {}};
    QStringList midiPresent{QStringLiteral("Spy Keys 0"), QStringLiteral("MIDIIN2 (Spy Keys) 1")};
    engine::MidiSetup midi;
    int midiChanges = 0;
    int setupChanges = 0;
    QString failingDevice; // setAudioSetup fails for this device
    [[nodiscard]] std::vector<engine::AudioOutput> audioOutputs() const override
    {
        return {
            {engine::AudioDriver::System, QStringLiteral("Spy Speakers"), {44100, 48000, 96000}, 48000, true},
            {engine::AudioDriver::System, QStringLiteral("Spy Headphones"), {48000}, 48000, false},
            {engine::AudioDriver::Asio, QStringLiteral("Spy ASIO"), {44100, 48000}, 44100, false},
        };
    }
    [[nodiscard]] engine::AudioSetup audioSetup() const override { return setup; }
    core::Result<void> setAudioSetup(const engine::AudioSetup& wanted) override
    {
        if (!failingDevice.isEmpty() && wanted.device == failingDevice) {
            return core::fail(core::ErrorCode::DeviceUnavailable, failingDevice + QStringLiteral(" cannot open"));
        }
        ++setupChanges;
        setup = wanted;
        if (setup.device.isEmpty()) setup.device = QStringLiteral("Spy Speakers");
        if (setup.sampleRate == 0) setup.sampleRate = 48000;
        return {};
    }
    [[nodiscard]] std::vector<engine::MidiPort> midiInputs() const override
    {
        return engine::resolveMidiInputs(midiPresent, midi);
    }
    [[nodiscard]] engine::MidiSetup midiSetup() const override { return midi; }
    core::Result<void> setMidiSetup(const engine::MidiSetup& chosen) override
    {
        ++midiChanges;
        midi = chosen;
        return {};
    }

    double tempoNow = 120.0;
    std::vector<double> tempoRequests;
    void setTempo(double bpm) override
    {
        tempoRequests.push_back(bpm);
        if (bpm >= 20.0 && bpm <= 400.0) tempoNow = bpm;
    }
    [[nodiscard]] double tempo() const override { return tempoNow; }
    bool click = false;
    double clickVolume = 0.0;
    void setClick(bool on, double volumeDb) override
    {
        click = on;
        clickVolume = volumeDb;
    }
    [[nodiscard]] bool clickOn() const override { return click; }
    bool clickOnlyWhilePlaying_ = false;
    void setClickOnlyWhilePlaying(bool only) override { clickOnlyWhilePlaying_ = only; }
    [[nodiscard]] bool clickOnlyWhilePlaying() const override { return clickOnlyWhilePlaying_; }
    bool practising = false;
    void setPractising(bool playing) override { practising = playing; }
    int clickPair = 0;
    void setClickOutput(int pair) override { clickPair = pair; }
    QString recordingTo; // empty: not recording
    core::Result<void> startRecording(const QString& path) override
    {
        recordingTo = path;
        return {};
    }
    core::Result<double> stopRecording() override
    {
        recordingTo.clear();
        return 12.5;
    }
    [[nodiscard]] bool recording() const override { return !recordingTo.isEmpty(); }
    [[nodiscard]] QString recordingPath() const override { return recordingTo; }
    int outputs = 8; // an 8-output interface
    [[nodiscard]] int outputChannels() const override { return outputs; }
    engine::BackingTrackState track;
    std::vector<QString> trackRequests;
    void setBackingTrack(const QString& path) override
    {
        trackRequests.push_back(path);
        if (path == track.path) return;
        track = engine::BackingTrackState{.path = path, .loading = false, .loaded = !path.isEmpty(), .playing = false,
                                          .position = 0.0, .length = path.isEmpty() ? 0.0 : 60.0};
    }
    std::vector<engine::BackingStemFile> stems;
    void setBackingStems(const std::vector<engine::BackingStemFile>& files) override { stems = files; }
    void playBackingTrack(bool play) override { track.playing = play && track.loaded; }
    void rewindBackingTrack() override { track.position = 0.0; }
    void seekBackingTrack(double seconds) override
    {
        if (track.loaded) track.position = std::clamp(seconds, 0.0, track.length);
    }
    double trackVolume = 0.0;
    void setBackingTrackVolume(double volumeDb) override { trackVolume = volumeDb; }
    [[nodiscard]] engine::BackingTrackState backingTrack() const override { return track; }
    std::vector<engine::SustainPadsSettings> sustainPads; // every setting given, in order
    void setSustainPads(const engine::SustainPadsSettings& settings) override { sustainPads.push_back(settings); }
    [[nodiscard]] engine::LevelReading sustainPadsLevel() override { return {0.3F, 0.1F}; }
    QString sustainPadsInstrument;
    QByteArray sustainPadsState;
    QString sustainPadsRefusal; // not empty: loading an instrument fails with it
    core::Result<void> setSustainPadsInstrument(const QString& pluginId, const QByteArray& state) override
    {
        if (!pluginId.isEmpty() && !sustainPadsRefusal.isEmpty()) return core::fail(core::ErrorCode::InvalidData, sustainPadsRefusal);
        sustainPadsInstrument = pluginId;
        sustainPadsState = state;
        return {};
    }
    [[nodiscard]] core::Result<QByteArray> sustainPadsInstrumentState() const override { return sustainPadsState; }
    core::Result<std::unique_ptr<engine::IPluginEditor>> createSustainPadsEditor() override
    {
        return std::unique_ptr<engine::IPluginEditor>{};
    }
    bool sustainPadsEdited = false; // set: the next takeSustainPadsEdits says so, once
    bool takeSustainPadsEdits() override { return std::exchange(sustainPadsEdited, false); }
    std::vector<core::PluginSlot> sustainPadsEffects;
    void setSustainPadsEffects(const std::vector<core::PluginSlot>& effects) override { sustainPadsEffects = effects; }
    std::vector<QString> storeSustainPadsEffectStates(std::vector<core::PluginSlot>&) override { return {}; }
    bool takeSustainPadsEffectEdits() override { return false; }
    core::Result<std::unique_ptr<engine::IPluginEditor>> createSustainPadsEffectEditor(int) override
    {
        return std::unique_ptr<engine::IPluginEditor>{};
    }
    std::vector<engine::PluginParameter> parameters{{.id = 7, .name = QStringLiteral("Cutoff")},
                                                    {.id = 9, .name = QStringLiteral("Drive")}};
    [[nodiscard]] std::vector<engine::PluginParameter> pluginParameters(const core::ChannelId&, int) const override
    {
        return parameters;
    }
    std::optional<engine::PluginParameter> touched;
    std::optional<engine::PluginParameter> takeTouchedParameter(const core::ChannelId&, int) override
    {
        return std::exchange(touched, std::nullopt);
    }
    std::map<uint32_t, double> parameterValues; // what setPluginParameter set
    [[nodiscard]] double pluginParameterValue(const core::ChannelId&, int, uint32_t parameter) const override
    {
        const auto found = parameterValues.find(parameter);
        return found != parameterValues.end() ? found->second : -1.0;
    }
    core::Result<void> setPluginParameter(const core::ChannelId&, int, uint32_t parameter, double value) override
    {
        parameterValues[parameter] = value;
        return {};
    }
    QString instrumentFilePath; // what setInstrumentFile set
    [[nodiscard]] QString instrumentFile(const core::ChannelId&) const override { return instrumentFilePath; }
    core::Result<void> setInstrumentFile(const core::ChannelId&, const QString& path) override
    {
        instrumentFilePath = path;
        return {};
    }
    std::optional<std::pair<int, int>> movedController;
    std::optional<std::pair<int, int>> takeMovedController() override { return std::exchange(movedController, std::nullopt); }
    [[nodiscard]] std::vector<engine::AudioInputDevice> audioInputDevices() const override
    {
        return {{.driver = engine::AudioDriver::System, .name = QStringLiteral("Spy Mic"), .channels = 2}};
    }
    [[nodiscard]] int audioInputChannels() const override { return setup.inputDevice.isEmpty() ? 0 : 2; }
    [[nodiscard]] QStringList midiOutputs() const override { return {QStringLiteral("Spy Drum Machine")}; }

    // Song sections and the song's transport.
    std::vector<QString> calls; // "patch", "sections", in the order asked
    engine::SongSections sections;
    int sectionsCount = 0;
    std::pair<int, int> timeSignature{4, 4};
    void setTimeSignature(int numerator, int denominator) override { timeSignature = {numerator, denominator}; }
    std::pair<int, bool> songKey{-1, false};
    void setSongKey(int root, bool minor) override { songKey = {root, minor}; }
    bool keyChords = true;
    void setKeyChordsOn(bool on) override { keyChords = on; }
    [[nodiscard]] bool keyChordsOn() const override { return keyChords; }
    void setSongSections(const engine::SongSections& chosen) override
    {
        ++sectionsCount;
        calls.push_back(QStringLiteral("sections"));
        sections = chosen;
    }
    std::optional<std::pair<int, bool>> played; // {from section, count-in}
    void playSong(int fromSection, bool countIn) override
    {
        played = {fromSection, countIn};
        const int section = std::max(fromSection, 0); // (-1: the top)
        position = {.playing = true, .countingIn = countIn, .section = section, .bar = countIn ? 0 : 1,
                    .bars = sections.sections.at(static_cast<std::size_t>(section)).bars, .part = section};
    }
    int stops = 0;
    void stopSong() override
    {
        ++stops;
        position.playing = false;
    }
    std::vector<int> jumps;
    void jumpToSection(int section) override
    {
        jumps.push_back(section);
        position.section = section;
    }
    std::vector<QString> liveControls; // "next", "part 2", "repeat", "hold", "stop", "cancel", in order
    void queueNextPart() override { liveControls.push_back(QStringLiteral("next")); }
    void queuePart(int part) override { liveControls.push_back(QStringLiteral("part %1").arg(part)); }
    void repeatPart() override { liveControls.push_back(QStringLiteral("repeat")); }
    void toggleHoldPart() override
    {
        liveControls.push_back(QStringLiteral("hold"));
        position.hold = !position.hold;
    }
    void toggleStopAtEndOfPart() override { liveControls.push_back(QStringLiteral("stop")); }
    void cancelQueuedParts() override { liveControls.push_back(QStringLiteral("cancel")); }
    engine::SongPosition position;
    [[nodiscard]] engine::SongPosition songPosition() const override { return position; }

    // Loops: what was asked, and what the test says there is.
    std::vector<std::pair<core::ChannelId, engine::LoopCommand>> loopCommands;
    void loopCommand(const core::ChannelId& channel, engine::LoopCommand command) override
    {
        loopCommands.emplace_back(channel, command);
    }
    std::optional<bool> loopSync;
    void setLoopSync(bool sync) override { loopSync = sync; }
    int loopBars = -1;
    void setLoopBars(int bars) override { loopBars = bars; }
    std::optional<bool> tempoFromLoop;
    void setTempoFromFirstLoop(bool take) override { tempoFromLoop = take; }
    int loopStops = 0;
    void stopAllLoops() override { ++loopStops; }
    int loopClears = 0;
    void clearAllLoops() override { ++loopClears; }
    std::vector<engine::ChannelLoop> channelLoops;
    [[nodiscard]] std::vector<engine::ChannelLoop> loops() const override { return channelLoops; }
    engine::LoopTriggers loopButtons{};
    engine::SelectorKnob selector;
    int loopControlsSet = 0;
    void setLoopControls(const engine::LoopTriggers& buttons, const engine::SelectorKnob& knob) override
    {
        ++loopControlsSet;
        loopButtons = buttons;
        selector = knob;
    }
    std::vector<engine::LoopAction> pendingLoopActions;
    std::vector<engine::LoopAction> takeLoopActions() override { return std::exchange(pendingLoopActions, {}); }
    engine::SelectorMove selectorMove;
    engine::SelectorMove takeSelectorMove() override { return std::exchange(selectorMove, engine::SelectorMove{}); }
    engine::PanelTriggers panelTriggers;
    std::vector<engine::PanelPress> pendingPanelPresses;
    void setPanelControls(const engine::PanelTriggers& panel) override { panelTriggers = panel; }
    std::vector<engine::PanelPress> takePanelPresses() override { return std::exchange(pendingPanelPresses, {}); }
    std::vector<std::array<int, 3>> controllerMoves; // taken one per call, first first
    std::optional<std::array<int, 3>> takeControllerMove() override
    {
        if (controllerMoves.empty()) return std::nullopt;
        const auto move = controllerMoves.front();
        controllerMoves.erase(controllerMoves.begin());
        return move;
    }
};

} // namespace gigchain::test
