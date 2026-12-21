#include "components/AI/McpServer.h"
#include "components/AI/BacktestDataProvider.h"
#include "components/updateChecker.h"

#include <QHttpServer>
#include <QHttpServerRequest>
#include <QHttpServerResponse>
#include <QTcpServer>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRandomGenerator>
#include "components/AI/AiSettings.h"
#include <QUrl>
#include <QDebug>

namespace {

// JSON-RPC 2.0 error codes
constexpr int PARSE_ERROR = -32700;
constexpr int INVALID_REQUEST = -32600;
constexpr int METHOD_NOT_FOUND = -32601;
constexpr int INVALID_PARAMS = -32602;

const QStringList SUPPORTED_PROTOCOL_VERSIONS{"2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05"};
const char* SETTINGS_TOKEN_KEY = "mcpToken";

QString generateToken()
{
    QByteArray bytes(32, Qt::Uninitialized);
    QRandomGenerator::system()->generate(reinterpret_cast<quint32*>(bytes.data()),
                                         reinterpret_cast<quint32*>(bytes.data() + bytes.size()));
    return QString::fromLatin1(bytes.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals));
}

QHttpServerResponse jsonResponse(const QJsonValue& body, QHttpServerResponse::StatusCode status = QHttpServerResponse::StatusCode::Ok)
{
    const QByteArray data = body.isArray()
        ? QJsonDocument(body.toArray()).toJson(QJsonDocument::Compact)
        : QJsonDocument(body.toObject()).toJson(QJsonDocument::Compact);
    return QHttpServerResponse("application/json", data, status);
}

} // namespace

McpServer::McpServer(BacktestDataProvider* provider, QObject* parent)
    : QObject(parent), m_provider(provider)
{
    AI_SETTINGS;
    m_token = aiSettings.value(SETTINGS_TOKEN_KEY).toString();
    if (m_token.isEmpty()) {
        m_token = generateToken();
        aiSettings.setValue(SETTINGS_TOKEN_KEY, m_token);
    }
}

McpServer::~McpServer()
{
    blockSignals(true); // no runningChanged() notification during destruction
    stop();
}

bool McpServer::start(quint16 preferredPort)
{
    if (isRunning())
        return true;

    m_http = std::make_unique<QHttpServer>();

    m_http->route("/mcp", QHttpServerRequest::Method::Post, [this](const QHttpServerRequest& request) {
        return handlePost(request);
    });
    // No server-initiated SSE stream and no sessions: GET / DELETE are not supported (allowed by the spec)
    m_http->route("/mcp", QHttpServerRequest::Method::Get | QHttpServerRequest::Method::Delete,
                  [](const QHttpServerRequest&) {
        return QHttpServerResponse(QHttpServerResponse::StatusCode::MethodNotAllowed);
    });

    // Try the preferred port, then a few next ones (another instance may be running)
    for (quint16 port = preferredPort; port < preferredPort + 10; ++port) {
        auto* tcp = new QTcpServer(m_http.get());
        if (tcp->listen(QHostAddress::LocalHost, port) && m_http->bind(tcp)) {
            m_port = tcp->serverPort();
            m_lastError.clear();
            qInfo() << "MCP server listening on" << url();
            emit runningChanged(true);
            return true;
        }
        m_lastError = tcp->errorString();
        delete tcp;
    }

    qWarning() << "MCP server failed to start:" << m_lastError;
    m_http.reset();
    return false;
}

void McpServer::stop()
{
    if (!m_http)
        return;
    m_http.reset(); // Destroys the bound QTcpServer (child object) and closes connections
    const bool wasRunning = m_port != 0;
    m_port = 0;
    if (wasRunning)
        emit runningChanged(false);
}

QString McpServer::url() const
{
    return QString("http://127.0.0.1:%1/mcp").arg(m_port);
}

void McpServer::regenerateToken()
{
    m_token = generateToken();
    AI_SETTINGS;
    aiSettings.setValue(SETTINGS_TOKEN_KEY, m_token);
}

// ---------------------------------------------------------------------------
// Client configuration snippets
// ---------------------------------------------------------------------------

QJsonObject McpServer::claudeCodeMcpConfig() const
{
    return QJsonObject{
        {"mcpServers", QJsonObject{
            {SERVER_NAME, QJsonObject{
                {"type", "http"},
                {"url", url()},
                {"headers", QJsonObject{{"Authorization", "Bearer " + m_token}}},
            }},
        }},
    };
}

QString McpServer::claudeCodeAddCommand() const
{
    return QString("claude mcp add --transport http %1 %2 --header \"Authorization: Bearer %3\"")
        .arg(SERVER_NAME, url(), m_token);
}

QJsonObject McpServer::claudeDesktopConfig() const
{
    // Claude Desktop starts local servers through stdio: mcp-remote bridges stdio to our HTTP endpoint
    return QJsonObject{
        {"mcpServers", QJsonObject{
            {SERVER_NAME, QJsonObject{
                {"command", "npx"},
                {"args", QJsonArray{"-y", "mcp-remote", url(), "--header", "Authorization:${AUTH_HEADER}"}},
                {"env", QJsonObject{{"AUTH_HEADER", "Bearer " + m_token}}},
            }},
        }},
    };
}

// ---------------------------------------------------------------------------
// HTTP layer
// ---------------------------------------------------------------------------

bool McpServer::isAuthorized(const QHttpServerRequest& request) const
{
    const QByteArray header = request.value("Authorization").trimmed();
    return header == ("Bearer " + m_token).toUtf8();
}

