// AI control's tools (src/mcp/tools.json says what each takes): each checks
// its arguments, holds to the live rules, and does what the player's own
// controls do (the same undo steps, the same engine calls).
#include "AiControl.h"

#include "ChannelModel.h"
#include "DocumentController.h"
#include "EngineStatus.h"

#include "gigchain/core/Branding.h"
#include "gigchain/core/Limits.h"
#include "gigchain/engine/IEngine.h"

#include <QJsonArray>

#include <algorithm>
#include <cmath>
#include <utility>
#include <optional>

using namespace Qt::StringLiterals;

namespace gigchain::ui {
namespace {

double toDb(float linear)
{
    const double db = 20.0 * std::log10(std::max(static_cast<double>(linear), 1e-6));
    return std::round(db * 10.0) / 10.0;
}

double rounded(double value)
{
    return std::round(value * 1000.0) / 1000.0;
}

// The arguments of one call, read with each problem said once.
class Args
{
public:
    explicit Args(QJsonObject arguments) : m_arguments(std::move(arguments)) {}

    // A whole number >= 1 (as the player counts); `count` bounds it (0: no bound). Returned from 0.
    std::optional<int> index(const QString& name, int count, bool required = true)
    {
        const QJsonValue value = m_arguments.value(name);
        if (value.isUndefined() || value.isNull()) {
            if (required) fail(u"%1 is needed"_s.arg(name));
            return std::nullopt;
        }
        const double given = value.toDouble(-1);
        if (!value.isDouble() || given != std::floor(given) || given < 1 || (count > 0 && given > count)) {
            fail(count > 0 ? u"%1 must be a whole number from 1 to %2"_s.arg(name).arg(count)
                           : u"%1 must be a whole number from 1"_s.arg(name));
            return std::nullopt;
        }
        return static_cast<int>(given) - 1;
    }
    std::optional<double> number(const QString& name, double low, double high)
    {
        const QJsonValue value = m_arguments.value(name);
        const double given = value.toDouble(std::nan(""));
        if (!value.isDouble() || !std::isfinite(given) || given < low || given > high) {
            fail(u"%1 must be a number from %2 to %3"_s.arg(name).arg(low).arg(high));
            return std::nullopt;
        }
        return given;
    }
    std::optional<bool> flag(const QString& name)
    {
        const QJsonValue value = m_arguments.value(name);
        if (!value.isBool()) {
            fail(u"%1 must be true or false"_s.arg(name));
            return std::nullopt;
        }
        return value.toBool();
    }
    std::optional<QString> text(const QString& name, int maxLength, bool required = true)
    {
        const QJsonValue value = m_arguments.value(name);
        if (value.isUndefined() && !required) return QString();
        QString text = value.toString();
        if (!value.isString() || (required && text.trimmed().isEmpty()) || text.size() > maxLength) {
            fail(u"%1 must be text of at most %2 characters"_s.arg(name).arg(maxLength));
            return std::nullopt;
        }
        return text;
    }
    [[nodiscard]] QString error() const { return m_error; }

private:
    void fail(const QString& why)
    {
        if (m_error.isEmpty()) m_error = why;
    }
    QJsonObject m_arguments;
    QString m_error;
};

} // namespace

QJsonObject AiControl::run(const QString& tool, const QJsonObject& arguments, bool liveRules, const QString& who, QString& error)
{
    DocumentController& doc = *m_context.document;
    engine::IEngine& engine = *m_context.engine;
    EngineStatus* status = m_context.status;
    const bool isLive = liveRules && live();
    const core::Setlist& setlist = doc.setlist();
    const core::Patch* patch = doc.currentPatch();
    const int channelCount = patch != nullptr ? static_cast<int>(patch->channels.size()) : 0;
    const int songCount = static_cast<int>(setlist.songs.size());
    Args args(arguments);

    const auto refused = [&](const QString& why) {
        error = why;
        note(who, tr("Refused: %1").arg(describe(tool, arguments)), false);
        return QJsonObject{};
    };
    const auto badArgs = [&]() { return refused(args.error()); };
    const auto docFailed = [&]() {
        const QString why = doc.lastError().isEmpty() ? u"%1 did not take it"_s.arg(branding::name()) : doc.lastError();
        return refused(why);
    };
    // A change made: noted, and its result.
    const auto changed = [&](const QJsonObject& result) {
        note(who, describe(tool, arguments), true);
        return result;
    };
    // A live change: within its step, and not too many in a row.
    const auto liveStep = [&](double from, double to, double step, const QString& unit) -> bool {
        if (!isLive) return true;
        if (std::abs(to - from) > step + 1e-9) {
            error = u"While a song is playing, a move is at most %1 %2 per call (asked %3 from %4)"_s.arg(step).arg(unit).arg(to).arg(rounded(from));
            note(who, tr("Refused while live: %1").arg(describe(tool, arguments)), false);
            return false;
        }
        const qint64 now = m_clock.elapsed();
        while (!m_liveChanges.empty() && now - m_liveChanges.front() > 1000) m_liveChanges.pop_front();
        if (static_cast<int>(m_liveChanges.size()) >= kMaxLiveChangesPerSecond) {
            error = u"While a song is playing, at most %1 changes a second"_s.arg(kMaxLiveChangesPerSecond);
            note(who, tr("Refused while live: %1").arg(describe(tool, arguments)), false);
            return false;
        }
        m_liveChanges.push_back(now);
        return true;
    };
    const auto needPatch = [&]() {
        if (patch != nullptr) return true;
        refused(u"No sound is up (the setlist is empty, or nothing is chosen)"_s);
        return false;
    };
    const auto channelAt = [&](int index) -> const core::Channel& { return patch->channels.at(static_cast<std::size_t>(index)); };

    // ---- watch
    if (tool == u"get_status"_s) {
        const core::Cursor cursor = doc.cursor();
        QJsonObject result{
            {u"app"_s, branding::name()},
            {u"version"_s, branding::version()},
            {u"setlist"_s, doc.hasSetlist() ? doc.displayName() : QString()},
            {u"saved_to_a_file"_s, !doc.filePath().isEmpty()},
            {u"unsaved_changes"_s, doc.isDirty()},
            {u"live"_s, live()},
            {u"song_playing"_s, status != nullptr && status->songPlaying()},
            {u"backing_track_playing"_s, status != nullptr && status->trackPlaying()},
            {u"tempo"_s, status != nullptr ? rounded(status->tempo()) : 0.0},
            {u"master_volume_db"_s, rounded(engine.masterVolume())},
            {u"master_muted"_s, engine.masterMuted()},
            {u"master_peak_db"_s, status != nullptr ? toDb(status->masterPeak()) : -120.0},
            {u"limiter_working"_s, status != nullptr && status->limiting()},
            {u"cpu_load"_s, rounded(engine.cpuLoad())},
            {u"songs"_s, songCount},
            {u"live_rules"_s, u"While a song or backing track plays: volume and send at most %1 dB a call, pan %2, master %3 dB, "
                              "knobs %4, and at most %5 changes a second; nothing else until between songs."_s
                                  .arg(kLiveVolumeStepDb).arg(kLivePanStep).arg(kLiveMasterStepDb).arg(kLiveKnobStep).arg(kMaxLiveChangesPerSecond)},
        };
        if (patch != nullptr) {
            result.insert(u"song"_s, QJsonObject{{u"number"_s, cursor.song + 1}, {u"name"_s, doc.currentSongName()}});
            result.insert(u"sound"_s, QJsonObject{{u"number"_s, cursor.patch + 1}, {u"name"_s, doc.currentPatchName()}});
        }
        return result;
    }
    if (tool == u"get_setlist"_s) {
        QJsonArray songs;
        for (std::size_t s = 0; s < setlist.songs.size(); ++s) {
            const core::Song& song = setlist.songs.at(s);
            QJsonArray sounds;
            for (std::size_t p = 0; p < song.patches.size(); ++p) {
                sounds.append(QJsonObject{{u"number"_s, static_cast<int>(p) + 1}, {u"name"_s, song.patches.at(p).name},
                                          {u"channels"_s, static_cast<int>(song.patches.at(p).channels.size())}});
            }
            songs.append(QJsonObject{{u"number"_s, static_cast<int>(s) + 1},
                                     {u"name"_s, song.name},
                                     {u"key"_s, song.key},
                                     {u"tempo"_s, song.tempo},
                                     {u"time_signature"_s, u"%1/%2"_s.arg(song.timeNumerator).arg(song.timeDenominator)},
                                     {u"has_chart"_s, !song.chart.trimmed().isEmpty()},
                                     {u"sounds"_s, sounds}});
        }
        return {{u"setlist"_s, doc.hasSetlist() ? doc.displayName() : QString()}, {u"songs"_s, songs}};
    }
    if (tool == u"get_sound"_s || tool == u"get_levels"_s) {
        if (!needPatch()) return {};
        const bool levelsOnly = tool == u"get_levels"_s;
        QJsonArray channels;
        for (int c = 0; c < channelCount; ++c) {
            const core::Channel& ch = channelAt(c);
            const engine::LevelReading level = m_context.channels != nullptr ? m_context.channels->level(c) : engine::LevelReading{};
            QJsonObject entry{{u"channel"_s, c + 1}, {u"name"_s, ch.name}, {u"peak_db"_s, toDb(level.peak)}, {u"rms_db"_s, toDb(level.rms)}};
            if (!levelsOnly) {
                QJsonArray effects;
                for (std::size_t e = 0; e < ch.effects.size(); ++e) {
                    effects.append(QJsonObject{{u"effect"_s, static_cast<int>(e) + 1},
                                               {u"name"_s, ch.effects.at(e).displayName},
                                               {u"plugin_id"_s, ch.effects.at(e).pluginId},
                                               {u"bypass"_s, ch.effects.at(e).bypass}});
                }
                entry.insert(u"instrument"_s, ch.instrument ? ch.instrument->displayName : QString());
                entry.insert(u"plugin_id"_s, ch.instrument ? ch.instrument->pluginId : QString());
                if (ch.inputLeft > 0) entry.insert(u"audio_input"_s, ch.inputRight > 0 ? u"%1-%2"_s.arg(ch.inputLeft).arg(ch.inputRight) : QString::number(ch.inputLeft));
                entry.insert(u"effects"_s, effects);
                entry.insert(u"volume_db"_s, rounded(ch.volumeDb));
                entry.insert(u"pan"_s, rounded(ch.pan));
                entry.insert(u"send_db"_s, rounded(ch.auxSendDb));
                entry.insert(u"mute"_s, ch.mute);
                entry.insert(u"solo"_s, ch.solo);
                entry.insert(u"keys"_s, u"%1-%2"_s.arg(ch.keyLow).arg(ch.keyHigh));
                entry.insert(u"transpose"_s, ch.transpose);
                const QString silent = doc.silentReason(c);
                if (!silent.isEmpty()) entry.insert(u"silent_because"_s, silent);
            }
            channels.append(entry);
        }
        QJsonObject result{{u"channels"_s, channels}};
        if (levelsOnly) {
            result.insert(u"master_peak_db"_s, status != nullptr ? toDb(status->masterPeak()) : -120.0);
            result.insert(u"limiter_working"_s, status != nullptr && status->limiting());
            result.insert(u"cpu_load"_s, rounded(engine.cpuLoad()));
        } else {
            result.insert(u"song"_s, doc.currentSongName());
            result.insert(u"sound"_s, doc.currentPatchName());
        }
        return result;
    }
    if (tool == u"get_chart"_s) {
        const auto song = args.index(u"song"_s, songCount, false);
        if (!args.error().isEmpty()) return badArgs();
        const int s = song.value_or(doc.songIndex());
        if (s < 0 || s >= songCount) return refused(u"There is no song up"_s);
        const core::Song& entry = setlist.songs.at(static_cast<std::size_t>(s));
        return {{u"song"_s, s + 1}, {u"name"_s, entry.name}, {u"key"_s, entry.key}, {u"tempo"_s, entry.tempo}, {u"chordpro"_s, entry.chart}};
    }
    if (tool == u"list_plugins"_s) {
        const QString kind = arguments.value(u"kind"_s).toString(u"all"_s);
        if (kind != u"all"_s && kind != u"instruments"_s && kind != u"effects"_s) return refused(u"kind must be instruments, effects or all"_s);
        QJsonArray plugins;
        for (const engine::PluginInfo& p : engine.availablePlugins()) {
            const bool instrument = p.kind == engine::PluginKind::Instrument;
            if ((kind == u"instruments"_s && !instrument) || (kind == u"effects"_s && instrument)) continue;
            plugins.append(QJsonObject{{u"id"_s, p.id}, {u"name"_s, p.name}, {u"maker"_s, p.vendor}, {u"instrument"_s, instrument}});
        }
        return {{u"plugins"_s, plugins}};
    }
    if (tool == u"get_plugin_parameters"_s) {
        if (!needPatch()) return {};
        const auto channel = args.index(u"channel"_s, channelCount);
        const int effects = channel ? static_cast<int>(channelAt(*channel).effects.size()) : 0;
        const auto effect = channel ? args.index(u"effect"_s, effects, false) : std::nullopt;
        if (!args.error().isEmpty()) return badArgs();
        const core::ChannelId id = channelAt(*channel).id;
        const int target = effect.value_or(-1);
        QJsonArray parameters;
        for (const engine::PluginParameter& p : engine.pluginParameters(id, target)) {
            QJsonObject entry{{u"id"_s, static_cast<qint64>(p.id)}, {u"name"_s, p.name}};
            const double value = engine.pluginParameterValue(id, target, p.id);
            if (value >= 0.0) entry.insert(u"value"_s, rounded(value));
            if (!p.choices.isEmpty()) entry.insert(u"choices"_s, QJsonArray::fromStringList(p.choices));
            parameters.append(entry);
        }
        return {{u"parameters"_s, parameters}};
    }

    // ---- suggest
    if (tool == u"suggest"_s) {
        const auto reason = args.text(u"reason"_s, 500);
        if (!reason) return badArgs();
        const QJsonArray changes = arguments.value(u"changes"_s).toArray();
        if (changes.isEmpty() || changes.size() > 20) return refused(u"changes must list 1 to 20 changes"_s);
        Suggestion suggestion{.id = m_nextSuggestion++, .client = who, .reason = *reason, .changes = {}};
        for (const auto& value : changes) {
            const QJsonObject change = value.toObject();
            const QString name = change.value(u"tool"_s).toString();
            const mcp::Tool* spec = mcp::findTool(name);
            if (spec == nullptr || spec->level != mcp::Level::Change) return refused(u"%1 is not a tool that makes a change"_s.arg(name));
            suggestion.changes.emplace_back(name, change.value(u"arguments"_s).toObject());
        }
        m_suggestions.push_back(std::move(suggestion));
        while (static_cast<int>(m_suggestions.size()) > kMaxSuggestions) m_suggestions.erase(m_suggestions.begin());
        note(who, tr("Suggested: %1").arg(*reason), true);
        emit suggestionsChanged();
        return {{u"suggestion"_s, m_suggestions.back().id}, {u"shown_to_the_player"_s, true}};
    }

    // ---- change, a little at a time while live
    if (tool == u"set_channel_volume"_s || tool == u"set_channel_send"_s) {
        if (!needPatch()) return {};
        const bool send = tool == u"set_channel_send"_s;
        const auto channel = args.index(u"channel"_s, channelCount);
        const auto db = args.number(send ? u"send_db"_s : u"volume_db"_s, core::limits::kMinVolumeDb, core::limits::kMaxVolumeDb);
        if (!channel || !db) return badArgs();
        const core::Channel& ch = channelAt(*channel);
        if (!liveStep(send ? ch.auxSendDb : ch.volumeDb, *db, kLiveVolumeStepDb, u"dB"_s)) return {};
        if (!(send ? doc.setChannelSend(*channel, *db) : doc.setChannelVolume(*channel, *db))) return docFailed();
        return changed({{u"channel"_s, *channel + 1}, {send ? u"send_db"_s : u"volume_db"_s, *db}});
    }
    if (tool == u"set_channel_pan"_s) {
        if (!needPatch()) return {};
        const auto channel = args.index(u"channel"_s, channelCount);
        const auto pan = args.number(u"pan"_s, core::limits::kMinPan, core::limits::kMaxPan);
        if (!channel || !pan) return badArgs();
        if (!liveStep(channelAt(*channel).pan, *pan, kLivePanStep, QString())) return {};
        if (!doc.setChannelPan(*channel, *pan)) return docFailed();
        return changed({{u"channel"_s, *channel + 1}, {u"pan"_s, *pan}});
    }
    if (tool == u"set_master_volume"_s) {
        const auto db = args.number(u"volume_db"_s, core::limits::kMinVolumeDb, core::limits::kMaxVolumeDb);
        if (!db) return badArgs();
        if (!liveStep(engine.masterVolume(), *db, kLiveMasterStepDb, u"dB"_s)) return {};
        if (status != nullptr) {
            status->setMasterVolumeDb(*db);
        } else {
            engine.setMasterVolume(*db);
        }
        return changed({{u"volume_db"_s, *db}});
    }
    if (tool == u"set_plugin_parameter"_s) {
        if (!needPatch()) return {};
        const auto channel = args.index(u"channel"_s, channelCount);
        const int effects = channel ? static_cast<int>(channelAt(*channel).effects.size()) : 0;
        const auto effect = channel ? args.index(u"effect"_s, effects, false) : std::nullopt;
        const QJsonValue parameterValue = arguments.value(u"parameter"_s);
        const auto value = args.number(u"value"_s, 0.0, 1.0);
        if (!channel || !value || !args.error().isEmpty()) return badArgs();
        if (!parameterValue.isDouble() || parameterValue.toDouble() < 0 || parameterValue.toDouble() > 4294967295.0
            || parameterValue.toDouble() != std::floor(parameterValue.toDouble())) {
            return refused(u"parameter must be a parameter id from get_plugin_parameters"_s);
        }
        const auto parameter = static_cast<uint32_t>(parameterValue.toDouble());
        const core::ChannelId id = channelAt(*channel).id;
        const int target = effect.value_or(-1);
        if (isLive) {
            const double now = engine.pluginParameterValue(id, target, parameter);
            if (now < 0.0) return refused(u"Its value cannot be read, so a live move cannot be kept small: wait until between songs"_s);
            if (!liveStep(now, *value, kLiveKnobStep, QString())) return {};
        }
        if (auto set = engine.setPluginParameter(id, target, parameter, *value); !set) return refused(set.error().message);
        doc.markPluginSettingsChanged();
        return changed({{u"channel"_s, *channel + 1}, {u"parameter"_s, static_cast<qint64>(parameter)}, {u"value"_s, *value}});
    }

    // ---- change, only between songs (call() has refused them while live)
    if (tool == u"set_channel_mute"_s || tool == u"set_channel_solo"_s) {
        if (!needPatch()) return {};
        const bool mute = tool == u"set_channel_mute"_s;
        const auto channel = args.index(u"channel"_s, channelCount);
        const auto on = args.flag(mute ? u"mute"_s : u"solo"_s);
        if (!channel || !on) return badArgs();
        if (!(mute ? doc.setChannelMute(*channel, *on) : doc.setChannelSolo(*channel, *on))) return docFailed();
        return changed({{u"channel"_s, *channel + 1}, {mute ? u"mute"_s : u"solo"_s, *on}});
    }
    if (tool == u"set_effect_bypass"_s || tool == u"remove_effect"_s) {
        if (!needPatch()) return {};
        // (Each read as plain numbers once checked: one problem said at a time.)
        const auto channelAsked = args.index(u"channel"_s, channelCount);
        if (!channelAsked) return badArgs();
        const int channel = *channelAsked;
        const auto effectAsked = args.index(u"effect"_s, static_cast<int>(channelAt(channel).effects.size()));
        if (!effectAsked) return badArgs();
        const int effect = *effectAsked;
        if (tool == u"set_effect_bypass"_s) {
            const auto bypassAsked = args.flag(u"bypass"_s);
            if (!bypassAsked) return badArgs();
            const bool bypass = *bypassAsked;
            if (!doc.setEffectBypass(channel, effect, bypass)) return docFailed();
            return changed({{u"channel"_s, channel + 1}, {u"effect"_s, effect + 1}, {u"bypass"_s, bypass}});
        }
        if (!doc.removeEffect(channel, effect)) return docFailed();
        return changed({{u"channel"_s, channel + 1}, {u"removed_effect"_s, effect + 1}});
    }
    if (tool == u"select_sound"_s) {
        const auto song = args.index(u"song"_s, songCount);
        const int sounds = song ? static_cast<int>(setlist.songs.at(static_cast<std::size_t>(*song)).patches.size()) : 0;
        const auto sound = song ? args.index(u"sound"_s, sounds, false) : std::nullopt;
        if (!song || !args.error().isEmpty()) return badArgs();
        if (sounds == 0) return refused(u"That song has no sounds"_s);
        if (!doc.selectPatch(*song, sound.value_or(0))) return docFailed();
        return changed({{u"song"_s, *song + 1}, {u"sound"_s, sound.value_or(0) + 1}});
    }
    if (tool == u"add_channel"_s || tool == u"add_effect"_s) {
        if (!needPatch()) return {};
        const bool effect = tool == u"add_effect"_s;
        const auto channel = effect ? args.index(u"channel"_s, channelCount) : std::optional<int>(0);
        const auto pluginId = args.text(u"plugin_id"_s, core::limits::kMaxPluginIdLength);
        const auto name = effect ? std::optional<QString>(QString()) : args.text(u"name"_s, core::limits::kMaxNameLength, false);
        if (!channel || !pluginId || !name) return badArgs();
        const auto plugins = engine.availablePlugins();
        const auto found = std::ranges::find(plugins, *pluginId, &engine::PluginInfo::id);
        if (found == plugins.end()) return refused(u"No installed plugin has that id (list_plugins gives them)"_s);
        if ((found->kind == engine::PluginKind::Instrument) == effect) {
            return refused(effect ? u"%1 is an instrument, not an effect"_s.arg(found->name) : u"%1 is an effect, not an instrument"_s.arg(found->name));
        }
        if (effect) {
            if (!doc.addEffect(*channel, found->id, found->name)) return docFailed();
            // (read again: the edit may have replaced the sound read before it)
            const core::Patch* now = doc.currentPatch();
            const int added = now != nullptr ? static_cast<int>(now->channels.at(static_cast<std::size_t>(*channel)).effects.size()) : 0;
            return changed({{u"channel"_s, *channel + 1}, {u"effect"_s, added}});
        }
        if (!doc.addChannel(found->id, name->trimmed().isEmpty() ? found->name : name->trimmed())) return docFailed();
        return changed({{u"channel"_s, static_cast<int>(doc.currentPatch()->channels.size())}});
    }
    if (tool == u"remove_channel"_s) {
        if (!needPatch()) return {};
        const auto channel = args.index(u"channel"_s, channelCount);
        if (!channel) return badArgs();
        if (!doc.removeChannel(*channel)) return docFailed();
        return changed({{u"removed_channel"_s, *channel + 1}});
    }
    if (tool == u"add_song"_s) {
        const auto name = args.text(u"name"_s, core::limits::kMaxNameLength);
        if (!name) return badArgs();
        if (!doc.addSong()) return docFailed();
        const int song = static_cast<int>(doc.setlist().songs.size()) - 1;
        if (!doc.renameSong(song, name->trimmed())) return docFailed();
        return changed({{u"song"_s, song + 1}});
    }
    if (tool == u"add_sound"_s) {
        const auto song = args.index(u"song"_s, songCount);
        const auto name = args.text(u"name"_s, core::limits::kMaxNameLength);
        if (!song || !name) return badArgs();
        if (!doc.addPatch(*song)) return docFailed();
        const int sound = static_cast<int>(doc.setlist().songs.at(static_cast<std::size_t>(*song)).patches.size()) - 1;
        if (!doc.renamePatch(*song, sound, name->trimmed())) return docFailed();
        return changed({{u"song"_s, *song + 1}, {u"sound"_s, sound + 1}});
    }
    if (tool == u"rename_song"_s || tool == u"set_song_tempo"_s || tool == u"set_song_chart"_s) {
        const auto song = args.index(u"song"_s, songCount);
        if (!song) return badArgs();
        bool done = false;
        if (tool == u"rename_song"_s) {
            const auto name = args.text(u"name"_s, core::limits::kMaxNameLength);
            if (!name) return badArgs();
            done = doc.renameSong(*song, name->trimmed());
        } else if (tool == u"set_song_tempo"_s) {
            const auto bpm = args.number(u"bpm"_s, 20.0, core::limits::kMaxTempo);
            if (!bpm) return badArgs();
            done = doc.setSongTempo(*song, *bpm);
        } else {
            const auto chart = args.text(u"chordpro"_s, core::limits::kMaxChartLength);
            if (!chart) return badArgs();
            done = doc.setSongChart(*song, *chart);
        }
        if (!done) return docFailed();
        return changed({{u"song"_s, *song + 1}});
    }
    if (tool == u"rename_sound"_s) {
        const auto songAsked = args.index(u"song"_s, songCount);
        if (!songAsked) return badArgs();
        const int song = *songAsked;
        const auto soundAsked = args.index(u"sound"_s, static_cast<int>(setlist.songs.at(static_cast<std::size_t>(song)).patches.size()));
        if (!soundAsked) return badArgs();
        const int sound = *soundAsked;
        const auto name = args.text(u"name"_s, core::limits::kMaxNameLength);
        if (!name) return badArgs();
        if (!doc.renamePatch(song, sound, name->trimmed())) return docFailed();
        return changed({{u"song"_s, song + 1}, {u"sound"_s, sound + 1}});
    }
    if (tool == u"undo"_s || tool == u"redo"_s) {
        const bool undo = tool == u"undo"_s;
        if (!(undo ? doc.canUndo() : doc.canRedo())) return refused(undo ? u"Nothing to undo"_s : u"Nothing to redo"_s);
        if (!(undo ? doc.undo() : doc.redo())) return docFailed();
        return changed({{u"done"_s, true}});
    }
    if (tool == u"save_setlist"_s) {
        if (doc.filePath().isEmpty()) return refused(u"This setlist has never been saved: the player has to choose where, once"_s);
        if (!doc.save()) return docFailed();
        return changed({{u"saved"_s, doc.displayName()}});
    }
    return refused(u"%1 is not a tool here"_s.arg(tool));
}

} // namespace gigchain::ui
