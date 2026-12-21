#pragma once

#include <QObject>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>
#include <memory>

class QHttpServer;
class QHttpServerRequest;
class QHttpServerResponse;
class QTcpServer;
class BacktestDataProvider;

/**
 * @brief Local Model Context Protocol (MCP) server exposing the last backtest results.
 *
 * Implements the MCP "Streamable HTTP" transport (JSON responses only, stateless)
 * on http://127.0.0.1:<port>/mcp, with JSON-RPC methods initialize, ping,
 * tools/list and tools/call. The tools themselves come from BacktestDataProvider.
 *
 * Security:
 *  - listens on the loopback interface only;
 *  - every request must carry "Authorization: Bearer <token>" (random token persisted in QSettings);
 *  - requests with a non-local Origin header are rejected (DNS rebinding protection).
 *
 * Any MCP client can connect: Claude Code (used by the "AI" tab, with the user's own
 * Claude subscription), Claude Desktop via a stdio bridge, or other MCP-capable tools.
 */
class McpServer : public QObject
{
    Q_OBJECT

public:
    static constexpr const char* SERVER_NAME = "backtest";
    static constexpr quint16 DEFAULT_PORT = 47821;

    explicit McpServer(BacktestDataProvider* provider, QObject* parent = nullptr);
    ~McpServer() override;

    /// Start listening (tries a few ports after the preferred one). Returns true on success.
    bool start(quint16 preferredPort = DEFAULT_PORT);
    void stop();

    bool isRunning() const { return m_port != 0; }
    quint16 port() const { return m_port; }
    QString url() const;
    QString token() const { return m_token; }
    QString lastError() const { return m_lastError; }

    /// Generate a new access token (existing clients must be reconfigured).
    void regenerateToken();

    /// Configuration snippets for MCP clients
    QJsonObject claudeCodeMcpConfig() const;     ///< {"mcpServers": {"backtest": {type, url, headers}}}
    QString claudeCodeAddCommand() const;        ///< `claude mcp add --transport http ...`
    QJsonObject claudeDesktopConfig() const;     ///< stdio bridge through mcp-remote

signals:
    void runningChanged(bool running);
    void toolCalled(const QString& toolName, const QJsonObject& arguments, bool isError);
    void clientInitialized(const QString& clientName);

private:
    QHttpServerResponse handlePost(const QHttpServerRequest& request);
    QJsonValue handleMessage(const QJsonValue& message);
    QJsonObject handleRequest(const QString& method, const QJsonObject& params, const QJsonValue& id);
    QJsonObject toolsCall(const QJsonObject& params);
    bool isAuthorized(const QHttpServerRequest& request) const;
    bool isOriginAllowed(const QHttpServerRequest& request) const;

    static QJsonObject rpcResult(const QJsonValue& id, const QJsonObject& result);
    static QJsonObject rpcError(const QJsonValue& id, int code, const QString& message);

    BacktestDataProvider* m_provider;
    std::unique_ptr<QHttpServer> m_http;
    quint16 m_port = 0;
    QString m_token;
    QString m_lastError;
};
