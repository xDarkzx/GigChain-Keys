#pragma once

#include "McpWire.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QString>

#include <vector>

namespace gigchain::mcp {

// What a tool may do while a song (or a backing track) is playing.
enum class Live : int {
    Reads = 0,   // it only reads (or proposes): always
    Limited = 1, // a small step per call (the app holds each tool's step)
    Never = 2,   // only between songs
};

// One tool an AI may call: the one list the app and the bridge share
// (tools.json, built in).
struct Tool
{
    QString name;
    QString title;
    QString description;
    Level level = Level::Change; // the least an AI must have been allowed
    Live live = Live::Never;
    QJsonObject inputSchema;
};

// Every tool, in the order an AI is shown them. Read once; a broken list is a
// build mistake (tst_mcp_wire reads it), so a problem is logged and the list is empty.
[[nodiscard]] const std::vector<Tool>& tools();
[[nodiscard]] const Tool* findTool(const QString& name);

// The tools as MCP's tools/list gives them (name, title, description,
// inputSchema, annotations), each description saying who may call it and when.
[[nodiscard]] QJsonArray toolsForMcp();

} // namespace gigchain::mcp
