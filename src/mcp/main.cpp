// The MCP bridge an AI app starts (Claude Desktop, Claude Code, Cursor...):
// MCP on stdin/stdout, the app over this user's local socket. Nothing but MCP
// goes to stdout; what it has to say goes to stderr (the AI app's log).
#include "AppLink.h"
#include "McpSession.h"
#include "McpWire.h"

#include "gigchain/core/Branding.h"

#include <QCoreApplication>
#include <QFile>
#include <QStandardPaths>
#include <QThread>

#include <cstdio>

using namespace gigchain;
using namespace Qt::StringLiterals;

namespace {

// Reads stdin on a thread of its own (a blocking read; Qt cannot watch a
// console on Windows) and hands each line to the main thread.
class StdinReader : public QThread
{
    Q_OBJECT

public:
    using QThread::QThread;

signals:
    void line(const QByteArray& line);

protected:
    void run() override
    {
        QFile in;
        if (!in.open(stdin, QIODevice::ReadOnly)) return;
        while (true) {
            const QByteArray read = in.readLine(mcp::kMaxLine + 2);
            if (read.isEmpty()) return; // the AI app closed it: done
            emit line(read);
        }
    }
};

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    QCoreApplication::setOrganizationName(branding::organization()); // (the app's own folders)
    QCoreApplication::setApplicationName(branding::name());
    QCoreApplication::setApplicationVersion(branding::version());

    QFile out;
    if (!out.open(stdout, QIODevice::WriteOnly)) {
        (void)std::fputs("The MCP bridge cannot write to its output\n", stderr); // (nowhere else to say it)
        return 1;
    }
    // (--socket and --tokens: the tests' own app and folder, never the player's.)
    const QStringList arguments = QCoreApplication::arguments();
    const auto option = [&arguments](const QString& name, const QString& fallback) {
        const qsizetype at = arguments.indexOf(name);
        return at >= 0 && at + 1 < arguments.size() ? arguments.at(at + 1) : fallback;
    };
    const QString tokens =
        option(u"--tokens"_s, QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + u"/ai-control"_s);
    mcp::AppLink link(tokens, option(u"--socket"_s, mcp::socketName()));
    mcp::McpSession session(
        [&link, &session](const QString& tool, const QJsonObject& arguments, const mcp::McpSession::Done& done) {
            link.setClientName(session.clientName());
            link.call(tool, arguments, done);
        },
        [&out](const QByteArray& line) {
            out.write(line);
            out.flush();
        });

    StdinReader reader;
    QObject::connect(&reader, &StdinReader::line, &app, [&session](const QByteArray& line) { session.handleLine(line); },
                     Qt::QueuedConnection);
    QObject::connect(&reader, &QThread::finished, &app, &QCoreApplication::quit, Qt::QueuedConnection);
    reader.start();
    const int code = QCoreApplication::exec();
    reader.wait(1000); // (blocked in a read when the app ends first: left to the process's end)
    return code;
}

#include "main.moc"
