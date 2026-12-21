#include "components/AI/BacktestDataProvider.h"

#include "components/backtestResults.h"
#include "components/Utils/SerializationUtils.hpp"
#include "ui/views/Stats/TradesTableModel.h"

#include <QJsonDocument>
#include <QStringList>
#include <algorithm>
#include <cmath>
#include <numeric>
#include <sstream>
#include <stdexcept>

namespace {

constexpr double EPS = 1e-9;

// ---------------------------------------------------------------------------
// JSON helpers
// ---------------------------------------------------------------------------

/// Rounded JSON number; NaN/Inf become null (JSON has no representation for them).
QJsonValue num(double value, int decimals = 6)
{
    if (!std::isfinite(value))
        return QJsonValue();
    const double factor = std::pow(10.0, decimals);
    return std::round(value * factor) / factor;
}

QDateTime toQDateTime(const be::Date& date)
{
    // Reuse the conversion already used by the trades table
    return TradesTableModel::dateToQDateTime(date);
}

QJsonValue isoDate(const be::Date& date)
{
    QDateTime dt = toQDateTime(date);
    if (!dt.isValid())
        return QJsonValue();
    return dt.toString(Qt::ISODate);
}

be::Date fromQDateTime(const QDateTime& dt)
{
    return be::Date(dt.date().year(), dt.date().month(), dt.date().day(),
                    dt.time().hour(), dt.time().minute(), dt.time().second());
}

QDateTime parseDateArg(const QJsonObject& args, const QString& key)
{
    if (!args.contains(key) || args.value(key).isNull())
        return QDateTime();
    const QString text = args.value(key).toString().trimmed();
    QDateTime dt = QDateTime::fromString(text, Qt::ISODate);
    if (!dt.isValid())
        dt = QDateTime(QDate::fromString(text, "yyyy-MM-dd"), QTime(0, 0));
    if (!dt.isValid())
        throw std::invalid_argument(QString("Invalid date for '%1': '%2' (expected ISO 8601, e.g. 2024-03-15 or 2024-03-15T14:30:00)")
                                        .arg(key, text).toStdString());
    return dt;
}

int intArg(const QJsonObject& args, const QString& key, int defaultValue, int minValue, int maxValue)
{
    if (!args.contains(key) || args.value(key).isNull())
        return defaultValue;
    const QJsonValue v = args.value(key);
    if (!v.isDouble())
        throw std::invalid_argument(QString("'%1' must be an integer").arg(key).toStdString());
    return std::clamp(static_cast<int>(v.toDouble()), minValue, maxValue);
}

QString stringArg(const QJsonObject& args, const QString& key, const QString& defaultValue,
                  const QStringList& allowed = {})
{
    if (!args.contains(key) || args.value(key).isNull())
        return defaultValue;
    const QString value = args.value(key).toString().trimmed().toLower();
    if (!allowed.isEmpty() && !allowed.contains(value))
        throw std::invalid_argument(QString("'%1' must be one of: %2").arg(key, allowed.join(", ")).toStdString());
    return value;
}

// ---------------------------------------------------------------------------
// Trade helpers
// ---------------------------------------------------------------------------

QString sideOf(const be::TradeData& t) { return t.wasShort() ? "short" : "long"; }

QString outcomeOf(const be::TradeData& t)
{
    if (t.pl > EPS) return "win";
    if (t.pl < -EPS) return "loss";
    return "breakeven";
}

double durationMinutes(const be::TradeData& t)
{
    // QDateTime is used instead of be::Date::operator- which approximates months to 30 days
    const QDateTime entry = toQDateTime(t.entryDate);
    const QDateTime exit = toQDateTime(t.exitDate);
    if (!entry.isValid() || !exit.isValid())
        return 0.0;
    return entry.secsTo(exit) / 60.0;
}

/// P&L expressed in multiples of the initial risk (distance to the initial stop loss).
double rMultiple(const be::TradeData& t)
{
    const double risk = std::fabs(t.entryPrice - t.initialSlPrice) * std::fabs(t.size);
    if (t.initialSlPrice <= 0.0 || risk < EPS)
        return std::numeric_limits<double>::quiet_NaN();
    return t.pl / risk;
}

QString durationBucket(double minutes)
{
    if (minutes < 5) return "a. < 5 min";
    if (minutes < 15) return "b. 5-15 min";
    if (minutes < 60) return "c. 15-60 min";
    if (minutes < 240) return "d. 1-4 h";
    if (minutes < 1440) return "e. 4-24 h";
    if (minutes < 10080) return "f. 1-7 days";
    return "g. > 7 days";
}

/// Aggregated statistics over a group of trades.
struct TradeAggregate {
    int count = 0, wins = 0, losses = 0, breakeven = 0;
    double totalPl = 0, totalPlPct = 0, grossProfit = 0, grossLoss = 0, totalMinutes = 0, commissions = 0;

    void add(const be::TradeData& t)
    {
        ++count;
        totalPl += t.pl;
        totalPlPct += t.plPercent;
        totalMinutes += durationMinutes(t);
        commissions += t.commissions;
        const QString outcome = outcomeOf(t);
        if (outcome == "win") { ++wins; grossProfit += t.pl; }
        else if (outcome == "loss") { ++losses; grossLoss += -t.pl; }
        else ++breakeven;
    }

