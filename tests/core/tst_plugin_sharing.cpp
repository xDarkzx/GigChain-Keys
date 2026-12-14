#include "gigchain/core/Editing.h"
#include "gigchain/core/PluginSharing.h"

#include <QtTest>

#include <QSet>

#include <algorithm>
#include <iterator>
#include <map>
#include <optional>

using namespace gigchain::core;
using namespace Qt::StringLiterals;

namespace {

PluginSlot piano(const QString& shareId = {})
{
    return PluginSlot{.pluginId = u"plugins/Piano.vst3"_s, .displayName = u"Piano"_s, .bypass = false, .state = "bright",
                      .shareId = shareId};
}

Song songWith(const QString& name, const std::vector<PluginSlot>& instruments)
{
    Song song = makeSong(name);
    for (const PluginSlot& instrument : instruments) {
        Channel channel = makeChannel(instrument.displayName);
        channel.instrument = instrument;
        song.patches.front().channels.push_back(channel);
    }
    return song;
}

// A channel's instrument's share id ("-" for no instrument: never a real one).
QString shareOf(const Channel& channel)
{
    return channel.instrument ? channel.instrument->shareId : u"-"_s;
}

QString keyOf(const Song& song, int channel, std::size_t patch = 0)
{
    const std::vector<PluginUse> uses = pluginUses(song.id, song.patches.at(patch));
    const auto found = std::ranges::find_if(uses, [channel](const PluginUse& use) {
        return use.channel == channel && use.place == PluginUse::Place::Instrument;
    });
    return found != uses.end() ? found->key : QString();
}

} // namespace

class TestPluginSharing : public QObject
{
    Q_OBJECT

private slots:
    // Slots linked by a share id play one instance whatever the song; the
    // same plugin without a link is each song's own, even with the same
    // settings (plugins write their instance's name into them).
    void linkedSlotsShareOneInstanceAcrossSongs()
    {
        const Song ballad = songWith(u"Ballad"_s, {piano(u"grand"_s)});
        const Song funk = songWith(u"Funk"_s, {piano(u"grand"_s)});
        const Song blues = songWith(u"Blues"_s, {piano()});
        const Song jazz = songWith(u"Jazz"_s, {piano()});
        QCOMPARE(keyOf(ballad, 0), keyOf(funk, 0));
        QVERIFY(keyOf(blues, 0) != keyOf(jazz, 0));
        QVERIFY(keyOf(ballad, 0) != keyOf(blues, 0));

        Setlist setlist;
        setlist.songs = {ballad, funk, blues};
        QCOMPARE(songsUsing(setlist, keyOf(ballad, 0)), (std::vector<int>{0, 1}));
        QCOMPARE(songsUsing(setlist, keyOf(blues, 0)), (std::vector<int>{2}));
        QVERIFY(songsUsing(setlist, u"nothing"_s).empty());
    }

    // A song's patches share its plugins (by how many times a patch used
    // it); the same plugin twice in one patch (a layer) is two instances;
    // a bypassed effect has none.
    void aSongsPatchesShareAndALayerIsTwoInstances()
    {
        Song song = songWith(u"Layered"_s, {piano(), piano()});
        song.patches.front().channels.at(0).effects = {
            PluginSlot{.pluginId = u"plugins/Reverb.vst3"_s, .displayName = u"Reverb"_s, .bypass = false, .state = "hall", .shareId = {}},
            PluginSlot{.pluginId = u"plugins/Delay.vst3"_s, .displayName = u"Delay"_s, .bypass = true, .state = "echo", .shareId = {}}};
        song.patches.push_back(song.patches.front());
        const auto uses = pluginUses(song.id, song.patches.front());
        QCOMPARE(uses.size(), std::size_t{3}); // piano, its reverb, the second piano
        QVERIFY(uses.at(1).place == PluginUse::Place::Effect);
        QCOMPARE(uses.at(1).index, 0);
        QCOMPARE(uses.at(2).channel, 1);
        QVERIFY(uses.at(0).key != uses.at(2).key);
        QCOMPARE(keyOf(song, 0, 1), keyOf(song, 0, 0));
    }

