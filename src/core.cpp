#include "core.hpp"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cwchar>
#include <limits>

#include "yyjson.h"

namespace card {
namespace {

std::wstring CapitalizePlan(std::wstring value);

std::wstring JsonString(yyjson_val* object, const char* key) {
    yyjson_val* value = object ? yyjson_obj_get(object, key) : nullptr;
    if (!value || !yyjson_is_str(value)) return {};
    return Utf8ToWide(std::string_view(yyjson_get_str(value), yyjson_get_len(value)));
}

double JsonNumber(yyjson_val* object, const char* key, double fallback = 0.0) {
    yyjson_val* value = object ? yyjson_obj_get(object, key) : nullptr;
    if (!value || !yyjson_is_num(value)) return fallback;
    const double number = yyjson_get_num(value);
    return std::isfinite(number) ? number : fallback;
}

std::int64_t JsonInt64(yyjson_val* object, const char* key, std::int64_t fallback = 0) {
    yyjson_val* value = object ? yyjson_obj_get(object, key) : nullptr;
    if (!value || !yyjson_is_num(value)) return fallback;
    return static_cast<std::int64_t>(yyjson_get_sint(value));
}

bool HasRpcError(yyjson_val* root, std::wstring& error) {
    yyjson_val* rpcError = root ? yyjson_obj_get(root, "error") : nullptr;
    if (!rpcError) return false;
    error = JsonString(rpcError, "message");
    if (error.empty()) error = L"Codex 返回错误";
    return true;
}

std::wstring CompactNumber(double value, int decimals) {
    wchar_t buffer[64] = {};
    if (decimals == 0) {
        std::swprintf(buffer, 64, L"%.0f", value);
    } else {
        std::swprintf(buffer, 64, L"%.*f", decimals, value);
        std::size_t length = std::wcslen(buffer);
        while (length > 0 && buffer[length - 1] == L'0') buffer[--length] = L'\0';
        if (length > 0 && buffer[length - 1] == L'.') buffer[--length] = L'\0';
    }
    return buffer;
}

std::int64_t FileTimeToUnix(const FILETIME& ft) {
    ULARGE_INTEGER value{};
    value.LowPart = ft.dwLowDateTime;
    value.HighPart = ft.dwHighDateTime;
    constexpr std::uint64_t kEpochDifference = 116444736000000000ULL;
    if (value.QuadPart < kEpochDifference) return 0;
    return static_cast<std::int64_t>((value.QuadPart - kEpochDifference) / 10000000ULL);
}

std::wstring WindowLabel(int minutes) {
    if (minutes == 10080) return L"每周";
    if (minutes == 300) return L"5 小时";
    if (minutes == 1440) return L"每日";
    if (minutes > 0 && minutes % 10080 == 0) return std::to_wstring(minutes / 10080) + L" 周";
    if (minutes > 0 && minutes % 1440 == 0) return std::to_wstring(minutes / 1440) + L" 天";
    if (minutes > 0 && minutes % 60 == 0) return std::to_wstring(minutes / 60) + L" 小时";
    return L"用量额度";
}

void ParseCredits(yyjson_val* snapshot, UsageData& output) {
    yyjson_val* credits = snapshot ? yyjson_obj_get(snapshot, "credits") : nullptr;
    if (!credits || !yyjson_is_obj(credits)) return;
    yyjson_val* hasCredits = yyjson_obj_get(credits, "hasCredits");
    if (!hasCredits) hasCredits = yyjson_obj_get(credits, "has_credits");
    yyjson_val* unlimited = yyjson_obj_get(credits, "unlimited");
    output.credits.available = hasCredits && yyjson_is_bool(hasCredits) && yyjson_get_bool(hasCredits);
    output.credits.unlimited = unlimited && yyjson_is_bool(unlimited) && yyjson_get_bool(unlimited);
    output.credits.balance = JsonString(credits, "balance");
    if (!output.credits.balance.empty()) output.credits.available = true;
}

void ParseSnapshot(yyjson_val* snapshot, const std::wstring& keyLabel, UsageData& output) {
    if (!snapshot || !yyjson_is_obj(snapshot)) return;
    std::wstring groupLabel = JsonString(snapshot, "limitName");
    if (groupLabel.empty()) groupLabel = JsonString(snapshot, "limit_name");
    if (groupLabel.empty() && keyLabel != L"codex") groupLabel = keyLabel;

    auto addWindow = [&](const char* name, bool secondary) {
        yyjson_val* window = yyjson_obj_get(snapshot, name);
        if (!window || !yyjson_is_obj(window)) return;
        double used = JsonNumber(window, "usedPercent", std::numeric_limits<double>::quiet_NaN());
        if (!std::isfinite(used)) used = JsonNumber(window, "used_percent", 0.0);
        int duration = static_cast<int>(JsonInt64(window, "windowDurationMins", 0));
        if (duration == 0) duration = static_cast<int>(JsonInt64(window, "window_minutes", 0));
        std::int64_t resetsAt = JsonInt64(window, "resetsAt", 0);
        if (resetsAt == 0) resetsAt = JsonInt64(window, "resets_at", 0);
        QuotaPeriod period;
        period.available = true;
        period.label = WindowLabel(duration);
        if (!groupLabel.empty()) period.label = groupLabel + (secondary ? L" · 次级" : L"");
        period.usedPercent = ClampPercent(used);
        period.remainingPercent = ClampPercent(100.0 - period.usedPercent);
        period.resetsAt = resetsAt;
        period.windowDurationMins = duration;
        output.quotaPeriods.push_back(std::move(period));
    };
    addWindow("primary", false);
    addWindow("secondary", true);
    ParseCredits(snapshot, output);
    std::wstring plan = JsonString(snapshot, "planType");
    if (plan.empty()) plan = JsonString(snapshot, "plan_type");
    if (!plan.empty() && output.plan.empty()) output.plan = CapitalizePlan(plan);
}

bool OpenJson(std::string_view utf8, yyjson_doc*& doc, yyjson_val*& root, std::wstring& error) {
    yyjson_read_err parseError{};
    doc = yyjson_read_opts(const_cast<char*>(utf8.data()), utf8.size(), 0, nullptr, &parseError);
    if (!doc) {
        error = L"JSON 解析失败：" + Utf8ToWide(parseError.msg ? parseError.msg : "unknown error");
        return false;
    }
    root = yyjson_doc_get_root(doc);
    if (!root || !yyjson_is_obj(root)) {
        yyjson_doc_free(doc);
        doc = nullptr;
        error = L"JSON 根节点无效";
        return false;
    }
    return true;
}

std::wstring CapitalizePlan(std::wstring value) {
    if (!value.empty() && value[0] >= L'a' && value[0] <= L'z') value[0] = static_cast<wchar_t>(value[0] - L'a' + L'A');
    return value;
}

}  // namespace

UsageData EmptyUsage() {
    return UsageData{};
}

bool ParseAccountResponse(std::string_view utf8, UsageData& output, std::wstring& error) {
    yyjson_doc* doc = nullptr;
    yyjson_val* root = nullptr;
    if (!OpenJson(utf8, doc, root, error)) return false;
    if (HasRpcError(root, error)) { yyjson_doc_free(doc); return false; }
    yyjson_val* result = yyjson_obj_get(root, "result");
    yyjson_val* account = result ? yyjson_obj_get(result, "account") : nullptr;
    if (account && yyjson_is_obj(account)) {
        const std::wstring plan = JsonString(account, "planType");
        if (!plan.empty()) output.plan = CapitalizePlan(plan);
    }
    yyjson_doc_free(doc);
    error.clear();
    return true;
}

bool ParseRateLimitsResponse(std::string_view utf8, UsageData& output, std::wstring& error) {
    yyjson_doc* doc = nullptr;
    yyjson_val* root = nullptr;
    if (!OpenJson(utf8, doc, root, error)) return false;
    if (HasRpcError(root, error)) { yyjson_doc_free(doc); return false; }
    yyjson_val* result = yyjson_obj_get(root, "result");
    if (!result || !yyjson_is_obj(result)) {
        yyjson_doc_free(doc); error = L"额度响应缺少 result"; return false;
    }

    output.quotaPeriods.clear();
    yyjson_val* buckets = yyjson_obj_get(result, "rateLimitsByLimitId");
    if (buckets && yyjson_is_obj(buckets) && yyjson_obj_size(buckets) > 0) {
        yyjson_obj_iter iter = yyjson_obj_iter_with(buckets);
        yyjson_val* key = nullptr;
        while ((key = yyjson_obj_iter_next(&iter)) != nullptr) {
            yyjson_val* value = yyjson_obj_iter_get_val(key);
            ParseSnapshot(value, Utf8ToWide(yyjson_get_str(key)), output);
        }
    } else {
        ParseSnapshot(yyjson_obj_get(result, "rateLimits"), L"codex", output);
    }

    yyjson_val* reset = yyjson_obj_get(result, "rateLimitResetCredits");
    if (reset && yyjson_is_obj(reset)) {
        output.resetCreditsAvailable = static_cast<int>(JsonInt64(reset, "availableCount", -1));
        yyjson_val* rows = yyjson_obj_get(reset, "credits");
        if (rows && yyjson_is_arr(rows)) {
            std::size_t index = 0, maximum = 0;
            yyjson_val* item = nullptr;
            yyjson_arr_foreach(rows, index, maximum, item) {
                const std::int64_t expires = JsonInt64(item, "expiresAt", 0);
                if (expires > 0 && (output.resetCreditExpiresAt == 0 || expires < output.resetCreditExpiresAt)) {
                    output.resetCreditExpiresAt = expires;
                }
            }
        }
    }
    yyjson_doc_free(doc);
    if (output.quotaPeriods.empty()) { error = L"当前账户未返回额度窗口"; return false; }
    error.clear();
    return true;
}

bool ParseAccountUsageResponse(std::string_view utf8, UsageData& output, std::wstring& error) {
    yyjson_doc* doc = nullptr;
    yyjson_val* root = nullptr;
    if (!OpenJson(utf8, doc, root, error)) return false;
    if (HasRpcError(root, error)) { yyjson_doc_free(doc); return false; }
    yyjson_val* result = yyjson_obj_get(root, "result");
    if (!result || !yyjson_is_obj(result)) { yyjson_doc_free(doc); error = L"Token 响应缺少 result"; return false; }

    yyjson_val* summary = yyjson_obj_get(result, "summary");
    if (summary && yyjson_is_obj(summary)) {
        output.tokens.lifetimeTokens = static_cast<double>(JsonInt64(summary, "lifetimeTokens", 0));
        output.tokens.peakDailyTokens = static_cast<double>(JsonInt64(summary, "peakDailyTokens", 0));
    }
    yyjson_val* buckets = yyjson_obj_get(result, "dailyUsageBuckets");
    if (buckets && yyjson_is_arr(buckets)) {
        output.tokens.dailyTokens.clear();
        std::size_t index = 0, maximum = 0;
        yyjson_val* item = nullptr;
        yyjson_arr_foreach(buckets, index, maximum, item) {
            output.tokens.dailyTokens.push_back(std::max(0.0, static_cast<double>(JsonInt64(item, "tokens", 0))));
        }
        output.tokens.dailyTokens = NormalizeDailyTokens(output.tokens.dailyTokens);
        output.tokens.tokens30d = 0.0;
        for (double value : output.tokens.dailyTokens) output.tokens.tokens30d += value;
        output.tokens.todayTokens = output.tokens.dailyTokens.empty() ? 0.0 : output.tokens.dailyTokens.back();
        output.tokens.available = true;
    }
    yyjson_doc_free(doc);
    error.clear();
    return output.tokens.available;
}

bool ParseSessionEventLine(std::string_view utf8, UsageData& output, std::wstring& error) {
    yyjson_doc* doc = nullptr;
    yyjson_val* root = nullptr;
    if (!OpenJson(utf8, doc, root, error)) return false;
    yyjson_val* payload = yyjson_obj_get(root, "payload");
    if (!payload || JsonString(payload, "type") != L"token_count") {
        yyjson_doc_free(doc); error = L"不是 token_count 事件"; return false;
    }
    yyjson_val* limits = yyjson_obj_get(payload, "rate_limits");
    if (!limits || !yyjson_is_obj(limits)) {
        yyjson_doc_free(doc); error = L"事件不含 rate_limits"; return false;
    }
    UsageData parsed = EmptyUsage();
    ParseSnapshot(limits, L"codex", parsed);
    std::int64_t timestamp = 0;
    const std::wstring timestampText = JsonString(root, "timestamp");
    if (!timestampText.empty()) ParseIso8601Utc(timestampText, timestamp);
    parsed.fetchedAt = timestamp;
    parsed.source = DataSource::Session;
    if (parsed.plan.empty()) parsed.plan = L"当前账户";
    yyjson_doc_free(doc);
    if (parsed.quotaPeriods.empty()) { error = L"事件中的额度为空"; return false; }
    output = std::move(parsed);
    error.clear();
    return true;
}

std::wstring Utf8ToWide(std::string_view utf8) {
    if (utf8.empty()) return {};
    const int required = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (required <= 0) return L"�";
    std::wstring result(static_cast<std::size_t>(required), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()), result.data(), required);
    return result;
}