    QJsonObject toJson() const
    {
        QJsonObject o;
        o["trades"] = count;
        o["wins"] = wins;
        o["losses"] = losses;
        o["breakeven"] = breakeven;
        o["win_rate_pct"] = count ? num(100.0 * wins / count, 2) : QJsonValue();
        o["total_pl"] = num(totalPl, 2);
        o["avg_pl"] = count ? num(totalPl / count, 2) : QJsonValue();
        o["avg_pl_percent"] = count ? num(totalPlPct / count, 4) : QJsonValue();
        o["profit_factor"] = grossLoss > EPS ? num(grossProfit / grossLoss, 3) : QJsonValue();
        o["avg_duration_minutes"] = count ? num(totalMinutes / count, 1) : QJsonValue();
        o["commissions"] = num(commissions, 2);
        return o;
    }
};

double percentile(std::vector<double> sorted, double p)
{
    if (sorted.empty()) return std::numeric_limits<double>::quiet_NaN();
    const double pos = p * (sorted.size() - 1);
    const size_t lo = static_cast<size_t>(std::floor(pos));
    const size_t hi = static_cast<size_t>(std::ceil(pos));
    return sorted[lo] + (sorted[hi] - sorted[lo]) * (pos - lo);
}

// ---------------------------------------------------------------------------
// Schema helpers
// ---------------------------------------------------------------------------

QJsonObject prop(const QString& type, const QString& description)
{
    return QJsonObject{{"type", type}, {"description", description}};
}

QJsonObject enumProp(const QStringList& values, const QString& description)
{
    QJsonObject p = prop("string", description);
    p["enum"] = QJsonArray::fromStringList(values);
    return p;
}

QJsonObject intProp(const QString& description, int minimum, int maximum, int defaultValue)
{
    QJsonObject p = prop("integer", description);
    p["minimum"] = minimum;
    p["maximum"] = maximum;
    p["default"] = defaultValue;
    return p;
}

QJsonObject objectSchema(const QJsonObject& properties = {})
{
    return QJsonObject{{"type", "object"}, {"properties", properties}, {"additionalProperties", false}};
}

QJsonObject toolDef(const QString& name, const QString& title, const QString& description,
                    const QJsonObject& inputSchema)
{
    return QJsonObject{
        {"name", name},
        {"title", title},
        {"description", description},
        {"inputSchema", inputSchema},
        {"annotations", QJsonObject{{"readOnlyHint", true}, {"openWorldHint", false}}},
    };
}

} // namespace

// ===========================================================================
// Public API
// ===========================================================================

void BacktestDataProvider::setResults(const BacktestResults* results)
{
    m_results = results;
    ++m_revision;
}

QString BacktestDataProvider::closeReasonToString(int closeReason)
{
    switch (static_cast<be::CloseReason>(closeReason)) {
        case be::CloseReason::TakeProfit: return "take_profit";
        case be::CloseReason::StopLoss: return "stop_loss";
        case be::CloseReason::BreakEven: return "break_even";
        case be::CloseReason::ManualClose: return "manual";
        default: return "unknown";
    }
}

QString BacktestDataProvider::formatDate(const be::Date& date)
{
    return toQDateTime(date).toString(Qt::ISODate);
}

QString BacktestDataProvider::serverInstructions()
{
    return QStringLiteral(
        "This server exposes the results of the last backtest run in Fast Backtest App "
        "(a C++ trading strategy backtester). All tools are read-only.\n"
        "Recommended workflow: start with get_backtest_overview, then get_performance_metrics and "
        "get_strategy_config to understand what was tested. Use get_trade_statistics and "
        "get_trade_breakdown to find where the edge comes from (side, close reason, hour, weekday, "
        "month, duration...), get_equity_curve for drawdowns and regime changes, get_periodic_returns "
        "for consistency over time, and get_trades / get_price_data to inspect individual trades.\n"
        "Conventions: dates are ISO 8601 in the data's own timezone; *_pct and *_percent values are "
        "percentages; pl values are in account currency; spread is per mille of price. "
        "Results are paginated and downsampled: prefer aggregated tools over dumping every trade.");
}

QJsonArray BacktestDataProvider::toolDefinitions() const
{
    const QStringList sides{"long", "short"};
    const QStringList closeReasons{"take_profit", "stop_loss", "break_even", "manual", "unknown"};
    const QStringList outcomes{"win", "loss", "breakeven"};

    QJsonArray tools;

    tools.append(toolDef(
        "get_backtest_overview", "Backtest overview",
        "Summary of the last backtest: instrument, timeframe, tested period, engine settings "
        "(capital, spread, commission, leverage), strategies used and headline metrics. Call this first.",
        objectSchema()));

    tools.append(toolDef(
        "get_performance_metrics", "Performance metrics",
        "All performance statistics computed by the backtest engine, grouped by category: returns "
        "(total, annualized, CAGR, buy & hold), risk ratios (Sharpe, Sortino, Calmar, Omega, alpha, beta), "
        "drawdowns (max/avg depth and duration, Ulcer index), trade statistics (counts by close reason, "
        "best/worst/avg trade, profit factor, expectancy, SQN, Kelly) and return distribution (skewness, kurtosis).",
        objectSchema()));

    tools.append(toolDef(
        "get_strategy_config", "Strategy configuration",
        "Full configuration used for the backtest: general engine parameters and, for each strategy, its "
        "entry/exit filters (buy, sell, resale, rebuy), trading hours and days, stop-loss / take-profit "
        "methods and parameters, position sizing, break-even, daily limits and optional Lua script.",
        objectSchema({{"strategy_index", prop("integer", "Only return the strategy at this index (0-based). Omit for all.")}})));

    QJsonObject tradesProps{
        {"offset", intProp("Index of the first trade to return after filtering and sorting.", 0, 10000000, 0)},
        {"limit", intProp("Maximum number of trades to return.", 1, 500, 50)},
        {"side", enumProp(sides, "Only long or short trades.")},
        {"close_reason", enumProp(closeReasons, "Only trades closed for this reason.")},
        {"outcome", enumProp(outcomes, "Only winning, losing or breakeven trades (by P&L sign).")},
        {"tag", prop("string", "Only trades with this exact tag.")},
        {"from", prop("string", "Only trades entered at or after this ISO 8601 date/time.")},
        {"to", prop("string", "Only trades entered at or before this ISO 8601 date/time.")},
        {"sort_by", enumProp({"entry_date", "pl", "pl_percent", "duration", "r_multiple"}, "Sort key (default entry_date).")},
        {"order", enumProp({"asc", "desc"}, "Sort order (default asc).")},
    };
    tools.append(toolDef(
        "get_trades", "List trades",
        "Paginated, filterable and sortable list of closed trades with entry/exit dates and prices, size, "
        "stop-loss / take-profit levels, close reason, P&L, P&L %, R multiple, duration and commissions. "
        "Use sort_by=pl with order=asc/desc to get the worst/best trades.",
        objectSchema(tradesProps)));

    tools.append(toolDef(
        "get_trade_breakdown", "Trade breakdown",
        "Groups trades by a dimension and returns, for each group: count, wins, losses, win rate, total and "
        "average P&L, average P&L %, profit factor, average duration. Time dimensions use the entry date. "
        "Ideal to find in which conditions the strategy wins or loses.",
        [&]() {
            QJsonObject schema = objectSchema({
                {"group_by", enumProp({"side", "close_reason", "outcome", "hour_of_day", "day_of_week",
                                       "month_of_year", "year", "year_month", "tag", "duration"},
                                      "Dimension used to group trades.")},
                {"side", enumProp(sides, "Optional: restrict to long or short trades before grouping.")},
            });
            schema["required"] = QJsonArray{"group_by"};
            return schema;
        }()));

    tools.append(toolDef(
        "get_trade_statistics", "Trade statistics",
        "Distribution statistics over all trades: average win/loss, payoff ratio, largest win/loss, "
        "longest winning/losing streaks, P&L % percentiles and histogram, R-multiple statistics, "
        "commissions, long vs short summary.",
        objectSchema({{"histogram_bins", intProp("Number of bins for the P&L % histogram.", 5, 100, 20)}})));

    tools.append(toolDef(
        "get_equity_curve", "Equity curve and drawdowns",
        "Downsampled equity curve (date, equity, drawdown %) and the largest drawdown periods "
        "(peak, trough, recovery dates, depth, duration).",
        objectSchema({
            {"max_points", intProp("Maximum number of equity points returned.", 10, 2000, 200)},
            {"top_drawdowns", intProp("Number of largest drawdowns to describe.", 0, 50, 5)},
        })));

    tools.append(toolDef(
        "get_periodic_returns", "Periodic returns",
        "Realized P&L and return % per day, week, month or year (trades attributed to their exit date), "
        "with trade count and win rate per period, plus consistency statistics (positive/negative periods, "
        "best/worst, average, standard deviation).",
        objectSchema({{"period", enumProp({"day", "week", "month", "year"}, "Aggregation period (default month).")}})));

    tools.append(toolDef(
        "get_price_data", "Price data (OHLCV)",
        "Market candles (OHLCV) used by the backtest, either around a given trade (trade_id) or for a date "
        "range (from/to). Large ranges are aggregated into bigger candles to respect max_bars.",
        objectSchema({
            {"trade_id", prop("integer", "Return the candles around this trade (see get_trades ids).")},
            {"bars_before", intProp("With trade_id: number of candles before the entry.", 0, 1000, 30)},
            {"bars_after", intProp("With trade_id: number of candles after the exit.", 0, 1000, 30)},
            {"from", prop("string", "Start of the range (ISO 8601), when trade_id is not given.")},
            {"to", prop("string", "End of the range (ISO 8601), when trade_id is not given.")},
            {"max_bars", intProp("Maximum number of candles returned (aggregated beyond).", 10, 2000, 300)},
        })));

    return tools;
}

