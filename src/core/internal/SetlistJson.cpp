#include "gigchain/core/SetlistJson.h"

#include "gigchain/core/Branding.h"
#include "gigchain/core/Chart.h"

#include "gigchain/core/KnobPickup.h"
#include "gigchain/core/MidiEffects.h"
#include "gigchain/core/Limits.h"
#include "gigchain/core/Validation.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <utility>

using namespace Qt::StringLiterals;

namespace gigchain::core {
namespace {

// Reads typed fields from JSON and remembers only the first error. After an
// error every read is a no-op returning a default, so callers read all the
// fields of an object and check failed() once.
class JsonReader
{
public:
    [[nodiscard]] bool failed() const { return m_error.has_value(); }
    // For values checked outside the reader (the first error is kept).
    void invalid(QString message) { setError(ErrorCode::InvalidData, std::move(message)); }
    [[nodiscard]] const Error& error() const { return *m_error; }

    QString string(const QJsonObject& obj, QLatin1StringView key, const QString& path, qsizetype maxLength)
    {
        const auto value = get(obj, key, path);
        if (!value) return {};
        const QString where = path + u'.' + key;
        if (!value->isString()) {
            setError(ErrorCode::InvalidData, u"%1 must be text"_s.arg(where));
            return {};
        }
        QString text = value->toString();
        if (text.size() > maxLength) {
            setError(ErrorCode::LimitExceeded, u"%1 is longer than %2 characters"_s.arg(where).arg(maxLength));
            return {};
        }
        return text;
    }

    int integer(const QJsonObject& obj, QLatin1StringView key, const QString& path, int min, int max)
    {
        const double value = checkedNumber(obj, key, path, min, max, true);
        return failed() ? 0 : static_cast<int>(value);
    }

    double number(const QJsonObject& obj, QLatin1StringView key, const QString& path, double min, double max)
    {
        const double value = checkedNumber(obj, key, path, min, max, false);
        return failed() ? 0.0 : value;
    }

    // Text that may be absent (fields added after format 1 shipped).
    QString optionalString(const QJsonObject& obj, QLatin1StringView key, const QString& path, qsizetype maxLength)
    {
        if (failed() || !obj.contains(key)) return {};
        return string(obj, key, path, maxLength);
    }

    // A list that may be absent (fields added after format 1 shipped).
    QJsonArray optionalArray(const QJsonObject& obj, QLatin1StringView key, const QString& path, qsizetype maxCount)
    {
        if (failed() || !obj.contains(key)) return {};
        return array(obj, key, path, maxCount);
    }

    // A whole number that may be absent (fields added after format 1 shipped).
    int optionalInteger(const QJsonObject& obj, QLatin1StringView key, const QString& path, int min, int max, int fallback)
    {
        if (failed() || !obj.contains(key)) return fallback;
        return integer(obj, key, path, min, max);
    }

    // A number that may be absent (fields added after format 1 shipped).
    double optionalNumber(const QJsonObject& obj, QLatin1StringView key, const QString& path, double min, double max,
                          double fallback)
    {
        if (failed() || !obj.contains(key)) return fallback;
        return number(obj, key, path, min, max);
    }

    // Binary data stored as base64 text, absent when empty (added in format 2).
    QByteArray optionalBytes(const QJsonObject& obj, QLatin1StringView key, const QString& path, qsizetype maxBytes)
    {
        if (failed() || !obj.contains(key)) return {};
        const QString where = path + u'.' + key;
        const QJsonValue value = obj.value(key);
        if (!value.isString()) {
            setError(ErrorCode::InvalidData, u"%1 must be text"_s.arg(where));
            return {};
        }
        const QString text = value.toString();
        if (text.size() > (maxBytes / 3 + 1) * 4) {
            setError(ErrorCode::LimitExceeded, u"%1 is larger than %2 bytes"_s.arg(where).arg(maxBytes));
            return {};
        }
        auto decoded = QByteArray::fromBase64Encoding(text.toLatin1(), QByteArray::AbortOnBase64DecodingErrors);
        if (!decoded) {
            setError(ErrorCode::InvalidData, u"%1 is damaged (not base64)"_s.arg(where));
            return {};
        }
        return decoded.decoded;
    }

    bool boolean(const QJsonObject& obj, QLatin1StringView key, const QString& path)
    {
        const auto value = get(obj, key, path);
        if (!value) return false;
        if (!value->isBool()) {
            setError(ErrorCode::InvalidData, u"%1 must be true or false"_s.arg(path + u'.' + key));
            return false;
        }
        return value->toBool();
    }

    QJsonArray array(const QJsonObject& obj, QLatin1StringView key, const QString& path, qsizetype maxCount)
    {
        const auto value = get(obj, key, path);
        if (!value) return {};
        const QString where = path + u'.' + key;
        if (!value->isArray()) {
            setError(ErrorCode::InvalidData, u"%1 must be a list"_s.arg(where));
            return {};
        }
        QJsonArray items = value->toArray();
        if (items.size() > maxCount) {
            setError(ErrorCode::LimitExceeded, u"%1 has more than %2 entries"_s.arg(where).arg(maxCount));
            return {};
        }
        return items;
    }

