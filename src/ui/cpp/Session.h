#pragma once

#include "AiControl.h"
#include "ChannelModel.h"
#include "CommunityController.h"
#include "OfficialArtwork.h"
#include "DocumentController.h"
#include "EditorService.h"
#include "EffectWindows.h"
#include "InstrumentWindows.h"
#include "MasterBus.h"
#include "MixerLayout.h"
#include "SustainPadsController.h"
#include "EngineStatus.h"
#include "KeyHistory.h"
#include "LoopController.h"
#include "PanelController.h"
#include "PluginListModel.h"
#include "PracticeController.h"
#include "WarmupController.h"
#include "SelectedChannel.h"
#include "SetlistModel.h"
#include "SettingsController.h"
#include "StartupProgress.h"
#include "StayAwake.h"

#include <QVariantMap>

class QSettings;

namespace gigchain::engine {
class IEngine;
}

namespace gigchain::ui {

// Everything the QML UI binds to, created in dependency order and destroyed
// in reverse. The engine and settings must outlive the session; the QML
// engine must be destroyed before it.
class Session
{
public:
    Session(engine::IEngine& engine, QSettings& settings);
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
    Session(Session&&) = delete;
    Session& operator=(Session&&) = delete;
    ~Session() = default;

    // The required properties of Main.qml.
    [[nodiscard]] QVariantMap initialProperties();
    [[nodiscard]] DocumentController& document() { return m_document; }
    [[nodiscard]] StartupProgress& loading() { return m_loading; }
    [[nodiscard]] SettingsController& settingsController() { return m_settingsController; }
    [[nodiscard]] PracticeController& practice() { return m_practice; }
    [[nodiscard]] PanelController& panel() { return m_panel; }

private:
    OfficialArtwork m_artwork; // first: the models below read it
    DocumentController m_document;
    SetlistModel m_setlistModel;
    ChannelModel m_channelModel;
    SelectedChannel m_selectedChannel;
    PluginListModel m_pluginModel;
    EngineStatus m_engineStatus;
    LoopController m_loops;
    PanelController m_panel; // the panel bar: sounds and parts, and their pads
    EditorService m_editorService;
    InstrumentWindows m_instrumentWindows; // after the Instrument tab's service it shares instruments with
    EffectWindows m_effectWindows;
    MasterBus m_masterBus; // after the windows it opens
    MasterBus m_auxBus;    // the effects the channels' sends feed
    MasterBus m_padsBus;   // Sustain Pads' strip's effects
    MixerLayout m_mixerLayout; // where the mixer is: bottom, a side, or a window of its own
    SustainPadsController m_sustainPads; // the pad held under the song, and where its panel is
    SettingsController m_settingsController;
    CommunityController m_community; // the welcome, What's new and the support asks
    StartupProgress m_loading; // the loading overlay (after start-up)
    PracticeController m_practice; // the Practice tab (after the document it reads)
    WarmupController m_warmup;     // its warm-ups (after the player they load)
    StayAwake m_stayAwake;         // the screen kept on while the sound runs (#92)
    AiControl m_aiControl;         // AI apps let in through the MCP bridge (off unless ticked)
    KeyHistory m_keyHistory;       // what was played, and the gig log (last: it reads the document on quitting)
};

} // namespace gigchain::ui