BacktestDataProvider::ToolResult BacktestDataProvider::callTool(const QString& name, const QJsonObject& arguments) const
{
    static const std::map<QString, QJsonObject (BacktestDataProvider::*)(const QJsonObject&) const> handlers{
        {"get_backtest_overview", &BacktestDataProvider::toolOverview},
        {"get_performance_metrics", &BacktestDataProvider::toolPerformanceMetrics},
        {"get_strategy_config", &BacktestDataProvider::toolStrategyConfig},
        {"get_trades", &BacktestDataProvider::toolTrades},
        {"get_trade_breakdown", &BacktestDataProvider::toolTradeBreakdown},
        {"get_trade_statistics", &BacktestDataProvider::toolTradeStatistics},
        {"get_equity_curve", &BacktestDataProvider::toolEquityCurve},
        {"get_periodic_returns", &BacktestDataProvider::toolPeriodicReturns},
        {"get_price_data", &BacktestDataProvider::toolPriceData},
    };

    ToolResult result;
    auto it = handlers.find(name);
    if (it == handlers.end()) {
        result.isError = true;
        result.errorMessage = QString("Unknown tool: %1").arg(name);
        return result;
    }
    if (!m_results) {
        result.isError = true;
        result.errorMessage = "No backtest results are available yet. Ask the user to run a backtest "
                              "(or load a saved result) in Fast Backtest App, then try again.";
        return result;
    }

    try {
        result.data = (this->*(it->second))(arguments);
    } catch (const std::exception& e) {
        result.isError = true;
        result.errorMessage = QString::fromUtf8(e.what());
    }
    return result;
}

// ===========================================================================
// Tools
// ===========================================================================

