#include "McpCatalog.h"

#include <QFile>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QLoggingCategory>

#include <algorithm>

using namespace Qt::StringLiterals;

Q_LOGGING_CATEGORY(lcMcpCatalog, "gigchain.mcp")

namespace gigchain::mcp {
namespace {

std::vector<Tool> readTools()
{
    QFile file(u":/gigchain/mcp/tools.json"_s);
    if (!file.open(QIODevice::ReadOnly)) {
        qCWarning(lcMcpCatalog).noquote() << "AI control: the tool list could not be read:" << file.errorString();
        return {};
    }
    QJsonParseError error{};
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &error);
    if (error.error != QJsonParseError::NoError || !document.isArray()) {
        qCWarning(lcMcpCatalog).noquote() << "AI control: the tool list is not a JSON array:" << error.errorString();
        return {};
    }
    std::vector<Tool> read;
    for (const auto& entry : document.array()) {
        const QJsonObject object = entry.toObject();
        Tool tool;
        tool.name = object.value(u"name"_s).toString();
        tool.title = object.value(u"title"_s).toString();
        tool.description = object.value(u"description"_s).toString();
        tool.inputSchema = object.value(u"inputSchema"_s).toObject();
        const auto level = levelFromName(object.value(u"level"_s).toString());
        const QString live = object.value(u"live"_s).toString();
        if (tool.name.isEmpty() || tool.description.isEmpty() || tool.inputSchema.isEmpty() || !level
            || (live != u"reads"_s && live != u"limited"_s && live != u"never"_s)) {
            qCWarning(lcMcpCatalog).noquote() << "AI control: a tool in the list is incomplete:" << tool.name;
            return {};
        }
        tool.level = *level;
        tool.live = live == u"reads"_s ? Live::Reads : live == u"limited"_s ? Live::Limited : Live::Never;
        read.push_back(std::move(tool));
    }
    return read;
}

QString whoAndWhen(const Tool& tool)
{
    const QString who = tool.level == Level::Watch     ? u"Any AI allowed in"_s
                        : tool.level == Level::Suggest ? u"An AI allowed to suggest or change"_s
                                                       : u"An AI allowed to make changes"_s;
    const QString when = tool.live == Live::Reads     ? u"at any time"_s
                         : tool.live == Live::Limited ? u"at any time, in small steps while a song plays"_s
                                                      : u"only between songs"_s;
    return u" (%1 may call it, %2.)"_s.arg(who, when);
}

} // namespace

const std::vector<Tool>& tools()
{
    static const std::vector<Tool> list = readTools();
    return list;
}

const Tool* findTool(const QString& name)
{
    const auto& list = tools();
    const auto found = std::ranges::find(list, name, &Tool::name);
    return found == list.end() ? nullptr : &*found;
}

QJsonArray toolsForMcp()
{
    QJsonArray array;
    for (const Tool& tool : tools()) {
        const bool reads = tool.level == Level::Watch || tool.name == u"suggest"_s;
        array.append(QJsonObject{
            {u"name"_s, tool.name},
            {u"title"_s, tool.title},
            {u"description"_s, tool.description + whoAndWhen(tool)},
            {u"inputSchema"_s, tool.inputSchema},
            {u"annotations"_s, QJsonObject{{u"title"_s, tool.title},
                                           {u"readOnlyHint"_s, reads},
                                           {u"destructiveHint"_s, tool.name.startsWith(u"remove_"_s) || tool.name == u"set_song_chart"_s},
                                           {u"idempotentHint"_s, tool.name.startsWith(u"set_"_s) || reads},
                                           {u"openWorldHint"_s, false}}},
        });
    }
    return array;
}

} // namespace gigchain::mcp
