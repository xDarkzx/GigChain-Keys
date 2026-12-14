#include "gigchain/core/ChannelGroups.h"

#include "gigchain/core/SetlistFile.h"

#include <utility>

using namespace Qt::StringLiterals;

namespace gigchain::core {

Result<void> saveGroupFile(const ChannelGroup& group, const QString& path)
{
    const QString name = group.name.trimmed();
    if (name.isEmpty()) return fail(ErrorCode::InvalidData, u"A group of instruments needs a name"_s);
    if (group.channels.empty()) return fail(ErrorCode::InvalidData, u"The group %1 has no instruments in it"_s.arg(name));
    Setlist file;
    Song song = makeSong(name);
    Patch sound = makePatch(name);
    sound.channels = group.channels;
    song.patches = {std::move(sound)};
    file.songs.push_back(std::move(song));
    return saveSetlistFile(file, path); // (checked first: nothing written if not valid)
}

Result<ChannelGroup> loadGroupFile(const QString& path)
{
    auto loaded = loadSetlistFile(path);
    if (!loaded) return fail(loaded.error().code, u"The group of instruments %1 could not be read: %2"_s.arg(path, loaded.error().message));
    if (loaded->songs.size() != 1 || loaded->songs.front().patches.size() != 1 || loaded->songs.front().patches.front().channels.empty()) {
        return fail(ErrorCode::InvalidData, u"%1 is not a group of instruments (one sound with its instruments)"_s.arg(path));
    }
    Song& song = loaded->songs.front();
    return ChannelGroup{.name = song.name, .channels = std::move(song.patches.front().channels)};
}

} // namespace gigchain::core