std::string WideToUtf8(std::wstring_view wide) {
    if (wide.empty()) return {};
    const int required = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (required <= 0) return {};
    std::string result(static_cast<std::size_t>(required), '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(), static_cast<int>(wide.size()), result.data(), required, nullptr, nullptr);
    return result;
}

double ClampPercent(double value) {
    if (!std::isfinite(value)) return 0.0;
    return std::clamp(value, 0.0, 100.0);
}

std::wstring FormatTokenAmount(double value) {
    value = std::max(0.0, value);
    if (value >= 1000000000.0) return CompactNumber(value / 1000000000.0, 1) + L"B";
    if (value >= 1000000.0) return CompactNumber(value / 1000000.0, 1) + L"M";
    if (value >= 1000.0) return CompactNumber(value / 1000.0, 1) + L"K";
    return CompactNumber(value, 0);
}

std::wstring FormatCredits(const std::wstring& value, bool unlimited) {
    if (unlimited) return L"无限";
    if (value.empty()) return L"—";
    wchar_t* end = nullptr;
    const double number = std::wcstod(value.c_str(), &end);
    if (!end || end == value.c_str() || !std::isfinite(number)) return value;
    wchar_t buffer[96] = {};
    std::swprintf(buffer, 96, L"%.2f", std::max(0.0, number));
    std::wstring result(buffer);
    const std::size_t dot = result.find(L'.');
    for (std::size_t position = dot == std::wstring::npos ? result.size() : dot; position > 3; position -= 3) {
        result.insert(position - 3, 1, L',');
    }
    return result;
}

std::wstring FormatMoney(double value, const wchar_t* symbol) {
    value = std::isfinite(value) ? std::max(0.0, value) : 0.0;
    wchar_t buffer[96] = {};
    std::swprintf(buffer, 96, L"%.2f", value);
    std::wstring result(buffer);
    const std::size_t dot = result.find(L'.');
    for (std::size_t position = dot == std::wstring::npos ? result.size() : dot; position > 3; position -= 3) {
        result.insert(position - 3, 1, L',');
    }
    return std::wstring(symbol ? symbol : L"") + result;
}

double EstimateTokenCost(std::wstring_view model, double inputTokens, double cachedInputTokens,
                         double cacheWriteInputTokens, double outputTokens) {
    std::wstring lowered(model);
    for (wchar_t& ch : lowered) ch = static_cast<wchar_t>(towlower(ch));
    double inputRate = 0.0, cachedRate = 0.0, outputRate = 0.0;
    if (lowered.find(L"5.6-sol") != std::wstring::npos) {
        inputRate = 5.0; cachedRate = 0.50; outputRate = 30.0;
    } else if (lowered.find(L"5.6-terra") != std::wstring::npos || lowered.find(L"5.4") != std::wstring::npos) {
        inputRate = 2.50; cachedRate = 0.25; outputRate = 15.0;
    } else if (lowered.find(L"5.6-luna") != std::wstring::npos) {
        inputRate = 1.0; cachedRate = 0.10; outputRate = 6.0;
    } else if (lowered.find(L"gpt-5") != std::wstring::npos) {
        inputRate = 1.25; cachedRate = 0.125; outputRate = 10.0;
    } else {
        return -1.0;
    }
    inputTokens = std::max(0.0, inputTokens);
    cachedInputTokens = std::clamp(cachedInputTokens, 0.0, inputTokens);
    cacheWriteInputTokens = std::clamp(cacheWriteInputTokens, 0.0, inputTokens - cachedInputTokens);
    outputTokens = std::max(0.0, outputTokens);
    const double uncached = std::max(0.0, inputTokens - cachedInputTokens - cacheWriteInputTokens);
    return (uncached * inputRate + cachedInputTokens * cachedRate +
            cacheWriteInputTokens * inputRate * 1.25 + outputTokens * outputRate) / 1000000.0;
}

std::wstring FormatDuration(std::int64_t seconds) {
    if (seconds <= 0) return L"待更新";
    const std::int64_t days = seconds / 86400;
    const std::int64_t hours = (seconds % 86400) / 3600;
    const std::int64_t minutes = std::max<std::int64_t>(1, (seconds % 3600) / 60);
    wchar_t buffer[64] = {};
    if (days > 0) std::swprintf(buffer, 64, L"%lldd %lldh", static_cast<long long>(days), static_cast<long long>(hours));
    else if (hours > 0) std::swprintf(buffer, 64, L"%lldh %lldm", static_cast<long long>(hours), static_cast<long long>(minutes));
    else std::swprintf(buffer, 64, L"%lldm", static_cast<long long>(minutes));
    return buffer;
}

std::wstring FormatResetCountdown(std::int64_t targetUnix, std::int64_t nowUnix) {
    if (targetUnix <= nowUnix) return L"等待更新";
    return FormatDuration(targetUnix - nowUnix) + L"后重置";
}

std::wstring FormatUpdatedText(std::int64_t updatedUnix, std::int64_t nowUnix) {
    if (updatedUnix <= 0) return L"更新时间未知";
    if (nowUnix <= updatedUnix + 59) return L"刚刚更新";
    const std::int64_t delta = nowUnix - updatedUnix;
    wchar_t buffer[64] = {};
    if (delta < 3600) std::swprintf(buffer, 64, L"%lld 分钟前", static_cast<long long>(delta / 60));
    else if (delta < 86400) std::swprintf(buffer, 64, L"%lld 小时前", static_cast<long long>(delta / 3600));
    else std::swprintf(buffer, 64, L"%lld 天前", static_cast<long long>(delta / 86400));
    return buffer;
}

std::wstring SourceLabel(DataSource source) {
    if (source == DataSource::Cli) return L"Codex CLI";
    if (source == DataSource::Session) return L"桌面会话";
    return L"未连接";
}

bool ParseIso8601Utc(std::wstring_view value, std::int64_t& unixSeconds) {
    if (value.size() < 19) return false;
    int year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;
    if (std::swscanf(std::wstring(value.substr(0, 19)).c_str(), L"%4d-%2d-%2dT%2d:%2d:%2d", &year, &month, &day, &hour, &minute, &second) != 6) return false;
    if (year < 1601 || month < 1 || month > 12 || day < 1 || day > 31 || hour > 23 || minute > 59 || second > 60) return false;
    SYSTEMTIME systemTime{};
    systemTime.wYear = static_cast<WORD>(year); systemTime.wMonth = static_cast<WORD>(month); systemTime.wDay = static_cast<WORD>(day);
    systemTime.wHour = static_cast<WORD>(hour); systemTime.wMinute = static_cast<WORD>(minute); systemTime.wSecond = static_cast<WORD>(second);
    FILETIME fileTime{};
    if (!SystemTimeToFileTime(&systemTime, &fileTime)) return false;
    std::int64_t epoch = FileTimeToUnix(fileTime);
    std::size_t zonePosition = 19;
    if (zonePosition < value.size() && value[zonePosition] == L'.') {
        ++zonePosition;
        while (zonePosition < value.size() && value[zonePosition] >= L'0' && value[zonePosition] <= L'9') ++zonePosition;
    }
    int offsetSeconds = 0;
    if (zonePosition < value.size() && value[zonePosition] != L'Z' && value[zonePosition] != L'z') {
        if (zonePosition + 6 > value.size() || (value[zonePosition] != L'+' && value[zonePosition] != L'-') || value[zonePosition + 3] != L':') return false;
        int offsetHour = 0, offsetMinute = 0;
        if (std::swscanf(std::wstring(value.substr(zonePosition + 1, 5)).c_str(), L"%2d:%2d", &offsetHour, &offsetMinute) != 2) return false;
        offsetSeconds = (offsetHour * 60 + offsetMinute) * 60;
        if (value[zonePosition] == L'-') offsetSeconds = -offsetSeconds;
    }
    unixSeconds = epoch - offsetSeconds;
    return true;
}

std::vector<double> NormalizeDailyTokens(const std::vector<double>& source) {
    std::vector<double> result(30, 0.0);
    const std::size_t count = std::min<std::size_t>(30, source.size());
    const std::size_t sourceStart = source.size() - count;
    const std::size_t destinationStart = 30 - count;
    for (std::size_t i = 0; i < count; ++i) {
        const double value = source[sourceStart + i];
        result[destinationStart + i] = std::isfinite(value) ? std::max(0.0, value) : 0.0;
    }
    return result;
}

}  // namespace card
