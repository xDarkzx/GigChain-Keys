#include "gigchain/core/ChannelGroups.h"
#include "gigchain/core/SetlistFile.h"

#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

using namespace gigchain::core;
using namespace Qt::StringLiterals;

namespace {

ChannelGroup strings()
{
    ChannelGroup group{.name = u"Orchestra strings"_s, .channels = {}};
    for (const QString& name : {u"Violins"_s, u"Violas"_s, u"Cellos"_s, u"Basses"_s}) {
        Channel channel = makeChannel(name);
        channel.instrument = PluginSlot{.pluginId = u"fake.bbc"_s, .displayName = u"BBC Symphony"_s, .bypass = false,
                                        .state = name.toUtf8() + " patch", .shareId = {}, .classId = u"BBC1"_s};
        group.channels.push_back(channel);
    }
    group.channels.at(0).keyLow = 55;
    return group;
}

} // namespace

// #127: a group of strips kept in the app's library, for every setlist.
class TestChannelGroups : public QObject
{
    Q_OBJECT

private slots:
    void aGroupIsKeptAsSavedAndComesBackTheSame()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(u"strings.gigchain-group"_s);
        const ChannelGroup saved = strings();
        QVERIFY(saveGroupFile(saved, path).has_value());
        const auto loaded = loadGroupFile(path);
        QVERIFY2(loaded.has_value(), loaded ? "" : qPrintable(loaded.error().message));
        QCOMPARE(loaded->name, saved.name);
        QVERIFY(loaded->channels == saved.channels); // every strip, its plugin's settings too
    }

    // Nothing kept that could not be read back: no name, no strips.
    void anEmptyOrNamelessGroupIsNotSaved()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(u"x.gigchain-group"_s);
        QVERIFY(saveGroupFile(ChannelGroup{.name = u"Empty"_s, .channels = {}}, path).error().code == ErrorCode::InvalidData);
        ChannelGroup nameless = strings();
        nameless.name = u"  "_s;
        QVERIFY(saveGroupFile(nameless, path).error().code == ErrorCode::InvalidData);
        QVERIFY(!QFile::exists(path));
    }

    // A setlist (or anything else) put in the library is not taken for a group.
    void aFileThatIsNotAGroupIsSaidSo()
    {
        QTemporaryDir dir;
        Setlist two;
        two.songs.push_back(makeSong(u"A"_s));
        two.songs.push_back(makeSong(u"B"_s));
        const QString setlist = dir.filePath(u"setlist.gigchain-group"_s);
        QVERIFY(saveSetlistFile(two, setlist).has_value());
        const auto notGroup = loadGroupFile(setlist);
        QVERIFY(!notGroup.has_value());
        QVERIFY(notGroup.error().code == ErrorCode::InvalidData);
        QVERIFY(notGroup.error().message.contains(setlist));

        const QString damaged = dir.filePath(u"damaged.gigchain-group"_s);
        QFile file(damaged);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("{ not json");
        file.close();
        const auto broken = loadGroupFile(damaged);
        QVERIFY(!broken.has_value());
        QVERIFY(broken.error().code == ErrorCode::ParseFailed);
        QVERIFY(broken.error().message.contains(damaged));
    }
};

QTEST_GUILESS_MAIN(TestChannelGroups)
#include "tst_channel_groups.moc"