QJsonObject BacktestDataProvider::toolOverview(const QJsonObject&) const
{
    const BacktestResults& r = *m_results;
    const be::Stats& s = r.stats;
    const GeneralParamsConfig& g = r.generalConfig;

    QJsonObject market{
        {"symbol", QString::fromStdString(g.symbol)},
        {"interval", QString::fromStdString(g.interval)},
        {"period", QString::fromStdString(g.period)},
        {"end_date", g.endDate.isValid() ? QJsonValue(g.endDate.toString(Qt::ISODate)) : QJsonValue()},
    };

    QJsonObject period{
        {"start", isoDate(s.start)},
        {"end", isoDate(s.end)},
        {"duration_days", num(s.duration.toDays(), 1)},
        {"candles", static_cast<qint64>(r.candles.size())},
    };
    if (!r.candles.empty()) {
        const double firstClose = r.candles.front().close;
        const double lastClose = r.candles.back().close;
        period["first_candle"] = isoDate(r.candles.front().date);
        period["last_candle"] = isoDate(r.candles.back().date);
        period["first_close"] = num(firstClose);
        period["last_close"] = num(lastClose);
        period["price_change_pct"] = firstClose > EPS ? num(100.0 * (lastClose - firstClose) / firstClose, 2) : QJsonValue();
    }

    QJsonObject engine{
        {"initial_cash", num(g.cash, 2)},
        {"spread_per_mille", num(g.spread)},
        {"spread_entry_ratio", num(g.spreadEntryRatio)},
        {"commission", num(g.commission)},
        {"leverage_limit", num(g.leverage_limit)},
        {"position_mode", g.positionMode == be::PositionMode::Hedging ? "hedging" : "netting"},
        {"trade_on_close", g.tradeOnClose},
        {"execute_limit_on_limit_price", g.executeLimitOnLimitPrice},
        {"execute_stop_on_open", g.executeStopOnOpen},
        {"min_position_step", num(g.minPositionStep)},
        {"finalize_trades", g.finalizeTrades},
        {"reset_indicators_on_new_day", g.resetIndicatorsOnNewDay},
    };

    QJsonArray strategies;
    for (size_t i = 0; i < r.strategyConfigs.size(); ++i) {
        const StrategyConfig& c = r.strategyConfigs[i];
        strategies.append(QJsonObject{
            {"index", static_cast<int>(i)},
            {"name", QString::fromStdString(c.name)},
            {"buy_filters", static_cast<int>(c.buyFilters.size())},
            {"sell_filters", static_cast<int>(c.sellFilters.size())},
            {"resale_filters", static_cast<int>(c.resaleFilters.size())},
            {"rebuy_filters", static_cast<int>(c.rebuyFilters.size())},
            {"uses_lua_script", c.use_lua_script},
        });
    }

    TradeAggregate all;
    for (const auto& t : s.trades) all.add(t);

    QJsonObject headline{
        {"equity_initial", num(s.equityInitial, 2)},
        {"equity_final", num(s.equityFinal, 2)},
        {"return_pct", num(s.returnPct, 2)},
        {"buy_hold_return_pct", num(s.buyHoldReturnPct, 2)},
        {"cagr_pct", num(s.cagrPct, 2)},
        {"max_drawdown_pct", num(s.maxDrawdownPct, 2)},
        {"sharpe_ratio", num(s.sharpeRatio, 3)},
        {"sortino_ratio", num(s.sortinoRatio, 3)},
        {"profit_factor", num(s.profitFactor, 3)},
        {"expectancy_pct", num(s.expectancyPct, 4)},
        {"num_trades", static_cast<int>(s.numTrades)},
        {"win_rate_pct", all.toJson().value("win_rate_pct")},
        {"exposure_time_pct", num(s.exposureTimePct, 2)},
    };

    return QJsonObject{
        {"backtest_revision", m_revision},
        {"market", market},
        {"period", period},
        {"engine_settings", engine},
        {"strategies", strategies},
        {"headline_metrics", headline},
        {"user_markers_on_chart", static_cast<int>(r.userMarkers.size())},
    };
}

QJsonObject BacktestDataProvider::toolPerformanceMetrics(const QJsonObject&) const
{
    const be::Stats& s = m_results->stats;

    auto duration = [](const be::Duration& d) {
        return QJsonObject{{"days", num(d.toDays(), 3)}, {"text", QString::fromStdString(d.toString())}};
    };

    return QJsonObject{
        {"time", QJsonObject{
            {"start", isoDate(s.start)},
            {"end", isoDate(s.end)},
            {"duration", duration(s.duration)},
            {"exposure_time_pct", num(s.exposureTimePct, 2)},
        }},
        {"equity", QJsonObject{
            {"initial", num(s.equityInitial, 2)},
            {"final", num(s.equityFinal, 2)},
            {"peak", num(s.equityPeak, 2)},
        }},
        {"returns", QJsonObject{
            {"return_pct", num(s.returnPct, 3)},
            {"return_annualized_pct", num(s.returnAnnPct, 3)},
            {"cagr_pct", num(s.cagrPct, 3)},
            {"volatility_annualized_pct", num(s.volatilityAnnPct, 3)},
            {"buy_hold_return_pct", num(s.buyHoldReturnPct, 3)},
            {"buy_hold_cagr_pct", num(s.buyHoldCagrPct, 3)},
        }},
        {"risk_ratios", QJsonObject{
            {"sharpe", num(s.sharpeRatio, 4)},
            {"sortino", num(s.sortinoRatio, 4)},
            {"calmar", num(s.calmarRatio, 4)},
            {"omega", num(s.omegaRatio, 4)},
            {"alpha_pct", num(s.alphaPct, 4)},
            {"beta", num(s.beta, 4)},
        }},
        {"drawdown", QJsonObject{
            {"max_drawdown_pct", num(s.maxDrawdownPct, 3)},
            {"avg_drawdown_pct", num(s.avgDrawdownPct, 3)},
            {"max_drawdown_duration", duration(s.maxDrawdownDuration)},
            {"avg_drawdown_duration", duration(s.avgDrawdownDuration)},
            {"ulcer_index", num(s.ulcerIndex, 4)},
            {"ulcer_performance_index", num(s.ulcerPerformanceIndex, 4)},
        }},
        {"trades", QJsonObject{
            {"num_trades", static_cast<int>(s.numTrades)},
            {"trades_per_day", num(s.tradesPerDay, 3)},
            {"take_profit", QJsonObject{{"count", static_cast<int>(s.numTPTrades)}, {"pct", num(s.pctTPTrades, 2)}}},
            {"stop_loss", QJsonObject{{"count", static_cast<int>(s.numSLTrades)}, {"pct", num(s.pctSLTrades, 2)}}},
            {"break_even", QJsonObject{{"count", static_cast<int>(s.numBETrades)}, {"pct", num(s.pctBETrades, 2)}}},
            {"manual", QJsonObject{{"count", static_cast<int>(s.numManualTrades)}, {"pct", num(s.pctManualTrades, 2)}}},
            {"unknown", QJsonObject{{"count", static_cast<int>(s.numUnknownTrades)}, {"pct", num(s.pctUnknownTrades, 2)}}},
            {"best_trade_pct", num(s.bestTradePct, 4)},
            {"worst_trade_pct", num(s.worstTradePct, 4)},
            {"avg_trade_pct", num(s.avgTradePct, 4)},
            {"max_trade_duration", duration(s.maxTradeDuration)},
            {"avg_trade_duration", duration(s.avgTradeDuration)},
            {"profit_factor", num(s.profitFactor, 4)},
            {"gross_profit", num(s.grossProfit, 2)},
            {"gross_loss", num(s.grossLoss, 2)},
            {"expectancy_pct", num(s.expectancyPct, 4)},
            {"sqn", num(s.sqn, 4)},
            {"kelly_criterion", num(s.kellyCriterion, 4)},
            {"avg_mae", num(s.avgMAE, 6)},
            {"max_mae", num(s.maxMAE, 6)},
        }},
        {"return_distribution", QJsonObject{
            {"skewness", num(s.skewness, 4)},
            {"kurtosis", num(s.kurtosis, 4)},
        }},
    };
}

