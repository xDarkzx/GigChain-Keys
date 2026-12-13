#include "Session.h"

#include "gigchain/core/Branding.h"
#include "gigchain/platform/Process.h"

#include <QCoreApplication>

#include <QStandardPaths>

using namespace Qt::StringLiterals;

namespace gigchain::ui {

Session::Session(engine::IEngine& engine, QSettings& settings)
    : m_artwork(engine.pluginFolder()),
      m_document(engine, settings),
      m_setlistModel(m_document),
      m_channelModel(m_document, engine, m_artwork),
      m_selectedChannel(m_document),
      m_pluginModel(engine, m_artwork, &settings),
      m_engineStatus(engine, m_document),
      m_loops(engine, m_document, settings),
      m_panel(engine, m_document),
      m_editorService(engine, m_document),
      m_instrumentWindows(engine, m_document, m_editorService, settings),
      m_effectWindows(engine, m_document),
      m_masterBus(engine, m_document, settings, m_effectWindows, EffectWindows::Bus::Master),
      m_auxBus(engine, m_document, settings, m_effectWindows, EffectWindows::Bus::Aux),
      m_padsBus(engine, m_document, settings, m_effectWindows, EffectWindows::Bus::SustainPadsFx),
      m_mixerLayout(settings),
      m_sustainPads(engine, m_document, settings, m_effectWindows),
      m_settingsController(engine, m_document, settings),
      m_community(settings, branding::version()),
      m_practice(engine, m_document),
      m_warmup(engine, m_practice, settings),
      m_stayAwake(engine, {}, SettingsController::keepScreenOn(settings)),
      m_aiControl({.engine = &engine,
                   .document = &m_document,
                   .status = &m_engineStatus,
                   .channels = &m_channelModel,
                   .settings = &settings,
                   .socketName = {},
                   .bridgePath = QCoreApplication::applicationDirPath() + u"/"_s
                                 + platform::programFileName(branding::executable() + u"Mcp"_s),
                   .live = {}}),
      m_keyHistory(engine, m_document, settings, QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + u"/history"_s)
{
    QObject::connect(&m_engineStatus, &EngineStatus::polled, &m_keyHistory, &KeyHistory::poll);
    QObject::connect(&m_engineStatus, &EngineStatus::polled, &m_channelModel, &ChannelModel::refreshLevels);
    QObject::connect(&m_engineStatus, &EngineStatus::polled, &m_settingsController, &SettingsController::pollLearning);
    QObject::connect(&m_engineStatus, &EngineStatus::polled, &m_loops, &LoopController::poll);
    QObject::connect(&m_engineStatus, &EngineStatus::polled, &m_panel, &PanelController::poll);
    QObject::connect(&m_engineStatus, &EngineStatus::polled, &m_sustainPads, &SustainPadsController::poll);
    // The screen stays on while the sound runs, unless switched off in Settings > Audio (#92).
    QObject::connect(&m_engineStatus, &EngineStatus::polled, &m_engineStatus, [this] { m_stayAwake.poll(); });
    QObject::connect(&m_settingsController, &SettingsController::keepScreenOnApplied, &m_settingsController,
                     [this](bool on) { m_stayAwake.setEnabled(on); });
    // Plugins looked for again (Settings > Plugins): the lists follow.
    QObject::connect(&m_settingsController, &SettingsController::pluginsChanged, &m_pluginModel,
                     [this, &engine] { m_pluginModel.reload(engine); });
    QObject::connect(&m_settingsController, &SettingsController::pluginsChanged, &m_channelModel, &ChannelModel::reloadPlugins);
    // A plugin switched back on: Sustain Pads take their saved instrument again (#57).
    QObject::connect(&m_settingsController, &SettingsController::pluginSwitchedBackOn, &m_sustainPads, &SustainPadsController::pluginSwitchedBackOn);
    // Panic: every sound means the pad too (switched off here, silenced at once by the engine).
    QObject::connect(&m_engineStatus, &EngineStatus::panicking, &m_sustainPads, [this] { m_sustainPads.setActive(false); });
    // The rig's master effects load with the app (behind the splash).
    m_masterBus.load();
    m_auxBus.load();
    m_padsBus.load();
    QObject::connect(&m_engineStatus, &EngineStatus::polled, &m_masterBus, [this, &engine] {
        if (engine.takeMasterEdits()) m_masterBus.noteEdited();
        if (engine.takeAuxEdits()) m_auxBus.noteEdited();
        if (engine.takeSustainPadsEffectEdits()) m_padsBus.noteEdited();
    });
    // An audio input from the last session: may the app hear it (the Mac asks)?
    m_settingsController.checkInputPermission();
    m_community.noteStart();
    // AI control: on only when the player ticked it; Stop all AI unticks it.
    QObject::connect(&m_settingsController, &SettingsController::mcpServerApplied, &m_aiControl, &AiControl::setEnabled);
    QObject::connect(&m_aiControl, &AiControl::stoppedAll, &m_settingsController, &SettingsController::switchMcpServerOff);
    m_aiControl.setEnabled(SettingsController::mcpServer(settings));
}

QVariantMap Session::initialProperties()
{
    return {
        {u"doc"_s, QVariant::fromValue(&m_document)},
        {u"setlistModel"_s, QVariant::fromValue(&m_setlistModel)},
        {u"channelModel"_s, QVariant::fromValue(&m_channelModel)},
        {u"selectedChannel"_s, QVariant::fromValue(&m_selectedChannel)},
        {u"pluginModel"_s, QVariant::fromValue(&m_pluginModel)},
        {u"engineStatus"_s, QVariant::fromValue(&m_engineStatus)},
        {u"loops"_s, QVariant::fromValue(&m_loops)},
        {u"panel"_s, QVariant::fromValue(&m_panel)},
        {u"editorService"_s, QVariant::fromValue(&m_editorService)},
        {u"instrumentWindows"_s, QVariant::fromValue(&m_instrumentWindows)},
        {u"effectWindows"_s, QVariant::fromValue(&m_effectWindows)},
        {u"masterBus"_s, QVariant::fromValue(&m_masterBus)},
        {u"auxBus"_s, QVariant::fromValue(&m_auxBus)},
        {u"padsBus"_s, QVariant::fromValue(&m_padsBus)},
        {u"mixerLayout"_s, QVariant::fromValue(&m_mixerLayout)},
        {u"sustainPads"_s, QVariant::fromValue(&m_sustainPads)},
        {u"settings"_s, QVariant::fromValue(&m_settingsController)},
        {u"community"_s, QVariant::fromValue(&m_community)},
        {u"loading"_s, QVariant::fromValue(&m_loading)},
        {u"practice"_s, QVariant::fromValue(&m_practice)},
        {u"warmup"_s, QVariant::fromValue(&m_warmup)},
        {u"aiControl"_s, QVariant::fromValue(&m_aiControl)},
        {u"keyHistory"_s, QVariant::fromValue(&m_keyHistory)},
    };
}

} // namespace gigchain::ui
