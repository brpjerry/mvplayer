#include "core/SubtitleCodex.h"

#include "core/ChatGptTransport.h"
#include "core/Util.h"

#include <QDeadlineTimer>
#include <QJsonDocument>
#include <QProcess>

namespace SubtitleCodex {
namespace {
// Codex app-server speaks newline-delimited JSON-RPC over stdio. One turn
// per process, so no thread or conversation history is shared between songs.
class Session {
public:
    explicit Session(QString *error) : error(error) {}
    ~Session()
    {
        server.closeWriteChannel();
        if (server.state() != QProcess::NotRunning && !server.waitForFinished(2000)) {
            server.kill();
            server.waitForFinished(2000);
        }
    }

    bool start(const QString &dir, bool research)
    {
        QStringList args{"app-server", "--stdio", "--forced-login-method", "chatgpt", "-c",
                         research ? "web_search=\"live\"" : "web_search=\"disabled\""};
        for (const auto *feature : {"apps", "plugins", "hooks", "shell_tool", "multi_agent",
                                    "multi_agent_v2", "unified_exec"})
            args << "--disable" << feature;
        server.setWorkingDirectory(dir);
        server.setStandardErrorFile(QProcess::nullDevice());
        server.start(toolPath("codex"), args);
        if (!server.waitForStarted(10000)) {
            *error = "Could not start codex. Install the Codex CLI and sign in with ChatGPT.";
            return false;
        }
        call("initialize", {{"clientInfo", QJsonObject{{"name", "mvplayer"}, {"version", "1"}}}});
        if (!error->isEmpty()) return false;
        send({{"method", "initialized"}});
        const auto account = call("account/read", {{"refreshToken", false}}).value("account").toObject();
        if (error->isEmpty() && account.value("type") != "chatgpt")
            *error = "Sign in to Codex with ChatGPT first (codex login).";
        return error->isEmpty();
    }

    QJsonObject call(const QString &method, const QJsonObject &params)
    {
        if (!error->isEmpty()) return {};
        send({{"id", ++id}, {"method", method}, {"params", params}});
        while (error->isEmpty()) {
            const auto msg = receive();
            if (msg.value("id").toInt() != id) continue;
            if (msg.contains("error"))
                *error = "Codex rejected " + method + ": " + msg.value("error").toObject().value("message").toString().left(300);
            return msg.value("result").toObject();
        }
        return {};
    }

    QJsonObject answer(const QString &turnId, const QJsonObject &schema, bool research)
    {
        QString text;
        bool searched = false;
        while (error->isEmpty()) {
            const auto msg = receive();
            const auto params = msg.value("params").toObject();
            if (msg.value("method") == "item/completed" && params.value("turnId") == turnId) {
                const auto item = params.value("item").toObject();
                if (item.value("type") == "webSearch") searched = true;
                if (item.value("type") == "agentMessage") text = item.value("text").toString();
            }
            if (msg.value("method") != "turn/completed") continue;
            const auto turn = params.value("turn").toObject();
            if (turn.value("id") != turnId) continue;
            if (turn.value("status") != "completed") {
                *error = "Codex did not complete the request: " + turn.value("error").toObject().value("message").toString().left(300);
                return {};
            }
            if (research && !searched) {
                *error = "Codex returned an answer without searching. Retry without --research to skip this step.";
                return {};
            }
            const auto result = QJsonDocument::fromJson(text.toUtf8()).object();
            if (ChatGptTransport::matchesSchema(result, schema)) return result;
            *error = "Codex did not return the requested subtitle data.";
        }
        return {};
    }

private:
    void send(const QJsonObject &message)
    {
        const auto line = QJsonDocument(message).toJson(QJsonDocument::Compact) + '\n';
        if (server.write(line) != line.size()) *error = "Could not write to Codex.";
    }

    QJsonObject receive()
    {
        while (!deadline.hasExpired()) {
            if (server.bytesAvailable() > 16 * 1024 * 1024) {
                *error = "Codex message too large.";
                return {};
            }
            if (server.canReadLine()) {
                const auto msg = QJsonDocument::fromJson(server.readLine()).object();
                if (msg.isEmpty() || (msg.contains("id") && msg.contains("method"))) {
                    *error = "Unexpected Codex message or request for interaction.";
                    return {};
                }
                return msg;
            }
            if (!server.waitForReadyRead(int(deadline.remainingTime()))) break;
        }
        *error = deadline.hasExpired() ? "Codex timed out." : "Codex disconnected. Check your CLI version and sign-in.";
        return {};
    }

    QString *error;
    QProcess server;
    QDeadlineTimer deadline{300000};
    int id = 0;
};
}

QJsonObject ask(const QString &workDir, bool research, const QString &instructions,
                const QJsonArray &input, const QJsonObject &schema, QString *error)
{
    Session session(error);
    if (!session.start(workDir, research)) return {};
    // An empty MCP table merges with the user's configuration. Disable
    // each configured server explicitly for this thread instead.
    const auto config = session.call("config/read", {{"includeLayers", false}, {"excludeOrigins", true}})
                            .value("config").toObject();
    QJsonObject overrides;
    for (const auto &name : config.value("mcp_servers").toObject().keys())
        overrides.insert("mcp_servers." + name + ".enabled", false);
    const auto thread = session.call("thread/start", {{"model", model}, {"modelProvider", "openai"}, {"ephemeral", true},
        {"cwd", workDir}, {"sandbox", "read-only"}, {"approvalPolicy", "never"},
        {"config", overrides}, {"baseInstructions", instructions}});
    if (!error->isEmpty()) return {};
    const auto threadId = thread.value("thread").toObject().value("id").toString();
    if (thread.value("model") != model || threadId.isEmpty()) {
        *error = "Codex did not start a GPT-6.3-Astra thread.";
        return {};
    }
    const auto result = session.call("turn/start", {{"threadId", threadId}, {"model", model},
                                                     {"input", input}, {"outputSchema", schema}});
    const auto id = result.value("turn").toObject().value("id").toString();
    if (error->isEmpty() && id.isEmpty()) *error = "Codex did not start a turn.";
    return session.answer(id, schema, research);
}
}
