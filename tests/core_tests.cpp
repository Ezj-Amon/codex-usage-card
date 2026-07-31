#include "core.hpp"

#include <cmath>
#include <cstdlib>
#include <iostream>

namespace {

int failures = 0;

void Expect(bool value, const char* message) {
    if (!value) {
        std::cerr << "FAIL: " << message << "\n";
        ++failures;
    }
}

}  // namespace

int main() {
    using namespace card;

    Expect(ClampPercent(-3.0) == 0.0, "negative percent clamps");
    Expect(ClampPercent(101.0) == 100.0, "large percent clamps");
    Expect(FormatTokenAmount(1100000.0) == L"1.1M", "million token format");
    Expect(FormatTokenAmount(2900000000.0) == L"2.9B", "billion token format");
    Expect(FormatCredits(L"2295.3596950000", false) == L"2,295.36", "credits format");
    Expect(FormatMoney(2459.125) == L"$2,459.12", "money format");
    const double solCost = EstimateTokenCost(L"gpt-5.6-sol", 1000000, 900000, 0, 100000);
    Expect(std::abs(solCost - 3.95) < 0.0001, "gpt-5.6 sol cached cost estimate");
    Expect(EstimateTokenCost(L"unknown-model", 1000, 0, 0, 0) < 0, "unknown model cost unavailable");
    Expect(FormatDuration(6 * 86400 + 20 * 3600) == L"6d 20h", "duration day/hour format");

    std::int64_t utc = 0;
    std::int64_t offset = 0;
    Expect(ParseIso8601Utc(L"2026-08-05T04:00:00Z", utc), "parse utc");
    Expect(ParseIso8601Utc(L"2026-08-05T12:00:00+08:00", offset), "parse offset");
    Expect(utc == offset, "offset equals utc instant");
    std::int64_t fractional = 0;
    Expect(ParseIso8601Utc(L"2026-07-29T10:15:05.010Z", fractional), "parse fractional utc timestamp");

    const std::vector<double> normalized = NormalizeDailyTokens({-1, 2, 3});
    Expect(normalized.size() == 30, "chart normalized to 30 points");
    Expect(normalized[27] == 0 && normalized[28] == 2 && normalized[29] == 3, "chart pads and clamps");

    const char* account = R"JSON({"id":2,"result":{"account":{"type":"chatgpt","planType":"plus"},"requiresOpenaiAuth":true}})JSON";
    UsageData data = EmptyUsage();
    std::wstring error;
    Expect(ParseAccountResponse(account, data, error), "parse account response");
    Expect(data.plan == L"Plus", "plan normalized");

    const char* limits = R"JSON({"id":3,"result":{"rateLimits":{"limitId":"codex","limitName":null,"primary":{"usedPercent":13,"windowDurationMins":10080,"resetsAt":1785920857},"secondary":null,"credits":{"hasCredits":true,"unlimited":false,"balance":"2295.3596950000"},"planType":"plus","rateLimitReachedType":null},"rateLimitsByLimitId":{"codex":{"limitId":"codex","limitName":null,"primary":{"usedPercent":13,"windowDurationMins":10080,"resetsAt":1785920857},"secondary":null,"credits":{"hasCredits":true,"unlimited":false,"balance":"2295.3596950000"},"planType":"plus","rateLimitReachedType":null}},"rateLimitResetCredits":{"availableCount":2,"credits":[{"expiresAt":1786000000}]}}})JSON";
    Expect(ParseRateLimitsResponse(limits, data, error), "parse rate limits response");
    Expect(data.quotaPeriods.size() == 1, "one real quota only");
    Expect(data.quotaPeriods[0].label == L"每周", "weekly label derived");
    Expect(data.quotaPeriods[0].remainingPercent == 87, "remaining derived from used");
    Expect(data.credits.available && data.credits.balance == L"2295.3596950000", "credits retained without currency invention");
    Expect(data.resetCreditsAvailable == 2, "reset count parsed");

    const char* usage = R"JSON({"id":4,"result":{"summary":{"lifetimeTokens":1000000,"peakDailyTokens":90000},"dailyUsageBuckets":[{"startDate":"2026-07-29","tokens":10},{"startDate":"2026-07-30","tokens":20}]}})JSON";
    Expect(ParseAccountUsageResponse(usage, data, error), "parse account usage response");
    Expect(data.tokens.available && data.tokens.todayTokens == 20 && data.tokens.tokens30d == 30, "token buckets aggregated");

    const char* session = R"JSON({"timestamp":"2026-07-29T10:15:05.010Z","type":"event_msg","payload":{"type":"token_count","rate_limits":{"limit_id":"codex","limit_name":null,"primary":{"used_percent":13.0,"window_minutes":10080,"resets_at":1785920857},"secondary":null,"credits":{"has_credits":true,"unlimited":false,"balance":"2295.3596950000"},"plan_type":null}}})JSON";
    UsageData sessionData;
    Expect(ParseSessionEventLine(session, sessionData, error), "parse desktop session event");
    Expect(sessionData.source == DataSource::Session, "session source assigned");
    Expect(sessionData.quotaPeriods.size() == 1 && sessionData.quotaPeriods[0].remainingPercent == 87, "session quota exact");
    Expect(sessionData.plan == L"当前账户", "missing plan is explicit");

    UsageData invalid;
    Expect(!ParseSessionEventLine("{", invalid, error), "invalid json rejected");
    Expect(!error.empty(), "invalid json has error");

    if (failures == 0) std::cout << "All core tests passed.\n";
    return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