QJsonObject BacktestDataProvider::toolStrategyConfig(const QJsonObject& args) const
{
    const BacktestResults& r = *m_results;
    std::vector<StrategyConfig> strategies = r.strategyConfigs;

    if (args.contains("strategy_index") && !args.value("strategy_index").isNull()) {
        const int index = args.value("strategy_index").toInt(-1);
        if (index < 0 || index >= static_cast<int>(strategies.size()))
            throw std::invalid_argument(QString("strategy_index out of range (0..%1)")
                                            .arg(static_cast<int>(strategies.size()) - 1).toStdString());
        strategies = {strategies[static_cast<size_t>(index)]};
    }

    // Reuse the cereal JSON serialization already used for profiles
    std::ostringstream os;
    {
        cereal::JSONOutputArchive archive(os, cereal::JSONOutputArchive::Options::NoIndent());
        archive(cereal::make_nvp("general_params", r.generalConfig),
                cereal::make_nvp("strategies", strategies));
    }

    QJsonParseError error;
    QJsonDocument doc = QJsonDocument::fromJson(QByteArray::fromStdString(os.str()), &error);
    if (error.error != QJsonParseError::NoError || !doc.isObject())
        throw std::runtime_error("Unable to serialize the strategy configuration");

    QJsonObject result = doc.object();
    result["notes"] = "Enum fields are serialized as integers. trading_days_array: index 0 = Monday ... 6 = Sunday. "
                      "Spread is expressed per mille of price.";
    return result;
}

QJsonObject BacktestDataProvider::tradeToJson(const be::TradeData& t) const
{
    return QJsonObject{
        {"id", t.id},
        {"side", sideOf(t)},
        {"size", num(t.size)},
        {"entry_date", isoDate(t.entryDate)},
        {"entry_price", num(t.entryPrice)},
        {"exit_date", isoDate(t.exitDate)},
        {"exit_price", num(t.exitPrice)},
        {"duration_minutes", num(durationMinutes(t), 1)},
        {"close_reason", closeReasonToString(static_cast<int>(t.closeReason))},
        {"pl", num(t.pl, 2)},
        {"pl_percent", num(t.plPercent, 4)},
        {"r_multiple", num(rMultiple(t), 3)},
        {"commissions", num(t.commissions, 2)},
        {"initial_sl", t.initialSlPrice > 0 ? num(t.initialSlPrice) : QJsonValue()},
        {"last_sl", t.lastSlPrice > 0 ? num(t.lastSlPrice) : QJsonValue()},
        {"tp", t.tpPrice > 0 ? num(t.tpPrice) : QJsonValue()},
        {"break_even_triggered", t.isBreakEven},
        {"tag", QString::fromStdString(t.tag)},
    };
}

QJsonObject BacktestDataProvider::toolTrades(const QJsonObject& args) const
{
    const auto& trades = m_results->stats.trades;

    const int offset = intArg(args, "offset", 0, 0, 10000000);
    const int limit = intArg(args, "limit", 50, 1, 500);
    const QString side = stringArg(args, "side", "", {"long", "short"});
    const QString closeReason = stringArg(args, "close_reason", "", {"take_profit", "stop_loss", "break_even", "manual", "unknown"});
    const QString outcome = stringArg(args, "outcome", "", {"win", "loss", "breakeven"});
    const QString sortBy = stringArg(args, "sort_by", "entry_date", {"entry_date", "pl", "pl_percent", "duration", "r_multiple"});
    const QString order = stringArg(args, "order", "asc", {"asc", "desc"});
    const QString tag = args.value("tag").toString();
    const QDateTime from = parseDateArg(args, "from");
    const QDateTime to = parseDateArg(args, "to");

    std::vector<const be::TradeData*> selected;
    selected.reserve(trades.size());
    for (const auto& t : trades) {
        if (!side.isEmpty() && sideOf(t) != side) continue;
        if (!closeReason.isEmpty() && closeReasonToString(static_cast<int>(t.closeReason)) != closeReason) continue;
        if (!outcome.isEmpty() && outcomeOf(t) != outcome) continue;
        if (!tag.isEmpty() && QString::fromStdString(t.tag) != tag) continue;
        if (from.isValid() || to.isValid()) {
            const QDateTime entry = toQDateTime(t.entryDate);
            if (from.isValid() && entry < from) continue;
            if (to.isValid() && entry > to) continue;
        }
        selected.push_back(&t);
    }

    auto key = [&](const be::TradeData* t) -> double {
        if (sortBy == "pl") return t->pl;
        if (sortBy == "pl_percent") return t->plPercent;
        if (sortBy == "duration") return durationMinutes(*t);
        if (sortBy == "r_multiple") {
            const double r = rMultiple(*t);
            return std::isfinite(r) ? r : -std::numeric_limits<double>::max();
        }
        return toQDateTime(t->entryDate).toSecsSinceEpoch();
    };
    std::stable_sort(selected.begin(), selected.end(), [&](const be::TradeData* a, const be::TradeData* b) {
        return order == "desc" ? key(a) > key(b) : key(a) < key(b);
    });

    QJsonArray rows;
    for (size_t i = static_cast<size_t>(offset); i < selected.size() && rows.size() < limit; ++i)
        rows.append(tradeToJson(*selected[i]));

    const int nextOffset = offset + static_cast<int>(rows.size());
    return QJsonObject{
        {"total_trades", static_cast<qint64>(trades.size())},
        {"matching_trades", static_cast<qint64>(selected.size())},
        {"offset", offset},
        {"returned", static_cast<int>(rows.size())},
        {"next_offset", nextOffset < static_cast<int>(selected.size()) ? QJsonValue(nextOffset) : QJsonValue()},
        {"trades", rows},
    };
}

