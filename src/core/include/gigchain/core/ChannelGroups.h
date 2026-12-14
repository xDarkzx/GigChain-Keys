#pragma once

#include "gigchain/core/Error.h"
#include "gigchain/core/Model.h"

#include <QString>

#include <vector>

namespace gigchain::core {

// A group of instruments kept in the app's library (#127): strips saved
// together (violins, violas, cellos, basses), each with its plugins'
// settings, effects, zone and levels, to be added to any sound of any
// setlist (addChannels: as copies of their own).
struct ChannelGroup
{
    QString name;
    std::vector<Channel> channels;
};

// The file of a group is a setlist file holding one song, named after the
// group, with one sound of its strips: read back by the same checks as any
// setlist (every field, every size), written as safely (an existing file is
// left as it was if anything fails). A group with no name or no strips is
// not saved.
Result<void> saveGroupFile(const ChannelGroup& group, const QString& path);
// A file that is not a group (a setlist of its own, damaged, too large):
// an error naming the file.
Result<ChannelGroup> loadGroupFile(const QString& path);

} // namespace gigchain::core
