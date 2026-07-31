#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace card {

enum class DataSource {
    None,
    Cli,
    Session
};

struct QuotaPeriod {
    std::wstring label;
    bool available = false;
    double usedPercent = 0.0;
    double remainingPercent = 0.0;
    std::int64_t resetsAt = 0;
    int windowDurationMins = 0;
};

struct Credits {
    bool available = false;
    bool unlimited = false;
    std::wstring balance;
};

struct TokenMetrics {
    bool available = false;
    bool estimatedCostAvailable = false;
    double todayTokens = 0.0;
    double tokens30d = 0.0;
    double recentTokens = 0.0;
    double lifetimeTokens = 0.0;
    double peakDailyTokens = 0.0;
    double todayEstimatedCost = 0.0;
    double cost30d = 0.0;
    double peakDailyCost = 0.0;
    std::wstring model;
    std::vector<double> dailyTokens;
    std::vector<double> dailyCosts;
};

struct UsageData {
    std::wstring title = L"Codex";
    std::wstring plan;
    std::int64_t fetchedAt = 0;
    DataSource source = DataSource::None;
    std::vector<QuotaPeriod> quotaPeriods;
    Credits credits;
    int resetCreditsAvailable = -1;
    std::int64_t resetCreditExpiresAt = 0;
    TokenMetrics tokens;
};

UsageData EmptyUsage();
bool ParseAccountResponse(std::string_view utf8, UsageData& output, std::wstring& error);
bool ParseRateLimitsResponse(std::string_view utf8, UsageData& output, std::wstring& error);
bool ParseAccountUsageResponse(std::string_view utf8, UsageData& output, std::wstring& error);
bool ParseSessionEventLine(std::string_view utf8, UsageData& output, std::wstring& error);

std::wstring Utf8ToWide(std::string_view utf8);
std::string WideToUtf8(std::wstring_view wide);
std::wstring FormatTokenAmount(double value);
std::wstring FormatCredits(const std::wstring& value, bool unlimited);
std::wstring FormatMoney(double value, const wchar_t* symbol = L"$");
std::wstring FormatDuration(std::int64_t seconds);
std::wstring FormatResetCountdown(std::int64_t targetUnix, std::int64_t nowUnix);
std::wstring FormatUpdatedText(std::int64_t updatedUnix, std::int64_t nowUnix);
std::wstring SourceLabel(DataSource source);
bool ParseIso8601Utc(std::wstring_view value, std::int64_t& unixSeconds);
std::vector<double> NormalizeDailyTokens(const std::vector<double>& source);
double ClampPercent(double value);
double EstimateTokenCost(std::wstring_view model, double inputTokens, double cachedInputTokens,
                         double cacheWriteInputTokens, double outputTokens);

}  // namespace card