QJsonObject BacktestDataProvider::toolTradeBreakdown(const QJsonObject& args) const
{
    const QString groupBy = stringArg(args, "group_by", "",
        {"side", "close_reason", "outcome", "hour_of_day", "day_of_week", "month_of_year", "year", "year_month", "tag", "duration"});
    if (groupBy.isEmpty())
        throw std::invalid_argument("'group_by' is required");
    const QString side = stringArg(args, "side", "", {"long", "short"});

    static const QStringList weekdays{"", "1-Monday", "2-Tuesday", "3-Wednesday", "4-Thursday", "5-Friday", "6-Saturday", "7-Sunday"};

    std::map<QString, TradeAggregate> groups;
    for (const auto& t : m_results->stats.trades) {
        if (!side.isEmpty() && sideOf(t) != side) continue;

        const QDateTime entry = toQDateTime(t.entryDate);
        QString key;
        if (groupBy == "side") key = sideOf(t);
        else if (groupBy == "close_reason") key = closeReasonToString(static_cast<int>(t.closeReason));
        else if (groupBy == "outcome") key = outcomeOf(t);
        else if (groupBy == "hour_of_day") key = QString("%1h").arg(entry.time().hour(), 2, 10, QChar('0'));
        else if (groupBy == "day_of_week") key = weekdays.value(entry.date().dayOfWeek(), "unknown");
        else if (groupBy == "month_of_year") key = QString("%1").arg(entry.date().month(), 2, 10, QChar('0'));
        else if (groupBy == "year") key = QString::number(entry.date().year());
        else if (groupBy == "year_month") key = entry.toString("yyyy-MM");
        else if (groupBy == "tag") key = t.tag.empty() ? QString("(no tag)") : QString::fromStdString(t.tag);
        else if (groupBy == "duration") key = durationBucket(durationMinutes(t));

        groups[key].add(t);
    }

    QJsonArray rows;
    for (const auto& [key, agg] : groups) {
        QJsonObject row = agg.toJson();
        row["group"] = key;
        rows.append(row);
    }

    return QJsonObject{
        {"group_by", groupBy},
        {"side_filter", side.isEmpty() ? QJsonValue() : QJsonValue(side)},
        {"groups", rows},
    };
}

QJsonObject BacktestDataProvider::toolTradeStatistics(const QJsonObject& args) const
{
    const auto& trades = m_results->stats.trades;
    const int bins = intArg(args, "histogram_bins", 20, 5, 100);

    TradeAggregate all, longs, shorts;
    double largestWin = 0, largestLoss = 0;
    int maxWinStreak = 0, maxLossStreak = 0, winStreak = 0, lossStreak = 0;
    int breakEvenTriggered = 0;
    std::vector<double> plPct, rMultiples;
    plPct.reserve(trades.size());

    // Streaks are computed in chronological order of exit
    std::vector<const be::TradeData*> chronological;
    chronological.reserve(trades.size());
    for (const auto& t : trades) chronological.push_back(&t);
    std::stable_sort(chronological.begin(), chronological.end(), [](const be::TradeData* a, const be::TradeData* b) {
        return a->exitDate < b->exitDate;
    });

    for (const be::TradeData* t : chronological) {
        all.add(*t);
        (t->wasShort() ? shorts : longs).add(*t);
        largestWin = std::max(largestWin, t->pl);
        largestLoss = std::min(largestLoss, t->pl);
        if (t->isBreakEven) ++breakEvenTriggered;
        plPct.push_back(t->plPercent);
        const double r = rMultiple(*t);
        if (std::isfinite(r)) rMultiples.push_back(r);

        const QString outcome = outcomeOf(*t);
        if (outcome == "win") { ++winStreak; lossStreak = 0; }
        else if (outcome == "loss") { ++lossStreak; winStreak = 0; }
        else { winStreak = 0; lossStreak = 0; }
        maxWinStreak = std::max(maxWinStreak, winStreak);
        maxLossStreak = std::max(maxLossStreak, lossStreak);
    }

    const double avgWin = all.wins ? all.grossProfit / all.wins : 0.0;
    const double avgLoss = all.losses ? all.grossLoss / all.losses : 0.0;

    std::vector<double> sortedPct = plPct;
    std::sort(sortedPct.begin(), sortedPct.end());

    QJsonObject percentiles;
    for (double p : {0.05, 0.25, 0.5, 0.75, 0.95})
        percentiles[QString("p%1").arg(static_cast<int>(p * 100))] = num(percentile(sortedPct, p), 4);

    QJsonArray histogram;
    if (!sortedPct.empty()) {
        const double lo = sortedPct.front();
        const double hi = sortedPct.back();
        const double width = (hi - lo) > EPS ? (hi - lo) / bins : 1.0;
        std::vector<int> counts(static_cast<size_t>(bins), 0);
        for (double v : sortedPct) {
            int idx = static_cast<int>((v - lo) / width);
            counts[static_cast<size_t>(std::clamp(idx, 0, bins - 1))]++;
        }
        for (int i = 0; i < bins; ++i) {
            histogram.append(QJsonObject{
                {"from_pct", num(lo + i * width, 4)},
                {"to_pct", num(lo + (i + 1) * width, 4)},
                {"count", counts[static_cast<size_t>(i)]},
            });
        }
    }

    QJsonObject rStats;
    if (!rMultiples.empty()) {
        std::vector<double> sortedR = rMultiples;
        std::sort(sortedR.begin(), sortedR.end());
        const double mean = std::accumulate(sortedR.begin(), sortedR.end(), 0.0) / sortedR.size();
        rStats = QJsonObject{
            {"trades_with_initial_sl", static_cast<int>(sortedR.size())},
            {"avg_r", num(mean, 3)},
            {"median_r", num(percentile(sortedR, 0.5), 3)},
            {"min_r", num(sortedR.front(), 3)},
            {"max_r", num(sortedR.back(), 3)},
        };
    }

    return QJsonObject{
        {"overall", all.toJson()},
        {"long", longs.toJson()},
        {"short", shorts.toJson()},
        {"avg_win", num(avgWin, 2)},
        {"avg_loss", num(avgLoss, 2)},
        {"payoff_ratio", avgLoss > EPS ? num(avgWin / avgLoss, 3) : QJsonValue()},
        {"largest_win", num(largestWin, 2)},
        {"largest_loss", num(largestLoss, 2)},
        {"max_consecutive_wins", maxWinStreak},
        {"max_consecutive_losses", maxLossStreak},
        {"break_even_triggered_trades", breakEvenTriggered},
        {"pl_percent_percentiles", percentiles},
        {"pl_percent_histogram", histogram},
        {"r_multiple", rStats.isEmpty() ? QJsonValue() : QJsonValue(rStats)},
    };
}

