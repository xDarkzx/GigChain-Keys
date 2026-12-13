#include "SettingsController.h"

#include "DocumentController.h"
#include "KeyboardTeaching.h"
#include "Language.h"

#include "gigchain/core/Limits.h"
#include "gigchain/engine/IEngine.h"
#include "gigchain/platform/Audio.h"
#include "gigchain/platform/PluginFolders.h"

#include <QCoreApplication>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QLocale>
#include <QLoggingCategory>
#include <QPointer>
#include <QSettings>
#include <QVariantMap>

#include <algorithm>
#include <array>
#include <iterator>
#include <cmath>
#include <utility>

Q_DECLARE_LOGGING_CATEGORY(lcUi)

using namespace Qt::StringLiterals;

namespace gigchain::ui {
namespace {

const QString kDriverKey = u"audio/driver"_s;
const QString kDeviceKey = u"audio/device"_s;
const QString kRateKey = u"audio/sampleRate"_s;
const QString kBufferKey = u"audio/bufferFrames"_s;
const QString kMidiConfiguredKey = u"midi/configured"_s;
const QString kMidiEnabledKey = u"midi/enabled"_s;
const QString kMidiControlsOnlyKey = u"midi/controlsOnly"_s; // inputs for their buttons and knobs only
const QString kMidiOffKey = u"midi/off"_s;                   // inputs switched off
const QString kMidiChannelsKey = u"midi/channels"_s;
const QString kMidiVelocityKey = u"midi/velocity"_s; // per input: its VelocityCurve (Normal: not saved)
// Keyboards taught ("Learn this keyboard"): per keyboard, "from:to" packed triggers in hex.
const QString kMidiKeyboardsKey = u"midi/keyboards"_s;

QVariantMap rigsToSettings(const std::map<QString, engine::KeyboardRig>& rigs)
{
    QVariantMap saved;
    for (const auto& [keyboard, rig] : rigs) {
        QStringList entries;
        for (const engine::RigEntry& e : rig) entries << u"%1:%2"_s.arg(e.from.pack(), 0, 16).arg(e.to.pack(), 0, 16);
        if (!entries.isEmpty()) saved.insert(keyboard, entries);
    }
    return saved;
}

std::map<QString, engine::KeyboardRig> rigsFromSettings(const QVariantMap& saved)
{
    std::map<QString, engine::KeyboardRig> rigs;
    for (auto it = saved.begin(); it != saved.end(); ++it) {
        engine::KeyboardRig rig;
        for (const QString& entry : it.value().toStringList()) {
            const QStringList two = entry.split(u':');
            bool fromOk = false;
            bool toOk = false;
            const auto from = engine::MidiTrigger::unpack(two.value(0).toUInt(&fromOk, 16));
            const auto to = engine::MidiTrigger::unpack(two.value(1).toUInt(&toOk, 16));
            if (two.size() != 2 || !fromOk || !toOk || !from.isSet() || !to.isSet()) {
                qCWarning(lcUi).noquote() << "Ignored a taught control of" << it.key() << "that could not be read:" << entry;
                continue;
            }
            rig.push_back(engine::RigEntry{.from = from, .to = to});
        }
        if (!rig.empty()) rigs[it.key()] = std::move(rig);
    }
    return rigs;
}
const QString kControlsKey = u"midi/controls"_s; // one packed trigger per action
const QString kInputDeviceKey = u"audio/inputDevice"_s;
const QString kClockOutputKey = u"midi/clockOutput"_s;
const QString kFollowClockKey = u"midi/followClock"_s;
const QString kTransportButtonsKey = u"midi/transportButtons"_s;
const QString kSustainDoubleTapKey = u"midi/sustainDoubleTap"_s;
// 2: MIDI port names without RtMidi's place number (see engine::portNames).
const QString kMidiNamesKey = u"midi/names"_s;
constexpr int kMidiNames = 2;
const QString kLimiterKey = u"master/limiter"_s;
const QString kClickOutputKey = u"audio/clickOutput"_s;

int savedClickOutput(const QSettings& settings)
{
    return std::clamp(settings.value(kClickOutputKey, 0).toInt(), 0, core::limits::kMaxOutputPair);
}
const QString kChartSizeKey = u"perform/chartTextSize"_s;
// The main area's tab last used, opened on at the next start (0 the chart, 1 the instrument; #115).
const QString kMainTabKey = u"session/mainTab"_s;
constexpr double kDefaultChartSize = 1.7;
constexpr double kSmallestChartSize = 1.0;
constexpr double kLargestChartSize = 3.0;
const QString kLimiterCeilingKey = u"master/limiterCeilingDb"_s;
constexpr double kDefaultCeilingDb = -1.0;
// General: the app's own instruments' A4, and the whole rig's transpose.
// (The group is General, capital G: in an INI file, Linux's, general/… is
// written [%General] and never read back; moveGeneralSettings, #114.)
const QString kTuningKey = u"General/tuningHz"_s;
constexpr double kDefaultTuningHz = 440.0;
constexpr double kLowestTuningHz = 415.3;  // 100 cents under 440
constexpr double kHighestTuningHz = 466.2; // 100 cents over
const QString kGlobalTransposeKey = u"General/transpose"_s;
// Opening the last setlist: straight into Perform (MainStage's "Open Most Recent Concert in Perform Mode").
const QString kStartInPerformKey = u"General/startInPerform"_s;
// General: at a patch change, the old patch stops at once instead of ringing out.
const QString kSilencePreviousKey = u"General/silencePreviousPatch"_s;
// MIDI: middle C named C3 instead of C4 (display only).
const QString kMiddleCKey = u"midi/middleCOctave"_s;
// Audio: dropouts told to the player (MainStage's overload message), not only logged.
const QString kDropoutWarningsKey = u"audio/dropoutWarnings"_s;
// Audio: the screen kept on while the sound runs (#92: a MIDI keyboard is no activity to the system).
const QString kKeepScreenOnKey = u"audio/keepScreenOn"_s;
// General: AI control's MCP server (off unless the player ticks it).
const QString kMcpServerKey = u"AiControl/enabled"_s;
// Autosave every N minutes (0: never); the choices offered.
const QString kAutosaveKey = u"General/autosaveMinutes"_s;
constexpr int kDefaultAutosave = 5;
constexpr std::array kAutosaveChoices{0, 1, 2, 5, 10, 15};

int savedAutosave(const QSettings& settings)
{
    const int minutes = settings.value(kAutosaveKey, kDefaultAutosave).toInt();
    return std::ranges::find(kAutosaveChoices, minutes) != kAutosaveChoices.end() ? minutes : kDefaultAutosave;
}

double savedTuning(const QSettings& settings)
{
    bool ok = false;
    const double hz = settings.value(kTuningKey, kDefaultTuningHz).toDouble(&ok);
    return ok && std::isfinite(hz) ? std::clamp(hz, kLowestTuningHz, kHighestTuningHz) : kDefaultTuningHz;
}

int savedTranspose(const QSettings& settings)
{
    return std::clamp(settings.value(kGlobalTransposeKey, 0).toInt(), -engine::kMaxGlobalTranspose, engine::kMaxGlobalTranspose);
}

// The user's own plugin folders (Settings > Plugins), as chosen ("/" separators).
const QString kPluginFoldersKey = u"plugins/folders"_s;

QStringList savedPluginFolders(const QSettings& settings)
{
    return settings.value(kPluginFoldersKey).toStringList();
}

// The same folder, as this system names files (on Windows whatever the case).
bool sameFolder(const QString& a, const QString& b)
{
    return QString::compare(QDir::cleanPath(a), QDir::cleanPath(b), platform::fileNameCase()) == 0;
}

engine::ControlTriggers savedControls(QSettings& settings)
{
    engine::ControlTriggers triggers{};
    const QVariantList saved = settings.value(kControlsKey).toList();
    for (qsizetype i = 0; i < saved.size() && i < engine::kControlActionCount; ++i) {
        triggers.at(static_cast<std::size_t>(i)) = engine::MidiTrigger::unpack(saved.at(i).toUInt());
    }
    return triggers;
}

double savedCeiling(const QSettings& settings)
{
    bool ok = false;
    const double ceiling = settings.value(kLimiterCeilingKey, kDefaultCeilingDb).toDouble(&ok);
    return ok && std::isfinite(ceiling) ? std::clamp(ceiling, -24.0, 0.0) : kDefaultCeilingDb;
}

constexpr unsigned int kDefaultBuffer = 256;

// The saved names of the drivers ("system" first: an unknown name is system audio).
constexpr std::array kDriverNames{std::pair{engine::AudioDriver::System, "system"}, std::pair{engine::AudioDriver::Asio, "asio"},
                                  std::pair{engine::AudioDriver::Jack, "jack"}, std::pair{engine::AudioDriver::Alsa, "alsa"}};

QString driverName(engine::AudioDriver driver)
{
    const auto found = std::ranges::find(kDriverNames, driver, &std::pair<engine::AudioDriver, const char*>::first);
    return QString::fromLatin1(found != kDriverNames.end() ? found->second : "system");
}

engine::AudioDriver driverNamed(const QString& name)
{
    const auto found = std::ranges::find_if(kDriverNames, [&name](const auto& entry) { return name == QLatin1StringView(entry.second); });
    return found != kDriverNames.end() ? found->first : engine::AudioDriver::System;
}

// How the driver box names each one.
QString driverTitle(engine::AudioDriver driver)
{
    switch (driver) {
    case engine::AudioDriver::System: return platform::systemAudioName();
    case engine::AudioDriver::Asio: return u"ASIO"_s;
    case engine::AudioDriver::Jack: return u"JACK"_s;
    case engine::AudioDriver::Alsa: return u"ALSA"_s;
    }
    return platform::systemAudioName();
}

} // namespace

SettingsController::SettingsController(engine::IEngine& engine, DocumentController& document, QSettings& settings,
                                       QObject* parent)
    : QObject(parent), m_engine(engine), m_document(document), m_settings(settings),
      m_language(settings.value(Language::kSettingKey).toString()), m_languageAtStart(m_language)
{
    // Pedals and pads work from the first song.
    m_engine.setControlTriggers(savedControls(m_settings));
    // The limiter protects the sound desk from the first note.
    m_engine.setOutputLimiter(m_settings.value(kLimiterKey, true).toBool(), savedCeiling(m_settings));
    m_engine.setClickOutput(savedClickOutput(m_settings));
    // In tune, and in the key, from the first note.
    m_engine.setTuning(savedTuning(m_settings));
    m_engine.setGlobalTranspose(savedTranspose(m_settings));
    m_document.setAutosaveMinutes(savedAutosave(m_settings));
    m_engine.setDropoutWarnings(m_settings.value(kDropoutWarningsKey, true).toBool());
    m_engine.setSilencePreviousPatch(m_settings.value(kSilencePreviousKey, false).toBool());
}

engine::RealEngineOptions SettingsController::engineOptions(QSettings& settings)
{
    engine::RealEngineOptions options;
    options.audio.driver = driverNamed(settings.value(kDriverKey).toString());
    options.audio.device = settings.value(kDeviceKey).toString();
    options.audio.sampleRate = settings.value(kRateKey, 0).toUInt();
    options.audio.bufferFrames = settings.value(kBufferKey, kDefaultBuffer).toUInt();
    if (options.audio.bufferFrames == 0) options.audio.bufferFrames = kDefaultBuffer;
    options.audio.inputDevice = settings.value(kInputDeviceKey).toString();
    options.midi.clockOutput = settings.value(kClockOutputKey).toString();
    options.midi.followClock = settings.value(kFollowClockKey, false).toBool();
    options.midi.transportButtons = settings.value(kTransportButtonsKey, true).toBool();
    options.midi.sustainDoubleTap = settings.value(kSustainDoubleTapKey, false).toBool();
    options.midi.configured = settings.value(kMidiConfiguredKey, false).toBool();
    options.midi.enabled = settings.value(kMidiEnabledKey).toStringList();
    options.midi.controls = settings.value(kMidiControlsOnlyKey).toStringList();
    options.midi.off = settings.value(kMidiOffKey).toStringList();
    const QVariantMap channels = settings.value(kMidiChannelsKey).toMap();
    for (auto it = channels.begin(); it != channels.end(); ++it) options.midi.channels[it.key()] = it.value().toInt();
    const QVariantMap velocity = settings.value(kMidiVelocityKey).toMap();
    for (auto it = velocity.begin(); it != velocity.end(); ++it) {
        const int curve = it.value().toInt();
        if (curve > 0 && curve < engine::kVelocityCurveCount) options.midi.velocity[it.key()] = static_cast<engine::VelocityCurve>(curve);
    }
    options.midi.rigs = rigsFromSettings(settings.value(kMidiKeyboardsKey).toMap());
    options.userPluginFolders = savedPluginFolders(settings);
    if (settings.value(kMidiNamesKey, 1).toInt() < kMidiNames) {
        // Saved with the place numbers: converted once, and saved converted.
        options.midi = engine::withoutPortPlaces(std::move(options.midi));
        saveMidi(settings, options.midi);
    }
    return options;
}

void SettingsController::saveMidi(QSettings& settings, const engine::MidiSetup& midi)
{
    settings.setValue(kMidiConfiguredKey, midi.configured);
    QVariantMap channels;
    for (const auto& [name, channel] : midi.channels) channels.insert(name, channel);
    settings.setValue(kMidiEnabledKey, midi.enabled);
    settings.setValue(kMidiControlsOnlyKey, midi.controls);
    settings.setValue(kMidiOffKey, midi.off);
    settings.setValue(kMidiChannelsKey, channels);
    QVariantMap velocity;
    for (const auto& [name, curve] : midi.velocity) {
        if (curve != engine::VelocityCurve::Normal) velocity.insert(name, static_cast<int>(curve));
    }
    settings.setValue(kMidiVelocityKey, velocity);
    settings.setValue(kMidiKeyboardsKey, rigsToSettings(midi.rigs));
    settings.setValue(kClockOutputKey, midi.clockOutput);
    settings.setValue(kFollowClockKey, midi.followClock);
    settings.setValue(kTransportButtonsKey, midi.transportButtons);
    settings.setValue(kSustainDoubleTapKey, midi.sustainDoubleTap);
    settings.setValue(kMidiNamesKey, kMidiNames);
}

void SettingsController::load()
{
    m_outputs = m_engine.audioOutputs();
    m_loaded = m_engine.audioSetup();
    showChosenJackBuffer();
    m_pending = m_loaded;
    m_midi = m_engine.midiInputs();
    m_midiTouched = false;
    m_running = m_engine.statusText();
    m_error.clear();
    m_reopenLast = m_settings.value(DocumentController::reopenLastSetlistKey(), false).toBool();
    m_startInPerform = m_settings.value(kStartInPerformKey, false).toBool();
    m_resumePlace = m_settings.value(DocumentController::resumePlaceKey(), true).toBool();
    m_language = m_settings.value(Language::kSettingKey).toString();
    m_tuningHz = savedTuning(m_settings);
    m_globalTranspose = m_engine.globalTranspose();
    m_autosaveMinutes = savedAutosave(m_settings);
    m_dropoutWarnings = m_settings.value(kDropoutWarningsKey, true).toBool();
    m_keepScreenOn = keepScreenOn(m_settings);
    m_mcpServer = mcpServer(m_settings);
    m_silencePrevious = m_settings.value(kSilencePreviousKey, false).toBool();
    m_limiterOn = m_settings.value(kLimiterKey, true).toBool();
    m_limiterCeilingDb = savedCeiling(m_settings);
    m_clickOutput = savedClickOutput(m_settings);
    m_controls = savedControls(m_settings);
    m_learning = -1;
    m_inputs = m_engine.audioInputDevices();
    m_midiOutputs = m_engine.midiOutputs();
    m_clockOutput = m_engine.midiSetup().clockOutput;
    m_followClock = m_engine.midiSetup().followClock;
    m_transportButtons = m_engine.midiSetup().transportButtons;
    m_sustainDoubleTap = m_engine.midiSetup().sustainDoubleTap;
    keepRateValid();
    emit changed();
}

void SettingsController::setInputDevice(const QString& name)
{
    if (name == m_pending.inputDevice || (!name.isEmpty() && !inputDevices().contains(name))) return;
    m_pending.inputDevice = name;
    emit changed();
}

QStringList SettingsController::inputDevices() const
{
    QStringList names;
    for (const auto& input : m_inputs) {
        if (input.driver == m_pending.driver) names << input.name;
    }
    return names;
}

void SettingsController::setClockOutput(const QString& name)
{
    if (name == m_clockOutput || (!name.isEmpty() && !m_midiOutputs.contains(name))) return;
    m_clockOutput = name;
    m_midiTouched = true;
    emit changed();
}

void SettingsController::setFollowClock(bool follow)
{
    if (follow == m_followClock) return;
    m_followClock = follow;
    m_midiTouched = true;
    emit changed();
}

void SettingsController::setTransportButtons(bool on)
{
    if (on == m_transportButtons) return;
    m_transportButtons = on;
    m_midiTouched = true;
    emit changed();
}

void SettingsController::setSustainDoubleTap(bool on)
{
    if (on == m_sustainDoubleTap) return;
    m_sustainDoubleTap = on;
    m_midiTouched = true;
    emit changed();
}

QStringList SettingsController::outputChoices() const
{
    QStringList choices{tr("Main mix (1-2)")};
    const int pairs = std::min(m_engine.outputChannels() / 2 - 1, core::limits::kMaxOutputPair);
    for (int pair = 1; pair <= pairs; ++pair) choices << tr("Outputs %1-%2").arg((2 * pair) + 1).arg((2 * pair) + 2);
    // A choice saved with a bigger interface stays listed (it plays in the mix until that one is back).
    for (int pair = pairs + 1; pair <= m_clickOutput; ++pair) {
        choices << tr("Outputs %1-%2 (not on this interface)").arg((2 * pair) + 1).arg((2 * pair) + 2);
    }
    return choices;
}

void SettingsController::setClickOutput(int pair)
{
    const int clamped = std::clamp(pair, 0, core::limits::kMaxOutputPair);
    if (m_clickOutput == clamped) return;
    m_clickOutput = clamped;
    emit changed();
}

void SettingsController::setLimiterEnabled(bool on)
{
    if (m_limiterOn == on) return;
    m_limiterOn = on;
    emit changed();
}

void SettingsController::setLimiterCeilingDb(double ceilingDb)
{
    if (!std::isfinite(ceilingDb)) return;
    const double clamped = std::clamp(ceilingDb, -24.0, 0.0);
    if (m_limiterCeilingDb == clamped) return;
    m_limiterCeilingDb = clamped;
    emit changed();
}

QVariantList SettingsController::controls() const
{
    QVariantList list;
    for (int i = 0; i < engine::kControlActionCount; ++i) {
        const engine::MidiTrigger& trigger = m_controls.at(static_cast<std::size_t>(i));
        list << QVariantMap{{u"action"_s, i},
                            {u"label"_s, controlActionLabel(i)},
                            {u"trigger"_s, trigger.isSet() ? trigger.describe() : QString()}};
    }
    return list;
}

void SettingsController::learnControl(int action)
{
    if (action < 0 || action >= engine::kControlActionCount) {
        qCWarning(lcUi) << "Ignored: no control action" << action;
        return;
    }
    (void)m_engine.takeLearnedTrigger(); // only a press from now on counts
    m_learning = action;
    emit changed();
}

void SettingsController::clearControl(int action)
{
    if (action < 0 || action >= engine::kControlActionCount) {
        qCWarning(lcUi) << "Ignored: no control action" << action;
        return;
    }
    m_controls.at(static_cast<std::size_t>(action)) = {};
    if (m_learning == action) m_learning = -1;
    m_controlsTouched = true;
    emit changed();
}

void SettingsController::pollLearning()
{
    // The interface changed (unplugged, recovered, another one): its output choices with it.
    if (const int outputs = m_engine.outputChannels(); outputs != m_outputsSeen) {
        m_outputsSeen = outputs;
        emit changed();
    }
    if (m_teaching) {
        // A button, pad or pedal pressed, or a knob or fader moved: it stands for the control asked.
        engine::MidiTrigger moved = m_engine.takeLearnedTrigger();
        if (const auto knob = m_engine.takeControllerMove(); knob && !moved.isSet()) {
            moved = engine::MidiTrigger{.kind = engine::MidiTrigger::ControlChange,
                                        .channel = static_cast<uint8_t>(knob->at(0) - 1),
                                        .number = static_cast<uint8_t>(knob->at(1))};
        }
        const QString asked = m_teaching->current() != nullptr ? m_teaching->current()->label : QString();
        if (m_teaching->take(moved)) {
            qCInfo(lcUi).noquote() << "Taught" << moved.describe() << "for" << asked;
            emit changed();
        }
        return;
    }
    if (m_learning < 0) return;
    const engine::MidiTrigger pressed = m_engine.takeLearnedTrigger();
    if (!pressed.isSet()) return;
    // One control, one action: taken from any other action that had it.
    std::ranges::replace(m_controls, pressed, engine::MidiTrigger{});
    m_controls.at(static_cast<std::size_t>(m_learning)) = pressed;
    qCInfo(lcUi).noquote() << "Learned" << pressed.describe() << "for control" << m_learning;
    m_learning = -1;
    m_controlsTouched = true;
    emit changed();
}

QVariantList SettingsController::blockedPlugins() const
{
    QVariantList list;
    for (const QString& path : m_engine.blockedPlugins()) {
        list << QVariantMap{{u"path"_s, path}, {u"name"_s, QFileInfo(path).completeBaseName()}};
    }
    return list;
}

void SettingsController::unblockPlugin(const QString& path)
{
    m_engine.unblockPlugin(path);
    emit pluginSwitchedBackOn(path); // (Sustain Pads take their saved instrument again)
    emit changed();
}

QVariantList SettingsController::pluginFolders() const
{
    const QStringList own = savedPluginFolders(m_settings);
    const QStringList used = m_engine.pluginFolders();
    QVariantList list;
    for (const QString& folder : used) {
        if (std::ranges::any_of(own, [&folder](const QString& o) { return sameFolder(o, folder); })) continue;
        list << QVariantMap{{u"path"_s, QDir::toNativeSeparators(folder)}, {u"own"_s, false}, {u"found"_s, true}};
    }
    for (const QString& folder : own) {
        const bool found = std::ranges::any_of(used, [&folder](const QString& u) { return sameFolder(u, folder); });
        list << QVariantMap{{u"path"_s, QDir::toNativeSeparators(folder)}, {u"own"_s, true}, {u"found"_s, found}};
    }
    return list;
}

int SettingsController::pluginCount() const
{
    const auto plugins = m_engine.availablePlugins();
    return static_cast<int>(std::ranges::count_if(plugins, [](const engine::PluginInfo& p) {
        return p.format != engine::PluginFormat::Builtin;
    }));
}

QString SettingsController::addPluginFolder(const QUrl& folder)
{
    const QString path = QDir::cleanPath(folder.isLocalFile() ? folder.toLocalFile() : folder.toString());
    QString problem;
    if (path.isEmpty() || !QFileInfo(path).isDir()) {
        problem = tr("%1 is not a folder").arg(QDir::toNativeSeparators(path));
    } else if (QDir(path).isRoot()) {
        problem = tr("Choose the folder your plugins are in, not a whole drive");
    } else if (std::ranges::any_of(m_engine.pluginFolders() + savedPluginFolders(m_settings),
                                   [&path](const QString& f) { return sameFolder(f, path); })) {
        problem = tr("%1 is already in the list").arg(QDir::toNativeSeparators(path));
    }
    if (!problem.isEmpty()) {
        qCWarning(lcUi).noquote() << "Plugin folder not added:" << problem;
        return problem;
    }
    m_settings.setValue(kPluginFoldersKey, savedPluginFolders(m_settings) << path);
    qCInfo(lcUi).noquote() << "Plugin folder added:" << QDir::toNativeSeparators(path);
    rescanPlugins();
    return keptOrWhyNot();
}

QString SettingsController::keptOrWhyNot()
{
    // Taken at once (not on OK): saved at once, and a failure said.
    m_settings.sync();
    if (m_settings.status() == QSettings::NoError) return {};
    const QString problem = tr("The plugin folders could not be saved (%1): they apply until %2 closes")
                                .arg(m_settings.fileName(), QCoreApplication::applicationName());
    qCWarning(lcUi).noquote() << problem;
    m_error = problem;
    emit changed();
    return problem;
}

void SettingsController::removePluginFolder(const QString& path)
{
    QStringList own = savedPluginFolders(m_settings);
    const auto removed = own.removeIf([&path](const QString& f) { return sameFolder(f, QDir::fromNativeSeparators(path)); });
    if (removed == 0) return;
    if (own.isEmpty()) m_settings.remove(kPluginFoldersKey);
    else m_settings.setValue(kPluginFoldersKey, own);
    qCInfo(lcUi).noquote() << "Plugin folder removed:" << path;
    rescanPlugins();
    (void)keptOrWhyNot(); // (a failure is shown in the window's error line)
}

void SettingsController::rescanPlugins()
{
    m_engine.rescanPlugins(savedPluginFolders(m_settings));
    emit pluginsChanged();
    emit changed(); // (plugins switched off after a crash may have changed)
}

QVariantList SettingsController::limiterCeilings()
{
    return {-0.1, -0.3, -0.5, -1.0, -2.0, -3.0, -6.0};
}

int SettingsController::middleCOctave() const
{
    return m_settings.value(kMiddleCKey, 4).toInt() == 3 ? 3 : 4;
}

void SettingsController::setMiddleCOctave(int octave)
{
    if ((octave != 3 && octave != 4) || octave == middleCOctave()) return;
    if (octave == 4) {
        m_settings.remove(kMiddleCKey);
    } else {
        m_settings.setValue(kMiddleCKey, octave);
    }
    emit middleCChanged();
}

void SettingsController::setSilencePreviousPatch(bool silence)
{
    if (m_silencePrevious == silence) return;
    m_silencePrevious = silence;
    emit changed();
}

void SettingsController::setDropoutWarnings(bool on)
{
    if (m_dropoutWarnings == on) return;
    m_dropoutWarnings = on;
    emit changed();
}

void SettingsController::setKeepScreenOn(bool on)
{
    if (m_keepScreenOn == on) return;
    m_keepScreenOn = on;
    emit changed();
}

bool SettingsController::keepScreenOn(const QSettings& settings)
{
    return settings.value(kKeepScreenOnKey, true).toBool();
}

void SettingsController::setMcpServer(bool on)
{
    if (m_mcpServer == on) return;
    m_mcpServer = on;
    emit changed();
}

bool SettingsController::mcpServer(const QSettings& settings)
{
    return settings.value(kMcpServerKey, false).toBool();
}

void SettingsController::switchMcpServerOff()
{
    m_settings.setValue(kMcpServerKey, false);
    setMcpServer(false);
}

void SettingsController::setAutosaveMinutes(int minutes)
{
    if (std::ranges::find(kAutosaveChoices, minutes) == kAutosaveChoices.end() || minutes == m_autosaveMinutes) return;
    m_autosaveMinutes = minutes;
    emit changed();
}

QVariantList SettingsController::autosaveChoices()
{
    QVariantList list;
    for (const int minutes : kAutosaveChoices) list << minutes;
    return list;
}

void SettingsController::openBackupFolder()
{
    const QString folder = DocumentController::backupFolder();
    if (!QDir().mkpath(folder) || !QDesktopServices::openUrl(QUrl::fromLocalFile(folder))) {
        m_error = tr("Could not open the backup folder %1").arg(QDir::toNativeSeparators(folder));
        qCWarning(lcUi).noquote() << m_error;
        emit changed();
    }
}

bool SettingsController::startInPerform(const QSettings& settings)
{
    return settings.value(kStartInPerformKey, false).toBool();
}

void SettingsController::setStartInPerformMode(bool perform)
{
    if (m_startInPerform == perform) return;
    m_startInPerform = perform;
    emit changed();
}

void SettingsController::setResumePlace(bool resume)
{
    if (m_resumePlace == resume) return;
    m_resumePlace = resume;
    emit changed();
}

void SettingsController::setLanguage(const QString& code)
{
    const bool known = code.isEmpty() || code == u"en"_s
                       || std::ranges::any_of(Language::available(), [&code](const Language::Info& l) { return l.code == code; });
    if (!known || code == m_language) return;
    m_language = code;
    emit changed();
}

QVariantList SettingsController::languages()
{
    // The computer's first, then English, then each language named in itself.
    QVariantList list{QVariantMap{{u"code"_s, QString()}, {u"name"_s, tr("The computer's language")}},
                      QVariantMap{{u"code"_s, u"en"_s}, {u"name"_s, u"English"_s}}};
    for (const Language::Info& l : Language::available()) list << QVariantMap{{u"code"_s, l.code}, {u"name"_s, l.name}};
    return list;
}

bool SettingsController::languageNeedsRestart() const
{
    const QStringList computer = QLocale().uiLanguages();
    return Language::resolve(m_language, computer) != Language::resolve(m_languageAtStart, computer);
}

void SettingsController::setTuningHz(double hz)
{
    const double clamped = std::isfinite(hz) ? std::clamp(std::round(hz * 10.0) / 10.0, kLowestTuningHz, kHighestTuningHz)
                                             : kDefaultTuningHz;
    if (clamped == m_tuningHz) return;
    m_tuningHz = clamped;
    emit changed();
}

void SettingsController::setGlobalTranspose(int semitones)
{
    const int clamped = std::clamp(semitones, -engine::kMaxGlobalTranspose, engine::kMaxGlobalTranspose);
    // Live, not on OK: it is also changed from the toolbar mid-song.
    m_engine.setGlobalTranspose(clamped);
    if (clamped == 0) m_settings.remove(kGlobalTransposeKey);
    else m_settings.setValue(kGlobalTransposeKey, clamped);
    if (clamped == m_globalTranspose) return;
    m_globalTranspose = clamped;
    emit changed();
    emit globalTransposeChanged();
}

void SettingsController::setReopenLastSetlist(bool reopen)
{
    if (m_reopenLast == reopen) return;
    m_reopenLast = reopen;
    emit changed();
}

QString SettingsController::driver() const
{
    return driverName(m_pending.driver);
}

void SettingsController::setDriver(const QString& name)
{
    const auto wanted = driverNamed(name);
    if (wanted == m_pending.driver) return;
    m_pending.driver = wanted;
    if (!inputDevices().contains(m_pending.inputDevice)) m_pending.inputDevice.clear(); // inputs share the driver
    const QStringList names = devices();
    m_pending.device = names.isEmpty() ? QString() : names.first();
    if (wanted == engine::AudioDriver::System) {
        for (const auto& output : m_outputs) {
            if (output.driver == wanted && output.isDefault) m_pending.device = output.name;
        }
    }
    keepRateValid();
    emit changed();
}

void SettingsController::setDevice(const QString& name)
{
    if (name == m_pending.device || !devices().contains(name)) return;
    m_pending.device = name;
    keepRateValid();
    emit changed();
}

QStringList SettingsController::devices() const
{
    QStringList names;
    for (const auto& output : m_outputs) {
        if (output.driver == m_pending.driver) names << output.name;
    }
    return names;
}

bool SettingsController::asioAvailable() const
{
    return std::ranges::any_of(m_outputs, [](const engine::AudioOutput& o) { return o.driver == engine::AudioDriver::Asio; });
}

QVariantList SettingsController::drivers() const
{
    // System audio always; the others when the engine found a device on them.
    QVariantList list;
    for (const auto& [kind, id] : kDriverNames) {
        const bool found = std::ranges::any_of(m_outputs, [kind](const engine::AudioOutput& o) { return o.driver == kind; });
        if (kind != engine::AudioDriver::System && !found) continue;
        list << QVariantMap{{u"id"_s, QString::fromLatin1(id)}, {u"name"_s, driverTitle(kind)}};
    }
    return list;
}

const engine::AudioOutput* SettingsController::chosenOutput() const
{
    const auto found = std::ranges::find_if(m_outputs, [this](const engine::AudioOutput& output) {
        return output.driver == m_pending.driver && output.name == m_pending.device;
    });
    return found == m_outputs.end() ? nullptr : &*found;
}

void SettingsController::keepRateValid()
{
    const engine::AudioOutput* output = chosenOutput();
    if (output == nullptr || output->sampleRates.empty()) return;
    const auto& rates = output->sampleRates;
    if (std::ranges::find(rates, m_pending.sampleRate) != rates.end()) return;
    // The device's own rate if offered, else the nearest to 48 kHz.
    if (std::ranges::find(rates, output->preferredSampleRate) != rates.end()) {
        m_pending.sampleRate = output->preferredSampleRate;
        return;
    }
    m_pending.sampleRate = *std::ranges::min_element(rates, [](unsigned int a, unsigned int b) {
        return std::abs(static_cast<int>(a) - 48000) < std::abs(static_cast<int>(b) - 48000);
    });
}

void SettingsController::setSampleRate(int rate)
{
    if (rate <= 0 || std::cmp_equal(rate, m_pending.sampleRate)) return;
    if (!sampleRates().contains(QVariant(rate))) return;
    m_pending.sampleRate = static_cast<unsigned int>(rate);
    emit changed();
}

QVariantList SettingsController::sampleRates() const
{
    QVariantList rates;
    if (const engine::AudioOutput* output = chosenOutput()) {
        for (const unsigned int rate : output->sampleRates) rates << static_cast<int>(rate);
    }
    return rates;
}

void SettingsController::setBufferFrames(int frames)
{
    if (frames <= 0 || std::cmp_equal(frames, m_pending.bufferFrames)) return;
    if (!bufferSizes().contains(QVariant(frames))) return;
    m_pending.bufferFrames = static_cast<unsigned int>(frames);
    emit changed();
}

QVariantList SettingsController::bufferSizes()
{
    return {32, 64, 128, 256, 512, 1024, 2048};
}

double SettingsController::latencyMs() const
{
    return m_pending.sampleRate > 0 ? 1000.0 * m_pending.bufferFrames / m_pending.sampleRate : 0.0;
}

void SettingsController::showChosenJackBuffer()
{
    m_serverFrames = 0;
    if (m_loaded.driver != engine::AudioDriver::Jack) return;
    m_serverFrames = m_loaded.bufferFrames;
    const auto chosen = m_settings.value(kBufferKey, kDefaultBuffer).toInt();
    if (bufferSizes().contains(QVariant(chosen))) m_loaded.bufferFrames = static_cast<unsigned int>(chosen);
}

QString SettingsController::bufferNote() const
{
    if (m_pending.driver != engine::AudioDriver::Jack) return {};
    QString general = tr("With JACK the audio server sets the buffer size: Apply asks it for the size chosen here, and "
                         "the sound comes back a moment later at it. The whole audio server changes size, so other "
                         "programs playing through it follow too.");
    if (m_serverFrames == 0 || m_loaded.sampleRate == 0) return general;
    return tr("JACK runs at %1 samples now (%2 ms).").arg(m_serverFrames).arg(1000.0 * m_serverFrames / m_loaded.sampleRate, 0, 'f', 1)
           + u" "_s + general;
}

QVariantList SettingsController::midiInputs() const
{
    QVariantList list;
    for (const auto& port : m_midi) {
        list << QVariantMap{{u"name"_s, port.name},
                            {u"enabled"_s, port.enabled},
                            {u"mode"_s, port.enabled ? 0 : port.controlsOnly ? 1 : 2},
                            {u"channel"_s, port.channel},
                            {u"velocity"_s, static_cast<int>(port.velocity)},  // VelocityCurve
                            {u"taught"_s, static_cast<int>(port.rig.size())}}; // controls taught on its keyboard
    }
    return list;
}

void SettingsController::setMidiInputEnabled(const QString& name, bool enabled)
{
    setMidiInputMode(name, enabled ? 0 : 2);
}

void SettingsController::setMidiInputMode(const QString& name, int mode)
{
    if (mode < 0 || mode > 2) {
        qCWarning(lcUi) << "Ignored: no MIDI input mode" << mode;
        return;
    }
    for (auto& port : m_midi) {
        if (port.name != name || (port.enabled == (mode == 0) && port.controlsOnly == (mode == 1))) continue;
        port.enabled = mode == 0;
        port.controlsOnly = mode == 1;
        m_midiTouched = true;
        emit changed();
    }
}

void SettingsController::setMidiInputChannel(const QString& name, int channel)
{
    if (channel < 0 || channel > 16) return;
    for (auto& port : m_midi) {
        if (port.name == name && port.channel != channel) {
            port.channel = channel;
            m_midiTouched = true;
            emit changed();
        }
    }
}

void SettingsController::setMidiInputVelocity(const QString& name, int curve)
{
    if (curve < 0 || curve >= engine::kVelocityCurveCount) {
        qCWarning(lcUi) << "Ignored: no velocity curve" << curve;
        return;
    }
    for (auto& port : m_midi) {
        if (port.name == name && port.velocity != static_cast<engine::VelocityCurve>(curve)) {
            port.velocity = static_cast<engine::VelocityCurve>(curve);
            m_midiTouched = true;
            emit changed();
        }
    }
}

void SettingsController::refreshMidi()
{
    std::vector<engine::MidiPort> present = m_engine.midiInputs();
    for (auto& port : present) {
        // Keep what this page already shows (and maybe changed) for known inputs.
        const auto shown = std::ranges::find_if(m_midi, [&](const engine::MidiPort& p) { return p.name == port.name; });
        if (shown != m_midi.end()) port = *shown;
    }
    if (present == m_midi) return;
    m_midi = std::move(present);
    emit changed();
}

engine::MidiSetup SettingsController::pendingMidi() const
{
    engine::MidiSetup setup = m_engine.midiSetup();
    setup.configured = true;
    setup.clockOutput = m_clockOutput;
    setup.followClock = m_followClock;
    setup.transportButtons = m_transportButtons;
    setup.sustainDoubleTap = m_sustainDoubleTap;
    for (const auto& port : m_midi) {
        // Inputs not plugged in now keep their saved choice.
        setup.enabled.removeAll(port.name);
        setup.controls.removeAll(port.name);
        setup.off.removeAll(port.name);
        (port.enabled ? setup.enabled : port.controlsOnly ? setup.controls : setup.off) << port.name;
        if (port.channel != 0) setup.channels[port.name] = port.channel;
        else setup.channels.erase(port.name);
        if (port.velocity != engine::VelocityCurve::Normal) setup.velocity[port.name] = port.velocity;
        else setup.velocity.erase(port.name);
    }
    // A keyboard being taught plays its controls as they are for now: its rig is still the one before.
    if (m_teaching) {
        if (m_teachingWas.empty()) setup.rigs.erase(m_teachingKeyboard);
        else setup.rigs[m_teachingKeyboard] = m_teachingWas;
    }
    return setup;
}

void SettingsController::applyRig(const QString& keyboard, const engine::KeyboardRig& rig, bool save)
{
    engine::MidiSetup setup = m_engine.midiSetup();
    if (rig.empty()) setup.rigs.erase(keyboard);
    else setup.rigs[keyboard] = rig;
    if (auto applied = m_engine.setMidiSetup(setup); !applied) m_error = applied.error().message; // logged by the engine
    if (save) {
        saveMidi(m_settings, setup);
        m_settings.sync();
        if (m_settings.status() != QSettings::NoError) {
            m_error = tr("The keyboard's controls could not be saved (%1)").arg(m_settings.fileName());
            qCWarning(lcUi).noquote() << m_error;
        }
    }
    m_midi = m_engine.midiInputs();
}

bool SettingsController::startTeaching(const QString& port)
{
    if (m_teaching) cancelTeaching();
    std::vector<TeachableControl> learned = controlsInUse(m_document.setlist(), m_controls);
    if (learned.empty()) {
        m_error = tr("Nothing is learned yet: learn your knobs and buttons first (Knobs, Learn), then another keyboard can be taught them.");
        qCInfo(lcUi).noquote() << m_error;
        emit changed();
        return false;
    }
    m_error.clear();
    m_teachingKeyboard = engine::midiDeviceOf(port);
    const auto& rigs = m_engine.midiSetup().rigs;
    const auto was = rigs.find(m_teachingKeyboard);
    m_teachingWas = was != rigs.end() ? was->second : engine::KeyboardRig{};
    applyRig(m_teachingKeyboard, {}, false); // its controls as they are while taught
    m_teaching.emplace(std::move(learned));
    (void)m_engine.takeLearnedTrigger(); // only what is moved from now on counts
    (void)m_engine.takeControllerMove();
    qCInfo(lcUi).noquote() << "Teaching keyboard" << m_teachingKeyboard << m_teaching->count() << "controls";
    emit changed();
    return true;
}

void SettingsController::skipTeaching()
{
    if (!m_teaching) return;
    m_teaching->skip();
    emit changed();
}

void SettingsController::backTeaching()
{
    if (!m_teaching) return;
    m_teaching->back();
    emit changed();
}

void SettingsController::finishTeaching()
{
    if (!m_teaching) return;
    const engine::KeyboardRig rig = m_teaching->rig();
    m_teaching.reset();
    applyRig(m_teachingKeyboard, rig, true);
    qCInfo(lcUi).noquote() << "Keyboard" << m_teachingKeyboard << "taught:" << rig.size() << "controls";
    emit changed();
}

void SettingsController::cancelTeaching()
{
    if (!m_teaching) return;
    m_teaching.reset();
    applyRig(m_teachingKeyboard, m_teachingWas, false);
    emit changed();
}

void SettingsController::forgetKeyboard(const QString& port)
{
    applyRig(engine::midiDeviceOf(port), {}, true);
    emit changed();
}

QVariantMap SettingsController::teaching() const
{
    if (!m_teaching) {
        return {{u"active"_s, false}, {u"keyboard"_s, QString()}, {u"at"_s, 0},        {u"count"_s, 0},
                {u"done"_s, false},   {u"label"_s, QString()},    {u"learned"_s, QString()}};
    }
    const TeachableControl* asked = m_teaching->current();
    return {{u"active"_s, true},
            {u"keyboard"_s, m_teachingKeyboard},
            {u"at"_s, static_cast<int>(m_teaching->at())},
            {u"count"_s, static_cast<int>(m_teaching->count())},
            {u"done"_s, m_teaching->done()},
            {u"label"_s, asked != nullptr ? asked->label : QString()},
            {u"learned"_s, asked != nullptr ? asked->learned.describe() : QString()}};
}

void SettingsController::resetToDefaults()
{
    m_pending.driver = engine::AudioDriver::System;
    m_pending.device.clear();
    for (const auto& output : m_outputs) {
        if (output.driver == engine::AudioDriver::System && output.isDefault) m_pending.device = output.name;
    }
    m_pending.sampleRate = 0;
    m_pending.bufferFrames = kDefaultBuffer;
    m_pending.inputDevice.clear();
    m_clockOutput.clear();
    m_followClock = false;
    m_transportButtons = true;
    m_sustainDoubleTap = false;
    keepRateValid();
    for (engine::MidiPort& port : m_midi) {
        port.enabled = &port == &m_midi.front(); // the default: only the first port plays...
        // ... and its keyboard's other ports give their buttons and knobs.
        port.controlsOnly = !port.enabled && engine::midiDeviceOf(port.name) == engine::midiDeviceOf(m_midi.front().name);
        port.channel = 0;
        port.velocity = engine::VelocityCurve::Normal;
    }
    m_midiTouched = true;
    m_reopenLast = false;
    m_startInPerform = false;
    m_resumePlace = true;
    m_language.clear(); // the computer's
    m_tuningHz = kDefaultTuningHz;
    m_autosaveMinutes = kDefaultAutosave;
    m_dropoutWarnings = true;
    m_keepScreenOn = true;
    m_mcpServer = false;
    m_silencePrevious = false;
    setMiddleCOctave(4);
    setGlobalTranspose(0); // (live, as the transpose always is)
    m_limiterOn = true;
    m_limiterCeilingDb = kDefaultCeilingDb;
    m_clickOutput = 0;
    m_controls = {};
    m_learning = -1;
    m_controlsTouched = true;
    emit changed();
}

double SettingsController::chartTextSize() const
{
    return std::clamp(m_settings.value(kChartSizeKey, kDefaultChartSize).toDouble(), kSmallestChartSize, kLargestChartSize);
}

void SettingsController::setChartTextSize(double size)
{
    const double kept = std::clamp(size, kSmallestChartSize, kLargestChartSize);
    if (qFuzzyCompare(kept, chartTextSize()) && m_settings.contains(kChartSizeKey)) return;
    m_settings.setValue(kChartSizeKey, kept);
    emit chartTextSizeChanged();
}

int SettingsController::mainTab() const
{
    const int tab = m_settings.value(kMainTabKey, 0).toInt();
    return tab == 1 ? 1 : 0;
}

void SettingsController::setMainTab(int tab)
{
    if ((tab != 0 && tab != 1) || tab == mainTab()) return;
    m_settings.setValue(kMainTabKey, tab);
    emit mainTabChanged();
}

void SettingsController::checkInputPermission()
{
    if (m_engine.audioSetup().inputDevice.isEmpty()) return;
    // (The player's answer may come later: only while this still exists.)
    const QPointer<SettingsController> self(this);
    m_inputPermission.ensure(
        [self] {
            if (!self) return;
            // Allowed just now: until then the input was opened silent.
            qCInfo(lcUi) << "Audio inputs allowed: opening the input again";
            if (auto reopened = self->m_engine.setAudioSetup(self->m_engine.audioSetup()); !reopened) {
                self->m_document.reportMessage(reopened.error().message); // logged by the engine
            }
        },
        [self](const QString& why) {
            if (!self) return;
            qCWarning(lcUi).noquote() << why;
            self->m_document.reportMessage(why);
        });
}

bool SettingsController::apply()
{
    m_error.clear();
    QStringList problems;

    if (m_pending != m_loaded) {
        if (auto changedAudio = m_engine.setAudioSetup(m_pending); !changedAudio) {
            problems << changedAudio.error().message; // logged by the engine
        } else {
            m_loaded = m_engine.audioSetup();
            m_settings.setValue(kDriverKey, driverName(m_pending.driver));
            m_settings.setValue(kDeviceKey, m_pending.device);
            m_settings.setValue(kRateKey, m_pending.sampleRate);
            m_settings.setValue(kBufferKey, m_pending.bufferFrames);
            m_settings.setValue(kInputDeviceKey, m_pending.inputDevice);
            showChosenJackBuffer(); // (after the size is saved)
            m_pending = m_loaded;   // (what runs now: Apply again changes nothing, #85)
            checkInputPermission();
        }
    }

    if (m_midiTouched) {
        const engine::MidiSetup midi = pendingMidi();
        if (auto changedMidi = m_engine.setMidiSetup(midi); !changedMidi) {
            problems << changedMidi.error().message; // logged by the engine
        }
        // The choice itself stands even if an input failed to open (it is named above).
        saveMidi(m_settings, midi);
        m_midiTouched = false;
    }

    m_settings.setValue(DocumentController::reopenLastSetlistKey(), m_reopenLast);
    m_settings.setValue(kStartInPerformKey, m_startInPerform);
    m_settings.setValue(DocumentController::resumePlaceKey(), m_resumePlace);
    m_settings.setValue(Language::kSettingKey, m_language); // ("" kept too: the installer leaves a choice alone)
    m_engine.setTuning(m_tuningHz);
    m_settings.setValue(kTuningKey, m_tuningHz);
    m_document.setAutosaveMinutes(m_autosaveMinutes);
    m_settings.setValue(kAutosaveKey, m_autosaveMinutes);
    m_engine.setDropoutWarnings(m_dropoutWarnings);
    m_settings.setValue(kDropoutWarningsKey, m_dropoutWarnings);
    m_settings.setValue(kKeepScreenOnKey, m_keepScreenOn);
    emit keepScreenOnApplied(m_keepScreenOn);
    m_settings.setValue(kMcpServerKey, m_mcpServer);
    emit mcpServerApplied(m_mcpServer);
    m_engine.setSilencePreviousPatch(m_silencePrevious);
    m_settings.setValue(kSilencePreviousKey, m_silencePrevious);
    setGlobalTranspose(m_globalTranspose); // (applied and kept at once anyway)
    m_engine.setOutputLimiter(m_limiterOn, m_limiterCeilingDb);
    m_engine.setClickOutput(m_clickOutput);
    m_settings.setValue(kClickOutputKey, m_clickOutput);
    if (m_controlsTouched) {
        m_engine.setControlTriggers(m_controls);
        QVariantList packed;
        for (const auto& trigger : m_controls) packed << trigger.pack();
        m_settings.setValue(kControlsKey, packed);
        m_controlsTouched = false;
    }
    m_learning = -1;
    m_settings.setValue(kLimiterKey, m_limiterOn);
    m_settings.setValue(kLimiterCeilingKey, m_limiterCeilingDb);

    m_settings.sync();
    if (m_settings.status() != QSettings::NoError) {
        problems << tr("Settings could not be saved (%1)").arg(m_settings.fileName());
        qCWarning(lcUi).noquote() << problems.back();
    }

    m_running = m_engine.statusText();
    if (!problems.isEmpty()) {
        m_error = problems.join(u"\n"_s);
        m_document.reportMessage(m_error);
    }
    emit changed();
    return problems.isEmpty();
}

} // namespace gigchain::ui
