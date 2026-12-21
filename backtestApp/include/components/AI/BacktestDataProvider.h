#pragma once

#include <QString>
#include <QJsonObject>
#include <QJsonArray>
#include <QDateTime>
#include <functional>
#include <map>

struct BacktestResults;

namespace be { struct Date; struct TradeData; }

/**
 * @brief Exposes the data of the last backtest as a set of read-only "tools".
 *
 * This class is transport agnostic: it only knows how to describe its tools
 * (name, description, JSON schema) and how to execute them against the current
 * BacktestResults. It is used by McpServer (Model Context Protocol) so that
 * Claude can explore the backtest results on demand instead of receiving one
 * huge dump: overview, metrics, configuration, paginated/filterable trades,
 * breakdowns, equity curve & drawdowns, periodic returns and OHLCV prices.
 *
 * All methods must be called from the GUI thread (same thread as the views).
 */
class BacktestDataProvider
{
public:
    struct ToolResult {
        bool isError = false;
        QJsonObject data;       ///< Payload when !isError
        QString errorMessage;   ///< Human readable error when isError
    };

    BacktestDataProvider() = default;

    /// Set the results to expose (not owned). nullptr means "no backtest available".
    void setResults(const BacktestResults* results);
    bool hasResults() const { return m_results != nullptr; }

    /// Incremented each time new results are set: lets clients detect a new backtest.
    int revision() const { return m_revision; }

    /// Tool definitions in MCP format: [{name, title, description, inputSchema, annotations}]
    QJsonArray toolDefinitions() const;

    /// Execute a tool. Unknown tool or invalid arguments produce an error result.
    ToolResult callTool(const QString& name, const QJsonObject& arguments) const;

    /// Short instructions describing the data model, sent to MCP clients at initialization.
    static QString serverInstructions();

    // ---- Helpers shared with the UI ----
    static QString closeReasonToString(int closeReason);
    static QString formatDate(const be::Date& date);

private:
    using Handler = std::function<QJsonObject(const QJsonObject&)>;

    // Tool implementations (throw std::invalid_argument on bad arguments)
    QJsonObject toolOverview(const QJsonObject& args) const;
    QJsonObject toolPerformanceMetrics(const QJsonObject& args) const;
    QJsonObject toolStrategyConfig(const QJsonObject& args) const;
    QJsonObject toolTrades(const QJsonObject& args) const;
    QJsonObject toolTradeBreakdown(const QJsonObject& args) const;
    QJsonObject toolTradeStatistics(const QJsonObject& args) const;
    QJsonObject toolEquityCurve(const QJsonObject& args) const;
    QJsonObject toolPeriodicReturns(const QJsonObject& args) const;
    QJsonObject toolPriceData(const QJsonObject& args) const;

    QJsonObject tradeToJson(const be::TradeData& trade) const;
    size_t candleIndexAtOrAfter(const QDateTime& dt) const;

    const BacktestResults* m_results = nullptr;
    int m_revision = 0;
};