QJsonObject BacktestDataProvider::toolEquityCurve(const QJsonObject& args) const
{
    const BacktestResults& r = *m_results;
    const auto& curve = r.stats.equityCurve;
    const int maxPoints = intArg(args, "max_points", 200, 10, 2000);
    const int topDrawdowns = intArg(args, "top_drawdowns", 5, 0, 50);

    auto dateOf = [&](size_t candleIndex) -> QJsonValue {
        if (r.candles.empty()) return QJsonValue();
        return isoDate(r.candles[std::min(candleIndex, r.candles.size() - 1)].date);
    };
    auto qdateOf = [&](size_t candleIndex) -> QDateTime {
        if (r.candles.empty()) return QDateTime();
        return toQDateTime(r.candles[std::min(candleIndex, r.candles.size() - 1)].date);
    };

    // Drawdown % at each equity point and drawdown periods
    struct Drawdown { size_t peak, trough, recovery; double peakValue, troughValue; bool recovered; };
    std::vector<double> ddPct(curve.size(), 0.0);
    std::vector<Drawdown> drawdowns;
    double peak = curve.empty() ? 0.0 : curve.front().value;
    size_t peakIdx = 0;
    bool inDrawdown = false;
    Drawdown current{};

    for (size_t i = 0; i < curve.size(); ++i) {
        const double v = curve[i].value;
        if (v >= peak) {
            if (inDrawdown) {
                current.recovery = i;
                current.recovered = true;
                drawdowns.push_back(current);
                inDrawdown = false;
            }
            peak = v;
            peakIdx = i;
        } else {
            if (!inDrawdown) {
                current = Drawdown{peakIdx, i, 0, peak, v, false};
                inDrawdown = true;
            } else if (v < current.troughValue) {
                current.trough = i;
                current.troughValue = v;
            }
        }
        ddPct[i] = peak > EPS ? 100.0 * (v - peak) / peak : 0.0;
    }
    if (inDrawdown)
        drawdowns.push_back(current);

    // Downsample: keep the last point of each bucket and the worst drawdown inside it
    QJsonArray points;
    if (!curve.empty()) {
        const size_t n = curve.size();
        const size_t buckets = std::min(n, static_cast<size_t>(maxPoints));
        size_t start = 0;
        for (size_t b = 0; b < buckets; ++b) {
            const size_t end = (b + 1) * n / buckets; // exclusive
            if (end <= start) continue;
            double low = curve[start].value, worstDd = ddPct[start];
            for (size_t i = start; i < end; ++i) {
                low = std::min(low, curve[i].value);
                worstDd = std::min(worstDd, ddPct[i]);
            }
            const auto& last = curve[end - 1];
            QJsonObject p{
                {"date", dateOf(last.index)},
                {"equity", num(last.value, 2)},
                {"drawdown_pct", num(ddPct[end - 1], 3)},
            };
            if (end - start > 1) {
                p["bucket_low_equity"] = num(low, 2);
                p["bucket_worst_drawdown_pct"] = num(worstDd, 3);
            }
            points.append(p);
            start = end;
        }
    }

    std::sort(drawdowns.begin(), drawdowns.end(), [](const Drawdown& a, const Drawdown& b) {
        return (a.troughValue / a.peakValue) < (b.troughValue / b.peakValue);
    });
    QJsonArray ddArray;
    for (size_t i = 0; i < drawdowns.size() && static_cast<int>(i) < topDrawdowns; ++i) {
        const Drawdown& d = drawdowns[i];
        const QDateTime peakDate = qdateOf(curve[d.peak].index);
        const QDateTime troughDate = qdateOf(curve[d.trough].index);
        const QDateTime endDate = d.recovered ? qdateOf(curve[d.recovery].index) : qdateOf(r.candles.empty() ? 0 : r.candles.size() - 1);
        ddArray.append(QJsonObject{
            {"rank", static_cast<int>(i) + 1},
            {"depth_pct", num(100.0 * (d.troughValue - d.peakValue) / d.peakValue, 3)},
            {"peak_equity", num(d.peakValue, 2)},
            {"trough_equity", num(d.troughValue, 2)},
            {"peak_date", dateOf(curve[d.peak].index)},
            {"trough_date", dateOf(curve[d.trough].index)},
            {"recovery_date", d.recovered ? dateOf(curve[d.recovery].index) : QJsonValue()},
            {"recovered", d.recovered},
            {"peak_to_trough_days", peakDate.isValid() ? num(peakDate.secsTo(troughDate) / 86400.0, 2) : QJsonValue()},
            {"total_duration_days", peakDate.isValid() ? num(peakDate.secsTo(endDate) / 86400.0, 2) : QJsonValue()},
        });
    }

    return QJsonObject{
        {"equity_points_total", static_cast<qint64>(curve.size())},
        {"returned_points", static_cast<int>(points.size())},
        {"initial_equity", num(r.stats.equityInitial, 2)},
        {"final_equity", num(r.stats.equityFinal, 2)},
        {"peak_equity", num(r.stats.equityPeak, 2)},
        {"drawdown_periods_total", static_cast<qint64>(drawdowns.size())},
        {"points", points},
        {"largest_drawdowns", ddArray},
    };
}

