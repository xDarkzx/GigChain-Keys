#include "gigchain/engine/PluginIdentity.h"

#include <QtTest>

using namespace gigchain;
using namespace gigchain::engine;
using namespace Qt::StringLiterals;

// #107: one setlist on two computers with the same plugins, installed in
// different folders.
class TestPluginIdentity : public QObject
{
    Q_OBJECT

    const QString kLabId = u"ABCDEF019182FAEB566D624153465854"_s;
    const QString kEqId = u"0123456789ABCDEF0123456789ABCDEF"_s;

    static core::Setlist setlistWith(core::PluginSlot instrument, core::PluginSlot effect)
    {
        core::Channel channel;
        channel.instrument = std::move(instrument);
        channel.effects.push_back(std::move(effect));
        core::Patch patch;
        patch.channels.push_back(channel);
        core::Song song;
        song.patches.push_back(patch);
        core::Setlist setlist;
        setlist.songs.push_back(song);
        return setlist;
    }

    static core::PluginSlot slot(const QString& file, const QString& name, const QString& classId = {})
    {
        core::PluginSlot s{.pluginId = file, .displayName = name, .bypass = false, .state = {}};
        s.classId = classId;
        return s;
    }

    [[nodiscard]] std::vector<PluginInfo> installedHere() const
    {
        return {PluginInfo{.id = u"/home/b/.vst3/yabridge/Analog Lab V.vst3"_s, .name = u"Analog Lab V"_s, .classId = kLabId},
                PluginInfo{.id = u"/home/b/.vst3/EQ.vst3"_s, .name = u"EQ"_s, .classId = kEqId}};
    }

private slots:
    void savingStampsEachPluginsClassId()
    {
        core::Setlist setlist = setlistWith(slot(u"/home/b/.vst3/yabridge/Analog Lab V.vst3"_s, u"Analog Lab V"_s),
                                            slot(u"/home/b/.vst3/EQ.vst3"_s, u"EQ"_s));
        QCOMPARE(stampClassIds(setlist, installedHere()), 2);
        const core::Channel& channel = setlist.songs.at(0).patches.at(0).channels.at(0);
        QCOMPARE(channel.instrument->classId, kLabId); // instruments
        QCOMPARE(channel.effects.at(0).classId, kEqId); // and effects
        QCOMPARE(stampClassIds(setlist, installedHere()), 0); // already there: nothing changes
    }

    void aPluginNotInstalledKeepsWhatItHad()
    {
        core::Setlist setlist = setlistWith(slot(u"/elsewhere/Gone.vst3"_s, u"Gone"_s, u"FFFF"_s),
                                            slot(u"/elsewhere/Other.vst3"_s, u"Other"_s));
        QCOMPARE(stampClassIds(setlist, installedHere()), 0);
        const core::Channel& channel = setlist.songs.at(0).patches.at(0).channels.at(0);
        QCOMPARE(channel.instrument->classId, u"FFFF"_s); // not wiped
        QVERIFY(channel.effects.at(0).classId.isEmpty());
    }

    void aSetlistFromAnotherComputerFindsTheSamePluginHere()
    {
        // Saved on the desktop: another home folder, another yabridge folder.
        core::Setlist setlist = setlistWith(slot(u"/home/a/.vst3/yabridge/Analog Lab V.vst3"_s, u"Analog Lab V"_s, kLabId),
                                            slot(u"/home/a/plugins/EQ.vst3"_s, u"EQ"_s, kEqId.toLower()));
        const auto moved = relocateByClassId(setlist, installedHere());
        QCOMPARE(moved.size(), std::size_t{2});
        QCOMPARE(moved.at(0).name, u"Analog Lab V"_s);
        QCOMPARE(moved.at(0).from, u"/home/a/.vst3/yabridge/Analog Lab V.vst3"_s);
        const core::Channel& channel = setlist.songs.at(0).patches.at(0).channels.at(0);
        QCOMPARE(channel.instrument->pluginId, u"/home/b/.vst3/yabridge/Analog Lab V.vst3"_s);
        QCOMPARE(channel.effects.at(0).pluginId, u"/home/b/.vst3/EQ.vst3"_s); // (class ids in any case)
    }

    void aPluginWhereTheSetlistSaysStaysThere()
    {
        // Installed at its file: kept, even if another plugin has its class id.
        std::vector<PluginInfo> plugins = installedHere();
        plugins.insert(plugins.begin(), PluginInfo{.id = u"/opt/Analog Lab V copy.vst3"_s, .classId = kLabId});
        core::Setlist setlist = setlistWith(slot(u"/home/b/.vst3/yabridge/Analog Lab V.vst3"_s, u"Analog Lab V"_s, kLabId),
                                            slot(u"/home/b/.vst3/EQ.vst3"_s, u"EQ"_s, kEqId));
        const core::Setlist before = setlist;
        QVERIFY(relocateByClassId(setlist, plugins).empty());
        QVERIFY(setlist == before);
    }

    void aDifferentPluginAtTheSavedPathIsNotTakenForIt()
    {
        // Here the saved path holds another plugin (the EQ); the one the
        // setlist means (by class id) is installed elsewhere: that one plays.
        std::vector<PluginInfo> plugins = installedHere();
        plugins.push_back(PluginInfo{.id = u"/home/a/.vst3/Analog Lab V.vst3"_s, .name = u"EQ v2"_s, .classId = kEqId});
        core::Setlist setlist = setlistWith(slot(u"/home/a/.vst3/Analog Lab V.vst3"_s, u"Analog Lab V"_s, kLabId),
                                            slot(u"/home/b/.vst3/EQ.vst3"_s, u"EQ"_s, kEqId));
        const auto moved = relocateByClassId(setlist, plugins);
        QCOMPARE(moved.size(), std::size_t{1});
        const core::Channel& channel = setlist.songs.at(0).patches.at(0).channels.at(0);
        QCOMPARE(channel.instrument->pluginId, u"/home/b/.vst3/yabridge/Analog Lab V.vst3"_s);
        // And saving never swaps a slot's class id for another plugin's.
        core::Setlist kept = setlistWith(slot(u"/home/a/.vst3/Analog Lab V.vst3"_s, u"Analog Lab V"_s, kLabId),
                                         slot(u"/home/b/.vst3/EQ.vst3"_s, u"EQ"_s, kEqId));
        QCOMPARE(stampClassIds(kept, plugins), 0);
        QCOMPARE(kept.songs.at(0).patches.at(0).channels.at(0).instrument->classId, kLabId);
    }

    void withoutAClassIdOrAMatchNothingMoves()
    {
        // An older setlist (no class id), and a plugin not installed here at all.
        core::Setlist setlist = setlistWith(slot(u"/home/a/.vst3/Analog Lab V.vst3"_s, u"Analog Lab V"_s),
                                            slot(u"/home/a/Missing.vst3"_s, u"Missing"_s, u"99999999999999999999999999999999"_s));
        const core::Setlist before = setlist;
        QVERIFY(relocateByClassId(setlist, installedHere()).empty());
        QVERIFY(setlist == before); // the engine says each is not installed, as before
    }
};

QTEST_GUILESS_MAIN(TestPluginIdentity)
#include "tst_plugin_identity.moc"