    // Linking gives each instance of a song one share id (its patches keep
    // sharing); unlinking takes a song's slots back to its own instances.
    void linkingAndUnlinkingASong()
    {
        Song song = songWith(u"Ballad"_s, {piano(), piano()});
        song.patches.push_back(song.patches.front());
        linkForSharing(song);
        const auto& first = song.patches.at(0).channels;
        const auto& second = song.patches.at(1).channels;
        QVERIFY(!shareOf(first.at(0)).isEmpty());
        QCOMPARE(shareOf(second.at(0)), shareOf(first.at(0))); // one instance, one id
        QVERIFY(shareOf(first.at(1)) != shareOf(first.at(0))); // the layer is another
        QCOMPARE(keyOf(song, 0, 1), keyOf(song, 0, 0));

        const QString linked = shareOf(first.at(0));
        linkForSharing(song); // already linked: kept
        QCOMPARE(shareOf(first.at(0)), linked);

        unlinkFromSharing(song, linked);
        QVERIFY(shareOf(first.at(0)).isEmpty());
        QVERIFY(shareOf(second.at(0)).isEmpty());
        QVERIFY(!shareOf(first.at(1)).isEmpty()); // another instance: untouched
        QCOMPARE(keyOf(song, 0, 1), keyOf(song, 0, 0));      // still shared by the song's patches
    }

    // A duplicated song plays the same instruments as its original.
    void aDuplicatedSongSharesItsInstruments()
    {
        Setlist setlist;
        setlist.songs = {songWith(u"Ballad"_s, {piano()})};
        const auto copy = duplicateSong(setlist, 0);
        QVERIFY(copy.has_value());
        QCOMPARE(keyOf(setlist.songs.at(1), 0), keyOf(setlist.songs.at(0), 0));
        QCOMPARE(songsUsing(setlist, keyOf(setlist.songs.at(0), 0)), (std::vector<int>{0, 1}));
    }

    // Between two versions of a setlist (an undo of a strip moved, #94):
    // the key each instance had and has now, by the slot that plays it, so
    // every slot gets its own back. What cannot be told one to one (an
    // instance shared, or split) is left out (relinkInstances takes it).
    void instanceRenamesFollowEachSlot()
    {
        Setlist before;
        before.songs = {songWith(u"Ballad"_s, {piano(), piano()})};
        Setlist after = before;
        QVERIFY(instanceRenames(before, after).empty()); // nothing changed
        const auto renamed = moveChannel(after, Cursor{0, 0}, 1, 0);
        QVERIFY(renamed.has_value() && !renamed->empty());
        QCOMPARE(instanceRenames(before, after), *renamed);
        std::map<QString, QString> back;
        for (const auto& [oldKey, newKey] : *renamed) back.emplace(newKey, oldKey);
        QCOMPARE(instanceRenames(after, before), back); // undone: each back to its own

        // Two songs' own instances becoming one (linked) or one becoming two: left out.
        Setlist own;
        own.songs = {songWith(u"Ballad"_s, {piano()}), songWith(u"Funk"_s, {piano()})};
        Setlist merged = own;
        for (Song& song : merged.songs) {
            std::optional<PluginSlot>& instrument = song.patches.at(0).channels.at(0).instrument;
            QVERIFY(instrument.has_value());
            if (instrument) instrument->shareId = u"one"_s;
        }
        QCOMPARE(keyOf(merged.songs.at(0), 0), keyOf(merged.songs.at(1), 0)); // (one instance)
        QVERIFY(instanceRenames(own, merged).empty());
        QVERIFY(instanceRenames(merged, own).empty());
        Setlist other;
        other.songs = {songWith(u"Funk"_s, {piano()})}; // another song: nothing in common
        QVERIFY(instanceRenames(before, other).empty());

        // An effect removed, then the removal undone: a different plugin is
        // back in the same place, so nothing is renamed (Reverb keeps its own,
        // the Delay loads with its own settings).
        Setlist withBoth;
        withBoth.songs = {songWith(u"Ballad"_s, {piano()})};
        Channel& channel = withBoth.songs.at(0).patches.at(0).channels.at(0);
        channel.effects = {PluginSlot{.pluginId = u"plugins/Delay.vst3"_s, .displayName = u"Delay"_s, .bypass = false, .state = {}, .shareId = {}},
                           PluginSlot{.pluginId = u"plugins/Reverb.vst3"_s, .displayName = u"Reverb"_s, .bypass = false, .state = {}, .shareId = {}}};
        Setlist removed = withBoth;
        auto& effects = removed.songs.at(0).patches.at(0).channels.at(0).effects;
        effects.erase(effects.begin()); // the Delay: the Reverb is now the first effect
        QVERIFY(instanceRenames(removed, withBoth).empty());
        QVERIFY(instanceRenames(withBoth, removed).empty());
    }