    QJsonObject object(const QJsonValue& value, const QString& path)
    {
        if (failed()) return {};
        if (!value.isObject()) {
            setError(ErrorCode::InvalidData, u"%1 must be an object"_s.arg(path));
            return {};
        }
        return value.toObject();
    }

    // A key that must be present and may be null.
    std::optional<QJsonObject> nullableObject(const QJsonObject& obj, QLatin1StringView key, const QString& path)
    {
        const auto value = get(obj, key, path);
        if (!value || value->isNull()) return std::nullopt;
        QJsonObject result = object(*value, path + u'.' + key);
        if (failed()) return std::nullopt;
        return result;
    }

private:
    std::optional<QJsonValue> get(const QJsonObject& obj, QLatin1StringView key, const QString& path)
    {
        if (failed()) return std::nullopt;
        const auto it = obj.constFind(key);
        if (it == obj.constEnd()) {
            setError(ErrorCode::InvalidData, u"%1 is missing \"%2\""_s.arg(path, QString(key)));
            return std::nullopt;
        }
        return QJsonValue(*it);
    }

    double checkedNumber(const QJsonObject& obj, QLatin1StringView key, const QString& path, double min,
                         double max, bool wholeNumber)
    {
        const auto value = get(obj, key, path);
        if (!value) return 0.0;
        const QString where = path + u'.' + key;
        if (!value->isDouble()) {
            setError(ErrorCode::InvalidData, u"%1 must be a number"_s.arg(where));
            return 0.0;
        }
        const double found = value->toDouble();
        if (!std::isfinite(found) || (wholeNumber && std::trunc(found) != found)) {
            setError(ErrorCode::InvalidData, u"%1 must be a whole number"_s.arg(where));
            return 0.0;
        }
        if (found < min || found > max) {
            setError(ErrorCode::OutOfRange, u"%1 must be between %2 and %3"_s.arg(where).arg(min).arg(max));
            return 0.0;
        }
        return found;
    }

    void setError(ErrorCode code, QString message)
    {
        if (!m_error) m_error = Error{code, std::move(message)};
    }