bool McpServer::isOriginAllowed(const QHttpServerRequest& request) const
{
    const QByteArray origin = request.value("Origin");
    if (origin.isEmpty())
        return true; // Non-browser clients do not send Origin
    const QString host = QUrl(QString::fromUtf8(origin)).host();
    return host == "localhost" || host == "127.0.0.1" || host == "::1";
}

QHttpServerResponse McpServer::handlePost(const QHttpServerRequest& request)
{
    if (!isOriginAllowed(request))
        return QHttpServerResponse(QHttpServerResponse::StatusCode::Forbidden);

    if (!isAuthorized(request)) {
        return jsonResponse(rpcError(QJsonValue(), INVALID_REQUEST, "Unauthorized: missing or invalid bearer token"),
                            QHttpServerResponse::StatusCode::Unauthorized);
    }

    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(request.body(), &parseError);
    if (parseError.error != QJsonParseError::NoError)
        return jsonResponse(rpcError(QJsonValue(), PARSE_ERROR, parseError.errorString()),
                            QHttpServerResponse::StatusCode::BadRequest);

    QJsonValue response;
    if (doc.isArray()) {
        // JSON-RPC batch (protocol 2025-03-26)
        QJsonArray responses;
        for (const QJsonValue& message : doc.array()) {
            const QJsonValue r = handleMessage(message);
            if (!r.isNull())
                responses.append(r);
        }
        if (!responses.isEmpty())
            response = responses;
    } else {
        response = handleMessage(doc.object());
    }

    // Only notifications / responses were received
    if (response.isNull() || response.isUndefined())
        return QHttpServerResponse(QHttpServerResponse::StatusCode::Accepted);

    return jsonResponse(response);
}

// ---------------------------------------------------------------------------
// JSON-RPC layer
// ---------------------------------------------------------------------------

QJsonObject McpServer::rpcResult(const QJsonValue& id, const QJsonObject& result)
{
    return QJsonObject{{"jsonrpc", "2.0"}, {"id", id}, {"result", result}};
}

QJsonObject McpServer::rpcError(const QJsonValue& id, int code, const QString& message)
{
    return QJsonObject{{"jsonrpc", "2.0"}, {"id", id}, {"error", QJsonObject{{"code", code}, {"message", message}}}};
}

QJsonValue McpServer::handleMessage(const QJsonValue& messageValue)
{
    if (!messageValue.isObject())
        return rpcError(QJsonValue(), INVALID_REQUEST, "Invalid JSON-RPC message");

    const QJsonObject message = messageValue.toObject();
    const QString method = message.value("method").toString();

    // Responses from the client (we never send requests) and notifications get no reply
    if (method.isEmpty() || !message.contains("id")) {
        if (method == "notifications/initialized")
            qInfo() << "MCP client initialized";
        return QJsonValue();
    }

    return handleRequest(method, message.value("params").toObject(), message.value("id"));
}

QJsonObject McpServer::handleRequest(const QString& method, const QJsonObject& params, const QJsonValue& id)
{
    if (method == "initialize") {
        const QString requested = params.value("protocolVersion").toString();
        const QString version = SUPPORTED_PROTOCOL_VERSIONS.contains(requested) ? requested : SUPPORTED_PROTOCOL_VERSIONS.first();
        const QString clientName = params.value("clientInfo").toObject().value("name").toString();
        emit clientInitialized(clientName);

        return rpcResult(id, QJsonObject{
            {"protocolVersion", version},
            {"capabilities", QJsonObject{{"tools", QJsonObject{{"listChanged", false}}}}},
            {"serverInfo", QJsonObject{
                {"name", "fast-backtest-app"},
                {"title", "Fast Backtest App"},
                {"version", UpdateChecker::currentVersion()},
            }},
            {"instructions", BacktestDataProvider::serverInstructions()},
        });
    }

    if (method == "ping")
        return rpcResult(id, QJsonObject{});

    if (method == "tools/list")
        return rpcResult(id, QJsonObject{{"tools", m_provider->toolDefinitions()}});

    if (method == "tools/call") {
        if (!params.value("name").isString())
            return rpcError(id, INVALID_PARAMS, "tools/call requires a tool 'name'");
        return rpcResult(id, toolsCall(params));
    }

    // Optional capabilities we do not provide: answer with empty lists to be friendly
    if (method == "resources/list")
        return rpcResult(id, QJsonObject{{"resources", QJsonArray{}}});
    if (method == "prompts/list")
        return rpcResult(id, QJsonObject{{"prompts", QJsonArray{}}});

    return rpcError(id, METHOD_NOT_FOUND, QString("Method not found: %1").arg(method));
}

QJsonObject McpServer::toolsCall(const QJsonObject& params)
{
    const QString name = params.value("name").toString();
    const QJsonObject arguments = params.value("arguments").toObject();

    const BacktestDataProvider::ToolResult result = m_provider->callTool(name, arguments);
    emit toolCalled(name, arguments, result.isError);

    // Tool errors are reported in the result (isError) so that the model can see and correct them
    const QString text = result.isError
        ? result.errorMessage
        : QString::fromUtf8(QJsonDocument(result.data).toJson(QJsonDocument::Compact));

    return QJsonObject{
        {"content", QJsonArray{QJsonObject{{"type", "text"}, {"text", text}}}},
        {"isError", result.isError},
    };
}