    // #137: two copies of one plugin on a strip (two reverbs, set apart).
    // Removing or switching off the first never hands the second the first
    // one's instance, in this sound or in the song's others; a copy added
    // later gets an instance of its own; and two slots given the same tag in
    // one sound (a group added twice) are still two instances.
    void removingOrSwitchingOffOneCopyKeepsTheOthersInstance()
    {
        const auto reverb = [](const QByteArray& state) {
            return PluginSlot{.pluginId = u"plugins/Reverb.vst3"_s, .displayName = u"Reverb"_s, .bypass = false, .state = state};
        };
        const auto effectKey = [](const Song& song, std::size_t patch, int index) {
            const std::vector<PluginUse> uses = pluginUses(song.id, song.patches.at(patch));
            const auto found = std::ranges::find_if(uses, [index](const PluginUse& use) {
                return use.place == PluginUse::Place::Effect && use.index == index;
            });
            return found != uses.end() ? found->key : QString();
        };
        Setlist setlist;
        setlist.songs = {songWith(u"Ballad"_s, {piano()})};
        Song& song = setlist.songs.at(0);
        song.patches.front().channels.at(0).effects = {reverb("hall"), reverb("plate")};
        song.patches.push_back(song.patches.front()); // a second sound: the song's plugins shared
        // An older setlist (no tags) plays the instances it always did.
        QCOMPARE(effectKey(song, 0, 0), song.id.value() + u"|fx|plugins/Reverb.vst3#0"_s);
        QCOMPARE(effectKey(song, 0, 1), song.id.value() + u"|fx|plugins/Reverb.vst3#1"_s);
        tagInstances(setlist);
        const QString hall = effectKey(song, 0, 0);
        const QString plate = effectKey(song, 0, 1);
        QCOMPARE(hall, song.id.value() + u"|fx|plugins/Reverb.vst3#0"_s); // (tagging changes no key)
        QCOMPARE(plate, song.id.value() + u"|fx|plugins/Reverb.vst3#1"_s);
        QCOMPARE(effectKey(song, 1, 1), plate); // the other sound shares it

        Setlist off = setlist;
        off.songs.at(0).patches.at(0).channels.at(0).effects.at(0).bypass = true;
        tagInstances(off);
        QCOMPARE(effectKey(off.songs.at(0), 0, 1), plate); // switched off: the plate keeps its own
        QCOMPARE(effectKey(off.songs.at(0), 1, 1), plate);

        Setlist removed = setlist;
        auto& effects = removed.songs.at(0).patches.at(0).channels.at(0).effects;
        effects.erase(effects.begin());
        tagInstances(removed);
        QCOMPARE(effectKey(removed.songs.at(0), 0, 0), plate); // removed: the plate keeps its own
        QCOMPARE(effectKey(removed.songs.at(0), 1, 1), plate);
        effects.push_back(reverb("room")); // a copy added later: not the plate's
        tagInstances(removed);
        QCOMPARE(effectKey(removed.songs.at(0), 0, 0), plate);
        QVERIFY(effectKey(removed.songs.at(0), 0, 1) != plate);

        // An older setlist (no tags) with a switched-off copy before a playing
        // one: the playing one keeps the instance it always played (#0, the
        // other sound's first), so it loads the settings it always had.
        Setlist older;
        older.songs = {songWith(u"Ballad"_s, {piano()})};
        Song& oldSong = older.songs.at(0);
        oldSong.patches.front().channels.at(0).effects = {reverb("hall"), reverb("plate")};
        oldSong.patches.push_back(oldSong.patches.front());
        oldSong.patches.at(0).channels.at(0).effects.at(0).bypass = true;
        const QString first = oldSong.id.value() + u"|fx|plugins/Reverb.vst3#0"_s;
        QCOMPARE(effectKey(oldSong, 0, 1), first);
        QCOMPARE(effectKey(oldSong, 1, 0), first);
        tagInstances(older);
        QCOMPARE(effectKey(older.songs.at(0), 0, 1), first); // (tagging changes no key)
        older.songs.at(0).patches.at(0).channels.at(0).effects.at(0).bypass = false; // switched on: an instance of its own
        tagInstances(older);
        QCOMPARE(effectKey(older.songs.at(0), 0, 1), first);
        QVERIFY(effectKey(older.songs.at(0), 0, 0) != first);

        Setlist twice = setlist; // the same tags twice in one sound: still two instances each
        auto& doubled = twice.songs.at(0).patches.at(0).channels.at(0).effects;
        doubled.push_back(doubled.at(0));
        doubled.push_back(doubled.at(1));
        tagInstances(twice);
        QSet<QString> keys;
        for (int e = 0; e < 4; ++e) keys.insert(effectKey(twice.songs.at(0), 0, e));
        QCOMPARE(keys.size(), 4);
        QCOMPARE(effectKey(twice.songs.at(0), 0, 0), hall); // the first ones keep theirs
        QCOMPARE(effectKey(twice.songs.at(0), 0, 1), plate);
    }