QJsonObject BacktestDataProvider::toolPeriodicReturns(const QJsonObject& args) const
{
    const QString period = stringArg(args, "period", "month", {"day", "week", "month", "year"});
    const be::Stats& s = m_results->stats;

    std::vector<const be::TradeData*> chronological;
    chronological.reserve(s.trades.size());
    for (const auto& t : s.trades) chronological.push_back(&t);
    std::stable_sort(chronological.begin(), chronological.end(), [](const be::TradeData* a, const be::TradeData* b) {
        return a->exitDate < b->exitDate;
    });

    auto periodKey = [&](const QDateTime& dt) {
        if (period == "day") return dt.toString("yyyy-MM-dd");
        if (period == "week") {
            int weekYear = 0;
            const int week = dt.date().weekNumber(&weekYear);
            return QString("%1-W%2").arg(weekYear).arg(week, 2, 10, QChar('0'));
        }
        if (period == "year") return dt.toString("yyyy");
        return dt.toString("yyyy-MM");
    };

    struct Period { QString key; double startEquity; TradeAggregate agg; };
    std::vector<Period> periods;
    double equity = s.equityInitial > EPS ? s.equityInitial : m_results->generalConfig.cash;

    for (const be::TradeData* t : chronological) {
        const QString key = periodKey(toQDateTime(t->exitDate));
        if (periods.empty() || periods.back().key != key)
            periods.push_back(Period{key, equity, {}});
        periods.back().agg.add(*t);
        equity += t->pl;
    }

    const size_t maxRows = 1500;
    QJsonArray rows;
    std::vector<double> returns;
    for (size_t i = 0; i < periods.size(); ++i) {
        const Period& p = periods[i];
        const double ret = p.startEquity > EPS ? 100.0 * p.agg.totalPl / p.startEquity : 0.0;
        returns.push_back(ret);
        if (i < maxRows) {
            QJsonObject row{
                {"period", p.key},
                {"start_equity", num(p.startEquity, 2)},
                {"pl", num(p.agg.totalPl, 2)},
                {"return_pct", num(ret, 3)},
                {"trades", p.agg.count},
                {"win_rate_pct", p.agg.toJson().value("win_rate_pct")},
            };
            rows.append(row);
        }
    }

    QJsonObject summary;
    if (!returns.empty()) {
        const double mean = std::accumulate(returns.begin(), returns.end(), 0.0) / returns.size();
        double var = 0.0;
        for (double v : returns) var += (v - mean) * (v - mean);
        const double stdDev = returns.size() > 1 ? std::sqrt(var / (returns.size() - 1)) : 0.0;
        const auto [minIt, maxIt] = std::minmax_element(returns.begin(), returns.end());
        summary = QJsonObject{
            {"periods_with_trades", static_cast<qint64>(returns.size())},
            {"positive_periods", static_cast<qint64>(std::count_if(returns.begin(), returns.end(), [](double v) { return v > 0; }))},
            {"negative_periods", static_cast<qint64>(std::count_if(returns.begin(), returns.end(), [](double v) { return v < 0; }))},
            {"avg_return_pct", num(mean, 3)},
            {"std_return_pct", num(stdDev, 3)},
            {"best_period", periods[static_cast<size_t>(maxIt - returns.begin())].key},
            {"best_return_pct", num(*maxIt, 3)},
            {"worst_period", periods[static_cast<size_t>(minIt - returns.begin())].key},
            {"worst_return_pct", num(*minIt, 3)},
        };
    }

    return QJsonObject{
        {"period", period},
        {"note", "Only periods with at least one closed trade are listed; trades are attributed to their exit date."},
        {"truncated", periods.size() > maxRows},
        {"summary", summary},
        {"periods", rows},
    };
}

size_t BacktestDataProvider::candleIndexAtOrAfter(const QDateTime& dt) const
{
    const auto& candles = m_results->candles;
    const be::Date target = fromQDateTime(dt);
    auto it = std::lower_bound(candles.begin(), candles.end(), target,
                               [](const be::Candle& c, const be::Date& d) { return c.date < d; });
    return static_cast<size_t>(it - candles.begin());
}

QJsonObject BacktestDataProvider::toolPriceData(const QJsonObject& args) const
{
    const auto& candles = m_results->candles;
    if (candles.empty())
        throw std::runtime_error("No candle data is attached to these results.");

    const int maxBars = intArg(args, "max_bars", 300, 10, 2000);
    size_t first = 0, last = candles.size() - 1; // inclusive
    QJsonObject result;

    if (args.contains("trade_id") && !args.value("trade_id").isNull()) {
        const int tradeId = args.value("trade_id").toInt(-1);
        const auto& trades = m_results->stats.trades;
        auto it = std::find_if(trades.begin(), trades.end(), [&](const be::TradeData& t) { return t.id == tradeId; });
        if (it == trades.end())
            throw std::invalid_argument(QString("No trade with id %1").arg(tradeId).toStdString());

        const int before = intArg(args, "bars_before", 30, 0, 1000);
        const int after = intArg(args, "bars_after", 30, 0, 1000);

        // Prefer the bar indexes recorded by the engine, fall back to a date lookup
        size_t entryIdx = it->entryBar;
        size_t exitIdx = it->exitBar;
        if (entryIdx >= candles.size() || !(candles[entryIdx].date == it->entryDate))
            entryIdx = std::min(candleIndexAtOrAfter(toQDateTime(it->entryDate)), candles.size() - 1);
        if (exitIdx >= candles.size() || exitIdx < entryIdx)
            exitIdx = std::min(candleIndexAtOrAfter(toQDateTime(it->exitDate)), candles.size() - 1);

        first = entryIdx > static_cast<size_t>(before) ? entryIdx - before : 0;
        last = std::min(candles.size() - 1, exitIdx + static_cast<size_t>(after));
        result["trade"] = tradeToJson(*it);
    } else {
        const QDateTime from = parseDateArg(args, "from");
        const QDateTime to = parseDateArg(args, "to");
        if (!from.isValid() && !to.isValid())
            throw std::invalid_argument("Provide either 'trade_id' or a 'from' / 'to' date range.");
        if (from.isValid())
            first = candleIndexAtOrAfter(from);
        if (to.isValid()) {
            const size_t afterTo = candleIndexAtOrAfter(to.addSecs(1));
            if (afterTo == 0)
                throw std::invalid_argument("The requested range ends before the first candle.");
            last = afterTo - 1;
        }
        if (first >= candles.size() || first > last)
            throw std::invalid_argument("No candle in the requested range.");
    }

    const size_t count = last - first + 1;
    const size_t factor = (count + static_cast<size_t>(maxBars) - 1) / static_cast<size_t>(maxBars);

    QJsonArray bars;
    for (size_t i = first; i <= last; i += factor) {
        const size_t end = std::min(last, i + factor - 1);
        double high = candles[i].high, low = candles[i].low, volume = 0.0;
        for (size_t j = i; j <= end; ++j) {
            high = std::max(high, candles[j].high);
            low = std::min(low, candles[j].low);
            volume += candles[j].volume;
        }
        bars.append(QJsonArray{isoDate(candles[i].date), num(candles[i].open), num(high), num(low),
                               num(candles[end].close), num(volume, 2)});
    }

    result["symbol"] = QString::fromStdString(m_results->generalConfig.symbol);
    result["interval"] = QString::fromStdString(m_results->generalConfig.interval);
    result["aggregation_factor"] = static_cast<qint64>(factor);
    result["source_candles"] = static_cast<qint64>(count);
    result["columns"] = QJsonArray{"date", "open", "high", "low", "close", "volume"};
    result["bars"] = bars;
    return result;
}