    std::optional<Error> m_error;
};

PluginSlot readSlot(JsonReader& r, const QJsonObject& obj, const QString& path)
{
    PluginSlot slot;
    slot.pluginId = r.string(obj, "pluginId"_L1, path, limits::kMaxPluginIdLength);
    slot.displayName = r.string(obj, "displayName"_L1, path, limits::kMaxNameLength);
    slot.bypass = r.boolean(obj, "bypass"_L1, path);
    slot.state = r.optionalBytes(obj, "state"_L1, path, limits::kMaxPluginStateBytes);
    if (obj.contains("shareId"_L1)) slot.shareId = r.string(obj, "shareId"_L1, path, limits::kMaxIdLength);
    if (obj.contains("classId"_L1)) slot.classId = r.string(obj, "classId"_L1, path, limits::kMaxIdLength);
    if (obj.contains("instance"_L1)) slot.instance = r.string(obj, "instance"_L1, path, limits::kMaxIdLength); // (#137)
    return slot;
}

Channel readChannel(JsonReader& r, const QJsonObject& obj, const QString& path)
{
    Channel channel;
    channel.id = ChannelId(r.string(obj, "id"_L1, path, limits::kMaxIdLength));
    channel.name = r.string(obj, "name"_L1, path, limits::kMaxNameLength);
    if (const auto instrument = r.nullableObject(obj, "instrument"_L1, path)) {
        channel.instrument = readSlot(r, *instrument, path + ".instrument"_L1);
    }
    const QJsonArray effects = r.array(obj, "effects"_L1, path, limits::kMaxEffectsPerChannel);
    for (qsizetype i = 0; i < effects.size() && !r.failed(); ++i) {
        const QString effectPath = u"%1.effects[%2]"_s.arg(path).arg(i);
        channel.effects.push_back(readSlot(r, r.object(effects.at(i), effectPath), effectPath));
    }
    // Its MIDI FX (format 5, #132; absent: none).
    const QJsonArray midiPlugins = r.optionalArray(obj, "midiPlugins"_L1, path, limits::kMaxMidiPluginsPerChannel);
    for (qsizetype i = 0; i < midiPlugins.size() && !r.failed(); ++i) {
        const QString midiPath = u"%1.midiPlugins[%2]"_s.arg(path).arg(i);
        channel.midiPlugins.push_back(readSlot(r, r.object(midiPlugins.at(i), midiPath), midiPath));
    }
    channel.volumeDb = r.number(obj, "volumeDb"_L1, path, limits::kMinVolumeDb, limits::kMaxVolumeDb);
    channel.pan = r.optionalNumber(obj, "pan"_L1, path, limits::kMinPan, limits::kMaxPan, 0.0);
    channel.mute = r.boolean(obj, "mute"_L1, path);
    channel.solo = r.boolean(obj, "solo"_L1, path);
    channel.keyLow = r.integer(obj, "keyLow"_L1, path, limits::kMinMidiNote, limits::kMaxMidiNote);
    channel.keyHigh = r.integer(obj, "keyHigh"_L1, path, limits::kMinMidiNote, limits::kMaxMidiNote);
    channel.transpose = r.integer(obj, "transpose"_L1, path, limits::kMinTranspose, limits::kMaxTranspose);
    channel.midiChannel = r.integer(obj, "midiChannel"_L1, path, limits::kMinMidiChannel, limits::kMaxMidiChannel);
    // Added in format 3.
    channel.velocityLow = r.optionalInteger(obj, "velocityLow"_L1, path, limits::kMinVelocity, limits::kMaxVelocity,
                                            limits::kMinVelocity);
    channel.velocityHigh = r.optionalInteger(obj, "velocityHigh"_L1, path, limits::kMinVelocity, limits::kMaxVelocity,
                                             limits::kMaxVelocity);
    channel.inputLeft = r.optionalInteger(obj, "inputLeft"_L1, path, 0, limits::kMaxAudioInput, 0);
    channel.inputRight = r.optionalInteger(obj, "inputRight"_L1, path, 0, limits::kMaxAudioInput, 0);
    channel.outputPair = r.optionalInteger(obj, "outputPair"_L1, path, 0, limits::kMaxOutputPair, 0);
    channel.chord = r.optionalInteger(obj, "chord"_L1, path, 0, kChordTriggerCount - 1, 0);
    channel.arpeggio = r.optionalInteger(obj, "arpeggio"_L1, path, 0, kArpPatternCount - 1, 0);
    channel.arpRate = r.optionalInteger(obj, "arpRate"_L1, path, 0, kArpRateCount - 1, 1);
    channel.arpOctaves = r.optionalInteger(obj, "arpOctaves"_L1, path, 1, kMaxArpOctaves, 1);
    if (obj.contains("auxSendDb"_L1)) channel.auxSendDb = r.number(obj, "auxSendDb"_L1, path, limits::kMinVolumeDb, limits::kMaxVolumeDb);
    channel.midiOutPort = r.optionalString(obj, "midiOutPort"_L1, path, limits::kMaxNameLength);
    channel.keyboard = r.optionalString(obj, "keyboard"_L1, path, limits::kMaxNameLength);
    channel.midiOutChannel = r.optionalInteger(obj, "midiOutChannel"_L1, path, 1, 16, 1);
    // What it does not take from the keyboard (none: all of it).
    constexpr qsizetype kFilters = 5;
    const QJsonArray ignores = r.optionalArray(obj, "ignores"_L1, path, kFilters);
    for (qsizetype i = 0; i < ignores.size() && !r.failed(); ++i) {
        const QString name = ignores.at(i).toString();
        bool* takes = name == "sustain"_L1      ? &channel.takesSustain
                      : name == "expression"_L1 ? &channel.takesExpression
                      : name == "modWheel"_L1   ? &channel.takesModWheel
                      : name == "pitchBend"_L1  ? &channel.takesPitchBend
                      : name == "aftertouch"_L1 ? &channel.takesAftertouch
                                                : nullptr;
        if (takes == nullptr) {
            r.invalid(u"%1.ignores[%2] must be one of sustain, expression, modWheel, pitchBend, aftertouch"_s.arg(path).arg(i));
            break;
        }
        *takes = false;
    }
    const QJsonArray mappings = r.optionalArray(obj, "mappings"_L1, path, limits::kMaxMappingsPerChannel);
    for (qsizetype i = 0; i < mappings.size() && !r.failed(); ++i) {
        const QString at = u"%1.mappings[%2]"_s.arg(path).arg(i);
        const QJsonObject m = r.object(mappings.at(i), at);
        channel.mappings.push_back(ControlMapping{
            .midiChannel = r.integer(m, "midiChannel"_L1, at, limits::kMinMidiChannel, limits::kMaxMidiChannel),
            .controller = r.integer(m, "controller"_L1, at, 0, limits::kMaxController),
            .target = r.integer(m, "target"_L1, at, -1, limits::kMaxEffectsPerChannel - 1),
            .parameter = static_cast<quint32>(r.number(m, "parameter"_L1, at, 0.0, 4294967295.0)),
            .parameterName = r.string(m, "parameterName"_L1, at, limits::kMaxNameLength),
            .minimum = r.number(m, "minimum"_L1, at, 0.0, 1.0),
            .maximum = r.number(m, "maximum"_L1, at, 0.0, 1.0),
            // Added after 0.3.0: straight, and picking up, when absent.
            .curve = r.optionalInteger(m, "curve"_L1, at, 0, kKnobCurveCount - 1, 0),
            .pickup = !m.contains("pickup"_L1) || r.boolean(m, "pickup"_L1, at)});
    }
    return channel;
}

Patch readPatch(JsonReader& r, const QJsonObject& obj, const QString& path)
{
    Patch patch;
    patch.id = PatchId(r.string(obj, "id"_L1, path, limits::kMaxIdLength));
    patch.name = r.string(obj, "name"_L1, path, limits::kMaxNameLength);
    const QJsonArray channels = r.array(obj, "channels"_L1, path, limits::kMaxChannelsPerPatch);
    for (qsizetype i = 0; i < channels.size() && !r.failed(); ++i) {
        const QString channelPath = u"%1.channels[%2]"_s.arg(path).arg(i);
        patch.channels.push_back(readChannel(r, r.object(channels.at(i), channelPath), channelPath));
    }
    // Hardware sounds it calls up (absent: none).
    const QJsonArray external = r.optionalArray(obj, "externalPrograms"_L1, path, limits::kMaxExternalPrograms);
    for (qsizetype i = 0; i < external.size() && !r.failed(); ++i) {
        const QString at = u"%1.externalPrograms[%2]"_s.arg(path).arg(i);
        const QJsonObject e = r.object(external.at(i), at);
        patch.externalPrograms.push_back(ExternalProgram{
            .port = r.string(e, "port"_L1, at, limits::kMaxNameLength),
            .midiChannel = r.integer(e, "midiChannel"_L1, at, 1, 16),
            .program = r.integer(e, "program"_L1, at, 0, 127),
            .bank = r.optionalInteger(e, "bank"_L1, at, -1, limits::kMaxBank, -1)});
    }
    // "all" (every channel together) or "selected"; absent in older files: all.
    if (!r.failed() && obj.contains("playMode"_L1)) {
        const QString mode = r.string(obj, "playMode"_L1, path, 16);
        if (mode == "selected"_L1) patch.playMode = PlayMode::Selected;
        else if (mode != "all"_L1 && !r.failed()) r.invalid(u"%1.playMode must be \"all\" or \"selected\" (got \"%2\")"_s.arg(path, mode));
    }
    return patch;
}

Song readSong(JsonReader& r, const QJsonObject& obj, const QString& path)
{
    Song song;
    song.id = SongId(r.string(obj, "id"_L1, path, limits::kMaxIdLength));
    song.name = r.string(obj, "name"_L1, path, limits::kMaxNameLength);
    const QJsonArray patches = r.array(obj, "patches"_L1, path, limits::kMaxPatchesPerSong);
    for (qsizetype i = 0; i < patches.size() && !r.failed(); ++i) {
        const QString patchPath = u"%1.patches[%2]"_s.arg(path).arg(i);
        song.patches.push_back(readPatch(r, r.object(patches.at(i), patchPath), patchPath));
    }
    // Added in format 2; absent in format 1 files.
    song.chart = r.optionalString(obj, "chart"_L1, path, limits::kMaxChartLength);
    song.key = r.optionalString(obj, "key"_L1, path, limits::kMaxKeyLength);
    song.tempo = r.optionalNumber(obj, "tempo"_L1, path, 0.0, limits::kMaxTempo, 0.0);
    song.notes = r.optionalString(obj, "notes"_L1, path, limits::kMaxNotesLength);
    const QJsonArray links = r.optionalArray(obj, "links"_L1, path, limits::kMaxLinksPerSong);
    for (qsizetype i = 0; i < links.size() && !r.failed(); ++i) {
        const QString linkPath = u"%1.links[%2]"_s.arg(path).arg(i);
        const QJsonObject link = r.object(links.at(i), linkPath);
        song.links.push_back(SongLink{.title = r.string(link, "title"_L1, linkPath, limits::kMaxNameLength),
                                      .url = r.string(link, "url"_L1, linkPath, limits::kMaxUrlLength)});
    }
    const QJsonArray attachments = r.optionalArray(obj, "attachments"_L1, path, limits::kMaxAttachmentsPerSong);
    for (qsizetype i = 0; i < attachments.size() && !r.failed(); ++i) {
        const QString where = u"%1.attachments[%2]"_s.arg(path).arg(i);
        if (!attachments.at(i).isString()) {
            (void)r.string(QJsonObject{{u"x"_s, attachments.at(i)}}, "x"_L1, where, 0); // reports "must be text"
            break;
        }
        song.attachments.push_back(attachments.at(i).toString());
    }
    song.backingTrack = r.optionalString(obj, "backingTrack"_L1, path, limits::kMaxFileNameLength); // format 3
    const QJsonArray stems = r.optionalArray(obj, "stems"_L1, path, limits::kMaxStems);
    for (qsizetype i = 0; i < stems.size() && !r.failed(); ++i) {
        const QString at = u"%1.stems[%2]"_s.arg(path).arg(i);
        const QJsonObject stem = r.object(stems.at(i), at);
        song.stems.push_back(BackingStem{
            .file = r.string(stem, "file"_L1, at, limits::kMaxFileNameLength),
            .volumeDb = stem.contains("volumeDb"_L1) ? r.number(stem, "volumeDb"_L1, at, limits::kMinVolumeDb, limits::kMaxVolumeDb) : 0.0,
            .mute = stem.contains("mute"_L1) && r.boolean(stem, "mute"_L1, at),
            .outputPair = r.optionalInteger(stem, "outputPair"_L1, at, 0, limits::kMaxOutputPair, 0)});
    }
    const QJsonArray markers = r.optionalArray(obj, "markers"_L1, path, limits::kMaxTrackMarkers);
    for (qsizetype i = 0; i < markers.size() && !r.failed(); ++i) {
        const QString at = u"%1.markers[%2]"_s.arg(path).arg(i);
        const QJsonObject marker = r.object(markers.at(i), at);
        song.markers.push_back(TrackMarker{.name = r.string(marker, "name"_L1, at, limits::kMaxNameLength),
                                           .seconds = r.number(marker, "seconds"_L1, at, 0.0, limits::kMaxTrackSeconds)});
    }

    // Format 4.
    if (const QString time = r.optionalString(obj, "timeSignature"_L1, path, 8); !time.isEmpty()) {
        const QStringList parts = time.split(u'/');
        bool numberOk = false;
        bool noteOk = false;
        const int numerator = parts.size() == 2 ? parts.at(0).toInt(&numberOk) : 0;
        const int denominator = parts.size() == 2 ? parts.at(1).toInt(&noteOk) : 0;
        if (!numberOk || !noteOk || !isTimeSignature(numerator, denominator)) {
            r.invalid(u"%1.timeSignature \"%2\" is not a time signature like 4/4 or 6/8"_s.arg(path, time));
            return song;
        }
        song.timeNumerator = numerator;
        song.timeDenominator = denominator;
    }
    song.switchEarly = obj.contains("switchEarly"_L1) && r.boolean(obj, "switchEarly"_L1, path);
    // (Older files say what moved the song on, "movesBy" or "followChords":
    // the player does now, so both are passed over.)
    song.loopSync = !obj.contains("loopSync"_L1) || r.boolean(obj, "loopSync"_L1, path);
    song.loopBars = r.optionalInteger(obj, "loopBars"_L1, path, 0, limits::kMaxLoopBars, 4);
    // Its flow: [{"name": "Verse 1", "occurrence": 1}, ...] (absent in older files: the chart's order).
    const QJsonArray flow = r.optionalArray(obj, "flow"_L1, path, limits::kMaxFlowParts);
    for (qsizetype i = 0; i < flow.size() && !r.failed(); ++i) {
        const QString where = u"%1.flow[%2]"_s.arg(path).arg(i);
        const QJsonObject item = r.object(flow.at(i), where);
        SectionRef part;
        part.name = r.string(item, "name"_L1, where, limits::kMaxNameLength);
        part.occurrence = r.integer(item, "occurrence"_L1, where, 1, limits::kMaxSectionOccurrence);
        if (!r.failed() && part.name.trimmed().isEmpty()) {
            r.invalid(u"%1.name must name a section of the chart"_s.arg(where));
            return song;
        }
        song.flow.push_back(part);
    }
    // The inversions chosen for its chords: {"E/D#": 1, ...} (absent in older files).
    if (!r.failed() && obj.contains("chordInversions"_L1)) {
        const QString where = path + u".chordInversions"_s;
        const QJsonValue value = obj.value("chordInversions"_L1);
        if (!value.isObject()) {
            r.invalid(u"%1 must be an object of chord names and inversions"_s.arg(where));
            return song;
        }
        const QJsonObject chosen = value.toObject();
        if (chosen.size() > limits::kMaxChosenInversions) {
            r.invalid(u"%1 has %2 chords (at most %3)"_s.arg(where).arg(chosen.size()).arg(limits::kMaxChosenInversions));
            return song;
        }
        for (auto it = chosen.begin(); it != chosen.end(); ++it) {
            const double inversion = it.value().toDouble(-1.0);
            if (it.key().trimmed().isEmpty() || it.key().size() > limits::kMaxNameLength || !it.value().isDouble() ||
                inversion != std::floor(inversion) || inversion < 0 || inversion > limits::kMaxChordInversion) {
                r.invalid(u"%1.\"%2\" must be a chord name with an inversion from 0 to %3"_s.arg(where, it.key().left(40))
                              .arg(limits::kMaxChordInversion));
                return song;
            }
            song.chordInversions[it.key()] = static_cast<int>(inversion);
        }
    }
    const QJsonArray sections = r.optionalArray(obj, "sections"_L1, path, limits::kMaxSectionsPerSong);
    for (qsizetype i = 0; i < sections.size() && !r.failed(); ++i) {
        const QString where = u"%1.sections[%2]"_s.arg(path).arg(i);
        const QJsonObject item = r.object(sections.at(i), where);
        SectionSetup section;
        section.name = r.string(item, "name"_L1, where, limits::kMaxNameLength);
        section.occurrence = r.integer(item, "occurrence"_L1, where, 1, limits::kMaxSectionOccurrence);
        section.bars = r.integer(item, "bars"_L1, where, 0, limits::kMaxSectionBars);
        section.assigned = r.boolean(item, "assigned"_L1, where);
        const QJsonArray channels = r.array(item, "channels"_L1, where, limits::kMaxChannelsPerPatch);
        for (qsizetype c = 0; c < channels.size() && !r.failed(); ++c) {
            const QString channelPath = u"%1.channels[%2]"_s.arg(where).arg(c);
            if (!channels.at(c).isString()) {
                r.invalid(u"%1 must be text"_s.arg(channelPath));
                break;
            }
            section.channels.emplace_back(channels.at(c).toString().left(limits::kMaxIdLength + 1));
        }
        song.sections.push_back(section);
    }
    return song;
}

QJsonObject writeSlot(const PluginSlot& slot)
{
    QJsonObject obj{
        {u"pluginId"_s, slot.pluginId},
        {u"displayName"_s, slot.displayName},
        {u"bypass"_s, slot.bypass},
    };
    if (!slot.state.isEmpty()) obj.insert(u"state"_s, QString::fromLatin1(slot.state.toBase64()));
    if (!slot.shareId.isEmpty()) obj.insert(u"shareId"_s, slot.shareId);
    if (!slot.classId.isEmpty()) obj.insert(u"classId"_s, slot.classId);
    if (!slot.instance.isEmpty()) obj.insert(u"instance"_s, slot.instance);
    return obj;
}

QJsonObject writeChannel(const Channel& channel)
{
    QJsonArray effects;
    for (const PluginSlot& effect : channel.effects) {
        effects.append(writeSlot(effect));
    }
    QJsonArray midiPlugins;
    for (const PluginSlot& midi : channel.midiPlugins) {
        midiPlugins.append(writeSlot(midi));
    }
    QJsonArray mappings;
    for (const ControlMapping& m : channel.mappings) {
        QJsonObject mapping{{u"midiChannel"_s, m.midiChannel},
                            {u"controller"_s, m.controller},
                            {u"target"_s, m.target},
                            {u"parameter"_s, static_cast<double>(m.parameter)},
                            {u"parameterName"_s, m.parameterName},
                            {u"minimum"_s, m.minimum},
                            {u"maximum"_s, m.maximum}};
        if (m.curve != 0) mapping.insert(u"curve"_s, m.curve);
        if (!m.pickup) mapping.insert(u"pickup"_s, false);
        mappings.append(mapping);
    }
    QJsonObject obj{
        {u"id"_s, channel.id.value()},
        {u"name"_s, channel.name},
        {u"instrument"_s, channel.instrument ? QJsonValue(writeSlot(*channel.instrument)) : QJsonValue(QJsonValue::Null)},
        {u"effects"_s, effects},
        {u"volumeDb"_s, channel.volumeDb},
        {u"pan"_s, channel.pan},
        {u"mute"_s, channel.mute},
        {u"solo"_s, channel.solo},
        {u"keyLow"_s, channel.keyLow},
        {u"keyHigh"_s, channel.keyHigh},
        {u"transpose"_s, channel.transpose},
        {u"midiChannel"_s, channel.midiChannel},
        {u"velocityLow"_s, channel.velocityLow},
        {u"velocityHigh"_s, channel.velocityHigh},
        {u"inputLeft"_s, channel.inputLeft},
        {u"inputRight"_s, channel.inputRight},
        {u"mappings"_s, mappings},
    };
    QJsonArray ignores;
    for (const auto& [takes, name] : {std::pair{channel.takesSustain, u"sustain"_s}, std::pair{channel.takesExpression, u"expression"_s},
                                      std::pair{channel.takesModWheel, u"modWheel"_s}, std::pair{channel.takesPitchBend, u"pitchBend"_s},
                                      std::pair{channel.takesAftertouch, u"aftertouch"_s}}) {
        if (!takes) ignores.append(name);
    }
    if (!ignores.isEmpty()) obj.insert(u"ignores"_s, ignores);
    if (channel.outputPair != 0) obj.insert(u"outputPair"_s, channel.outputPair);
    if (channel.chord != 0) obj.insert(u"chord"_s, channel.chord);
    // (Its rate and octaves are kept while it is off: turned on again, it plays as it was set.)
    if (channel.arpeggio != 0) obj.insert(u"arpeggio"_s, channel.arpeggio);
    if (channel.arpRate != 1) obj.insert(u"arpRate"_s, channel.arpRate);
    if (channel.arpOctaves != 1) obj.insert(u"arpOctaves"_s, channel.arpOctaves);
    if (channel.auxSendDb > limits::kMinVolumeDb) obj.insert(u"auxSendDb"_s, channel.auxSendDb);
    if (!channel.midiOutPort.isEmpty()) obj.insert(u"midiOutPort"_s, channel.midiOutPort);
    if (!channel.keyboard.isEmpty()) obj.insert(u"keyboard"_s, channel.keyboard);
    if (channel.midiOutChannel != 1) obj.insert(u"midiOutChannel"_s, channel.midiOutChannel);
    if (!midiPlugins.isEmpty()) obj.insert(u"midiPlugins"_s, midiPlugins); // (format 5)
    return obj;
}

QJsonObject writePatch(const Patch& patch)
{
    QJsonArray channels;
    for (const Channel& channel : patch.channels) {
        channels.append(writeChannel(channel));
    }
    QJsonObject obj{{u"id"_s, patch.id.value()},
                    {u"name"_s, patch.name},
                    {u"channels"_s, channels},
                    {u"playMode"_s, patch.playMode == PlayMode::Selected ? u"selected"_s : u"all"_s}};
    if (!patch.externalPrograms.empty()) {
        QJsonArray external;
        for (const ExternalProgram& e : patch.externalPrograms) {
            QJsonObject item{{u"port"_s, e.port}, {u"midiChannel"_s, e.midiChannel}, {u"program"_s, e.program}};
            if (e.bank >= 0) item.insert(u"bank"_s, e.bank);
            external.append(item);
        }
        obj.insert(u"externalPrograms"_s, external);
    }
    return obj;
}

QJsonObject writeSong(const Song& song)
{
    QJsonArray patches;
    for (const Patch& patch : song.patches) {
        patches.append(writePatch(patch));
    }
    QJsonArray links;
    for (const SongLink& link : song.links) links.append(QJsonObject{{u"title"_s, link.title}, {u"url"_s, link.url}});
    QJsonArray attachments;
    for (const QString& name : song.attachments) attachments.append(name);
    QJsonArray sections;
    for (const SectionSetup& section : song.sections) {
        QJsonArray channels;
        for (const ChannelId& id : section.channels) channels.append(id.value());
        sections.append(QJsonObject{{u"name"_s, section.name},
                                    {u"occurrence"_s, section.occurrence},
                                    {u"bars"_s, section.bars},
                                    {u"assigned"_s, section.assigned},
                                    {u"channels"_s, channels}});
    }
    QJsonObject inversions;
    for (const auto& [chord, inversion] : song.chordInversions) inversions.insert(chord, inversion);
    QJsonArray flow;
    for (const SectionRef& part : song.flow) flow.append(QJsonObject{{u"name"_s, part.name}, {u"occurrence"_s, part.occurrence}});
    QJsonObject obj{{u"id"_s, song.id.value()},
                       {u"name"_s, song.name},
                       {u"chordInversions"_s, inversions},
                       {u"flow"_s, flow},
                       {u"patches"_s, patches},
                       {u"chart"_s, song.chart},
                       {u"key"_s, song.key},
                       {u"tempo"_s, song.tempo},
                       {u"notes"_s, song.notes},
                       {u"links"_s, links},
                       {u"attachments"_s, attachments},
                       {u"backingTrack"_s, song.backingTrack},
                       {u"timeSignature"_s, u"%1/%2"_s.arg(song.timeNumerator).arg(song.timeDenominator)},
                       {u"switchEarly"_s, song.switchEarly},
                       {u"loopSync"_s, song.loopSync},
                       {u"loopBars"_s, song.loopBars},
                       {u"sections"_s, sections}};
    if (!song.stems.empty()) {
        QJsonArray stems;
        for (const BackingStem& stem : song.stems) {
            QJsonObject item{{u"file"_s, stem.file}};
            if (stem.volumeDb != 0.0) item.insert(u"volumeDb"_s, stem.volumeDb);
            if (stem.mute) item.insert(u"mute"_s, true);
            if (stem.outputPair != 0) item.insert(u"outputPair"_s, stem.outputPair);
            stems.append(item);
        }
        obj.insert(u"stems"_s, stems);
    }
    if (!song.markers.empty()) {
        QJsonArray markers;
        for (const TrackMarker& marker : song.markers) markers.append(QJsonObject{{u"name"_s, marker.name}, {u"seconds"_s, marker.seconds}});
        obj.insert(u"markers"_s, markers);
    }
    return obj;
}

} // namespace

QByteArray toJson(const Setlist& setlist)
{
    QJsonArray songs;
    for (const Song& song : setlist.songs) {
        songs.append(writeSong(song));
    }
    const auto control = [](const LearnedControl& c) {
        return QJsonObject{{u"kind"_s, c.kind}, {u"channel"_s, c.channel}, {u"number"_s, c.number}};
    };
    QJsonArray buttons;
    for (const LearnedControl& button : setlist.loopControls.buttons) buttons.append(control(button));
    const QJsonObject loopControls{{u"buttons"_s, buttons},
                                   {u"selector"_s, control(setlist.loopControls.selector)},
                                   {u"selectorMode"_s, setlist.loopControls.selectorMode}};
    QJsonArray volume;
    QJsonArray pan;
    for (const LearnedControl& knob : setlist.mixerControls.volume) volume.append(control(knob));
    for (const LearnedControl& knob : setlist.mixerControls.pan) pan.append(control(knob));
    const QJsonObject mixerControls{{u"master"_s, control(setlist.mixerControls.master)}, {u"volume"_s, volume}, {u"pan"_s, pan}};
    // Format 5 only when it needs it: a strip with MIDI FX (kSetlistFormatWithoutMidiFx).
    const bool midiFx = std::ranges::any_of(setlist.songs, [](const Song& song) {
        return std::ranges::any_of(song.patches, [](const Patch& patch) {
            return std::ranges::any_of(patch.channels, [](const Channel& channel) { return !channel.midiPlugins.empty(); });
        });
    });
    QJsonObject root{{u"formatVersion"_s, midiFx ? kSetlistFormatVersion : kSetlistFormatWithoutMidiFx},
                     {u"songs"_s, songs},
                     {u"loopControls"_s, loopControls},
                     {u"mixerControls"_s, mixerControls}};
    // The panel's buttons, once one is assigned.
    if (setlist.panelControls != PanelControls{}) {
        QJsonArray sounds;
        QJsonArray parts;
        for (const LearnedControl& button : setlist.panelControls.sounds) sounds.append(control(button));
        for (const LearnedControl& button : setlist.panelControls.parts) parts.append(control(button));
        root.insert(u"panelControls"_s, QJsonObject{{u"sounds"_s, sounds}, {u"parts"_s, parts}});
    }
    return QJsonDocument(root).toJson(QJsonDocument::Indented);
}

Result<Setlist> fromJson(const QByteArray& bytes)
{
    if (bytes.size() > limits::kMaxFileBytes) {
        return fail(ErrorCode::FileTooLarge, u"Setlist is larger than %1 bytes"_s.arg(limits::kMaxFileBytes));
    }

    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(bytes, &parseError);
    if (parseError.error != QJsonParseError::NoError) {
        return fail(ErrorCode::ParseFailed,
                    u"Not a valid setlist file: %1 (at byte %2)"_s.arg(parseError.errorString()).arg(parseError.offset));
    }
    if (!document.isObject()) {
        return fail(ErrorCode::ParseFailed, u"Not a valid setlist file: expected a JSON object"_s);
    }

    const QJsonObject root = document.object();
    const QString rootPath = u"setlist"_s;
    JsonReader reader;

    const int version = reader.integer(root, "formatVersion"_L1, rootPath, 1, std::numeric_limits<int>::max());
    if (reader.failed()) return tl::unexpected(reader.error());
    if (version > kSetlistFormatVersion) { // older formats still open
        return fail(ErrorCode::UnsupportedVersion,
                    u"This setlist uses file format %1, but this version of %2 reads format %3"_s.arg(version).arg(branding::name())
                        .arg(kSetlistFormatVersion));
    }

    Setlist setlist;
    const QJsonArray songs = reader.array(root, "songs"_L1, rootPath, limits::kMaxSongs);
    for (qsizetype i = 0; i < songs.size() && !reader.failed(); ++i) {
        const QString songPath = u"songs[%1]"_s.arg(i);
        setlist.songs.push_back(readSong(reader, reader.object(songs.at(i), songPath), songPath));
    }
    if (reader.failed()) return tl::unexpected(reader.error());
    const auto control = [&reader](const QJsonObject& obj, const QString& where) {
        return LearnedControl{.kind = reader.integer(obj, "kind"_L1, where, 0, 0xC0),
                              .channel = reader.integer(obj, "channel"_L1, where, 0, 16),
                              .number = reader.integer(obj, "number"_L1, where, 0, 127)};
    };
    // Keyboard knobs learned for the mixer (absent in older files: none).
    if (root.contains("mixerControls"_L1)) {
        const QString path = rootPath + u".mixerControls"_s;
        const QJsonObject controls = reader.object(root.value("mixerControls"_L1), path);
        const QString masterPath = path + u".master"_s;
        setlist.mixerControls.master = control(reader.object(controls.value("master"_L1), masterPath), masterPath);
        for (const auto& [key, knobs] : {std::pair{"volume", &setlist.mixerControls.volume}, std::pair{"pan", &setlist.mixerControls.pan}}) {
            const QJsonArray list = reader.optionalArray(controls, QLatin1StringView(key), path, MixerControls::kStrips);
            for (qsizetype i = 0; i < list.size() && !reader.failed(); ++i) {
                const QString where = u"%1.%2[%3]"_s.arg(path, QLatin1StringView(key)).arg(i);
                knobs->at(static_cast<std::size_t>(i)) = control(reader.object(list.at(i), where), where);
            }
        }
        if (reader.failed()) return tl::unexpected(reader.error());
    }
    // The panel's buttons (absent: none assigned).
    if (root.contains("panelControls"_L1)) {
        const QString path = rootPath + u".panelControls"_s;
        const QJsonObject controls = reader.object(root.value("panelControls"_L1), path);
        static_assert(PanelControls::kSounds == PanelControls::kParts); // (one loop for both)
        for (const auto& [key, buttons] : {std::pair{"sounds", &setlist.panelControls.sounds}, std::pair{"parts", &setlist.panelControls.parts}}) {
            const QJsonArray list = reader.optionalArray(controls, QLatin1StringView(key), path, PanelControls::kSounds);
            for (qsizetype i = 0; i < list.size() && !reader.failed(); ++i) {
                const QString where = u"%1.%2[%3]"_s.arg(path, QLatin1StringView(key)).arg(i);
                buttons->at(static_cast<std::size_t>(i)) = control(reader.object(list.at(i), where), where);
            }
        }
        if (reader.failed()) return tl::unexpected(reader.error());
    }
    // Format 4: the looper's keyboard controls (absent: none learned).
    if (root.contains("loopControls"_L1)) {
        const QString path = rootPath + u".loopControls"_s;
        const QJsonObject controls = reader.object(root.value("loopControls"_L1), path);
        const QJsonArray buttons = reader.array(controls, "buttons"_L1, path, LoopControls::ButtonCount);
        for (qsizetype i = 0; i < buttons.size() && !reader.failed(); ++i) {
            const QString where = u"%1.buttons[%2]"_s.arg(path).arg(i);
            setlist.loopControls.buttons.at(static_cast<std::size_t>(i)) = control(reader.object(buttons.at(i), where), where);
        }
        const QString selectorPath = path + u".selector"_s;
        setlist.loopControls.selector = control(reader.object(controls.value("selector"_L1), selectorPath), selectorPath);
        setlist.loopControls.selectorMode = reader.integer(controls, "selectorMode"_L1, path, 0, LoopControls::RelativeOffset);
        if (reader.failed()) return tl::unexpected(reader.error());
    }

    if (auto valid = validate(setlist); !valid) return tl::unexpected(valid.error());
    return setlist;
}

} // namespace gigchain::core