    // #132: a channel's MIDI FX are played in order after its instrument
    // and effects, each its own instance: the same plugin as MIDI FX and as
    // the instrument (or an effect) is never one instance. A bypassed one is
    // not played. Linking a song links them as well.
    void aChannelsMidiFxAreItsOwnInstances()
    {
        Song song = songWith(u"Ballad"_s, {piano()});
        Channel& channel = song.patches.at(0).channels.at(0);
        channel.effects = {PluginSlot{.pluginId = u"plugins/Piano.vst3"_s, .displayName = u"Piano FX"_s}};
        channel.midiPlugins = {piano(), PluginSlot{.pluginId = u"plugins/Arp.vst3"_s, .displayName = u"Arp"_s, .bypass = true},
                               PluginSlot{.pluginId = u"plugins/Strum.vst3"_s, .displayName = u"Strum"_s}};
        const std::vector<PluginUse> uses = pluginUses(song.id, song.patches.at(0));
        QCOMPARE(uses.size(), std::size_t{4}); // the instrument, its effect, two MIDI FX (the bypassed one not)
        QVERIFY(uses.at(0).place == PluginUse::Place::Instrument);
        QVERIFY(uses.at(1).place == PluginUse::Place::Effect);
        QCOMPARE(uses.at(1).index, 0);
        QVERIFY(uses.at(2).place == PluginUse::Place::MidiFx);
        QCOMPARE(uses.at(2).index, 0);
        QVERIFY(uses.at(3).place == PluginUse::Place::MidiFx);
        QCOMPARE(uses.at(3).index, 2);
        QCOMPARE(uses.at(3).slot->displayName, u"Strum"_s);
        QSet<QString> keys;
        std::ranges::transform(uses, std::inserter(keys, keys.end()), &PluginUse::key);
        QCOMPARE(keys.size(), 4); // each its own instance, though three are the same plugin

        linkForSharing(song);
        const Channel& linked = song.patches.at(0).channels.at(0);
        QVERIFY(!linked.midiPlugins.at(0).shareId.isEmpty());
        QVERIFY(!linked.midiPlugins.at(2).shareId.isEmpty());

        // Moved between MIDI FX and the instrument's place: never taken for one another.
        Setlist before;
        before.songs = {song};
        Setlist after = before;
        std::swap(after.songs.at(0).patches.at(0).channels.at(0).midiPlugins.at(0),
                  after.songs.at(0).patches.at(0).channels.at(0).midiPlugins.at(2));
        for (const auto& [oldKey, newKey] : instanceRenames(before, after)) {
            QVERIFY2(oldKey.contains(u"|mfx|"_s) == newKey.contains(u"|mfx|"_s), qPrintable(oldKey + u" -> "_s + newKey));
        }
    }
};

QTEST_GUILESS_MAIN(TestPluginSharing)
#include "tst_plugin_sharing.moc"
