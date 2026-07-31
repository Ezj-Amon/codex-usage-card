#include "data_provider.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "yyjson.h"

namespace card {
namespace {

constexpr DWORD kCliTimeoutMs = 8000;
constexpr std::size_t kMaximumSessionTail = 8 * 1024 * 1024;

std::int64_t UnixNow() {
    FILETIME ft{};
    GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER value{};
    value.LowPart = ft.dwLowDateTime;
    value.HighPart = ft.dwHighDateTime;
    constexpr std::uint64_t kEpochDifference = 116444736000000000ULL;
    return value.QuadPart < kEpochDifference ? 0 : static_cast<std::int64_t>((value.QuadPart - kEpochDifference) / 10000000ULL);
}

bool FileExists(const std::wstring& path) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring Lower(std::wstring value) {
    for (wchar_t& ch : value) ch = static_cast<wchar_t>(towlower(ch));
    return value;
}

std::wstring ResolveCli(const std::wstring& configured) {
    if (!configured.empty() && FileExists(configured)) return configured;
    for (const wchar_t* name : {L"codex.cmd", L"codex.exe"}) {
        wchar_t buffer[32768] = {};
        const DWORD length = SearchPathW(nullptr, name, nullptr, static_cast<DWORD>(std::size(buffer)), buffer, nullptr);
        if (length > 0 && length < std::size(buffer)) {
            std::wstring resolved(buffer, length);
            if (Lower(resolved).find(L"\\windowsapps\\") == std::wstring::npos) return resolved;
        }
    }
    return {};
}

struct Candidate {
    std::wstring path;
    FILETIME modified{};
};

bool Newer(const FILETIME& left, const FILETIME& right) {
    return CompareFileTime(&left, &right) > 0;
}

void EnumerateJsonl(const std::wstring& directory, std::vector<Candidate>& candidates, int depth) {
    if (depth > 6) return;
    WIN32_FIND_DATAW data{};
    HANDLE find = FindFirstFileW((directory + L"\\*").c_str(), &data);
    if (find == INVALID_HANDLE_VALUE) return;
    do {
        if (wcscmp(data.cFileName, L".") == 0 || wcscmp(data.cFileName, L"..") == 0) continue;
        const std::wstring path = directory + L"\\" + data.cFileName;
        if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            EnumerateJsonl(path, candidates, depth + 1);
        } else {
            const std::wstring name = Lower(data.cFileName);
            if (name.size() >= 6 && name.substr(name.size() - 6) == L".jsonl") {
                candidates.push_back({path, data.ftLastWriteTime});
            }
        }
    } while (FindNextFileW(find, &data));
    FindClose(find);
}

bool ReadFileTail(const std::wstring& path, std::string& output) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart <= 0) { CloseHandle(file); return false; }
    const std::uint64_t count = std::min<std::uint64_t>(static_cast<std::uint64_t>(size.QuadPart), kMaximumSessionTail);
    LARGE_INTEGER start{};
    start.QuadPart = size.QuadPart - static_cast<LONGLONG>(count);
    SetFilePointerEx(file, start, nullptr, FILE_BEGIN);
    output.resize(static_cast<std::size_t>(count));
    DWORD read = 0;
    const bool ok = ReadFile(file, output.data(), static_cast<DWORD>(count), &read, nullptr) != FALSE;
    CloseHandle(file);
    if (!ok) { output.clear(); return false; }
    output.resize(read);
    return true;
}

bool ParseLatestLine(const std::string& text, UsageData& data, std::wstring& error) {
    std::size_t end = text.size();
    while (end > 0) {
        const std::size_t newline = text.rfind('\n', end - 1);
        const std::size_t start = newline == std::string::npos ? 0 : newline + 1;
        std::string_view line(text.data() + start, end - start);
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.remove_suffix(1);
        if (line.find("rate_limits") != std::string_view::npos && line.find("token_count") != std::string_view::npos) {
            if (ParseSessionEventLine(line, data, error)) return true;
        }
        if (newline == std::string::npos) break;
        end = newline;
    }
    error = L"近期会话中没有账户额度快照";
    return false;
}

struct SessionUsageSample {
    bool available = false;
    double inputTokens = 0.0;
    double cachedInputTokens = 0.0;
    double cacheWriteInputTokens = 0.0;
    double outputTokens = 0.0;
    double totalTokens = 0.0;
    double recentTokens = 0.0;
    std::wstring model;
};

double JsonNumber(yyjson_val* object, const char* key) {
    yyjson_val* value = object ? yyjson_obj_get(object, key) : nullptr;
    return value && yyjson_is_num(value) ? std::max(0.0, yyjson_get_num(value)) : 0.0;
}

std::wstring JsonWide(yyjson_val* object, const char* key) {
    yyjson_val* value = object ? yyjson_obj_get(object, key) : nullptr;
    if (!value || !yyjson_is_str(value)) return {};
    return Utf8ToWide(std::string_view(yyjson_get_str(value), yyjson_get_len(value)));
}

bool ParseSessionUsageTail(const std::string& text, SessionUsageSample& sample) {
    bool foundUsage = false;
    bool foundModel = false;
    std::size_t end = text.size();
    while (end > 0 && (!foundUsage || !foundModel)) {
        const std::size_t newline = text.rfind('\n', end - 1);
        const std::size_t start = newline == std::string::npos ? 0 : newline + 1;
        std::string_view line(text.data() + start, end - start);
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.remove_suffix(1);
        const bool usageCandidate = !foundUsage && line.find("token_count") != std::string_view::npos &&
                                    line.find("total_token_usage") != std::string_view::npos;
        const bool modelCandidate = !foundModel && line.find("turn_context") != std::string_view::npos &&
                                    line.find("\"model\"") != std::string_view::npos;
        if (usageCandidate || modelCandidate) {
            yyjson_doc* doc = yyjson_read(const_cast<char*>(line.data()), line.size(), 0);
            yyjson_val* root = doc ? yyjson_doc_get_root(doc) : nullptr;
            yyjson_val* payload = root && yyjson_is_obj(root) ? yyjson_obj_get(root, "payload") : nullptr;
            if (usageCandidate && payload) {
                yyjson_val* info = yyjson_obj_get(payload, "info");
                yyjson_val* total = info ? yyjson_obj_get(info, "total_token_usage") : nullptr;
                yyjson_val* recent = info ? yyjson_obj_get(info, "last_token_usage") : nullptr;
                if (total && yyjson_is_obj(total)) {
                    sample.inputTokens = JsonNumber(total, "input_tokens");
                    sample.cachedInputTokens = JsonNumber(total, "cached_input_tokens");
                    sample.cacheWriteInputTokens = JsonNumber(total, "cache_write_input_tokens");
                    sample.outputTokens = JsonNumber(total, "output_tokens");
                    sample.totalTokens = JsonNumber(total, "total_tokens");
                    sample.recentTokens = JsonNumber(recent, "total_tokens");
                    foundUsage = sample.totalTokens > 0.0;
                }
            }
            if (modelCandidate && payload) {
                sample.model = JsonWide(payload, "model");
                foundModel = !sample.model.empty();
            }
            if (doc) yyjson_doc_free(doc);
        }
        if (newline == std::string::npos) break;
        end = newline;
    }
    sample.available = foundUsage;
    return foundUsage;
}

int LocalDayKey(const FILETIME& utc) {
    FILETIME local{};
    SYSTEMTIME time{};
    if (!FileTimeToLocalFileTime(&utc, &local) || !FileTimeToSystemTime(&local, &time)) return 0;
    return static_cast<int>(time.wYear) * 10000 + static_cast<int>(time.wMonth) * 100 + time.wDay;
}

std::array<int, 30> RecentDayKeys() {
    std::array<int, 30> result{};
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    ULARGE_INTEGER value{};
    value.LowPart = now.dwLowDateTime;
    value.HighPart = now.dwHighDateTime;
    constexpr std::uint64_t dayTicks = 86400ULL * 10000000ULL;
    for (std::size_t i = 0; i < result.size(); ++i) {
        ULARGE_INTEGER day{};
        day.QuadPart = value.QuadPart - dayTicks * (result.size() - 1 - i);
        FILETIME utc{day.LowPart, day.HighPart};
        result[i] = LocalDayKey(utc);
    }
    return result;
}

void EnrichWithSessionUsage(UsageData& data) {
    wchar_t profile[32768] = {};
    const DWORD length = GetEnvironmentVariableW(L"USERPROFILE", profile, static_cast<DWORD>(std::size(profile)));
    if (length == 0 || length >= std::size(profile)) return;
    std::vector<Candidate> candidates;
    EnumerateJsonl(std::wstring(profile, length) + L"\\.codex\\sessions", candidates, 0);
    std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) { return Newer(a.modified, b.modified); });
    if (candidates.size() > 256) candidates.resize(256);

    const std::array<int, 30> dayKeys = RecentDayKeys();
    TokenMetrics metrics;
    metrics.dailyTokens.assign(30, 0.0);
    metrics.dailyCosts.assign(30, 0.0);
    bool haveCost = false;
    bool haveRecent = false;
    std::vector<std::pair<std::wstring, double>> modelTotals;
    for (const Candidate& candidate : candidates) {
        const int dayKey = LocalDayKey(candidate.modified);
        const auto day = std::find(dayKeys.begin(), dayKeys.end(), dayKey);
        if (day == dayKeys.end()) continue;
        std::string text;
        SessionUsageSample sample;
        if (!ReadFileTail(candidate.path, text) || !ParseSessionUsageTail(text, sample)) continue;
        const std::size_t index = static_cast<std::size_t>(std::distance(dayKeys.begin(), day));
        metrics.dailyTokens[index] += sample.totalTokens;
        const double cost = EstimateTokenCost(sample.model, sample.inputTokens, sample.cachedInputTokens,
                                              sample.cacheWriteInputTokens, sample.outputTokens);
        if (cost >= 0.0) {
            metrics.dailyCosts[index] += cost;
            haveCost = true;
        }
        if (!haveRecent) {
            metrics.recentTokens = sample.recentTokens;
            haveRecent = true;
        }
        if (!sample.model.empty()) {
            auto model = std::find_if(modelTotals.begin(), modelTotals.end(), [&](const auto& entry) { return entry.first == sample.model; });
            if (model == modelTotals.end()) modelTotals.push_back({sample.model, sample.totalTokens});
            else model->second += sample.totalTokens;
        }
    }
    for (std::size_t i = 0; i < 30; ++i) {
        metrics.tokens30d += metrics.dailyTokens[i];
        metrics.cost30d += metrics.dailyCosts[i];
        metrics.peakDailyTokens = std::max(metrics.peakDailyTokens, metrics.dailyTokens[i]);
        metrics.peakDailyCost = std::max(metrics.peakDailyCost, metrics.dailyCosts[i]);
    }
    metrics.todayTokens = metrics.dailyTokens.back();
    metrics.todayEstimatedCost = metrics.dailyCosts.back();
    metrics.available = metrics.tokens30d > 0.0;
    metrics.estimatedCostAvailable = haveCost;
    if (!modelTotals.empty()) {
        metrics.model = std::max_element(modelTotals.begin(), modelTotals.end(),
            [](const auto& left, const auto& right) { return left.second < right.second; })->first;
    }
    if (metrics.available) data.tokens = std::move(metrics);
}

bool WritePipe(HANDLE pipe, std::string_view value) {
    DWORD written = 0;
    return WriteFile(pipe, value.data(), static_cast<DWORD>(value.size()), &written, nullptr) && written == value.size();
}

int JsonRpcId(std::string_view line) {
    yyjson_doc* doc = yyjson_read(const_cast<char*>(line.data()), line.size(), 0);
    if (!doc) return -1;
    yyjson_val* root = yyjson_doc_get_root(doc);
    yyjson_val* id = root && yyjson_is_obj(root) ? yyjson_obj_get(root, "id") : nullptr;
    const int result = id && yyjson_is_int(id) ? static_cast<int>(yyjson_get_sint(id)) : -1;
    yyjson_doc_free(doc);
    return result;
}

bool ReadRpcLine(HANDLE output, HANDLE process, DWORD startedAt, std::string& line) {
    line.clear();
    while (GetTickCount() - startedAt < kCliTimeoutMs) {
        DWORD available = 0;
        if (!PeekNamedPipe(output, nullptr, 0, nullptr, &available, nullptr)) return false;
        if (available == 0) {
            if (WaitForSingleObject(process, 0) == WAIT_OBJECT_0) return false;
            Sleep(10);
            continue;
        }
        char ch = 0;
        DWORD read = 0;
        if (!ReadFile(output, &ch, 1, &read, nullptr) || read != 1) return false;
        if (ch == '\n') return !line.empty();
        if (ch != '\r' && line.size() < 2 * 1024 * 1024) line.push_back(ch);
    }
    return false;
}

RefreshResult RefreshCli(const std::wstring& cliPath) {
    RefreshResult result;
    result.cliFound = true;

    SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE stdoutRead = nullptr, stdoutWrite = nullptr, stdinRead = nullptr, stdinWrite = nullptr;
    if (!CreatePipe(&stdoutRead, &stdoutWrite, &security, 0) || !CreatePipe(&stdinRead, &stdinWrite, &security, 0)) {
        result.error = L"无法创建 Codex 通信管道";
        return result;
    }
    SetHandleInformation(stdoutRead, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(stdinWrite, HANDLE_FLAG_INHERIT, 0);
    HANDLE nullOutput = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &security,
                                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);

    std::wstring command;
    if (Lower(cliPath).ends_with(L".cmd")) {
        wchar_t shell[32768] = {};
        GetEnvironmentVariableW(L"ComSpec", shell, static_cast<DWORD>(std::size(shell)));
        command = L"\"" + std::wstring(shell) + L"\" /d /s /c \"\"" + cliPath + L"\" app-server\"";
    } else {
        command = L"\"" + cliPath + L"\" app-server";
    }
    std::vector<wchar_t> mutableCommand(command.begin(), command.end());
    mutableCommand.push_back(L'\0');

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_HIDE;
    startup.hStdInput = stdinRead;
    startup.hStdOutput = stdoutWrite;
    startup.hStdError = nullOutput;
    PROCESS_INFORMATION process{};
    const BOOL created = CreateProcessW(nullptr, mutableCommand.data(), nullptr, nullptr, TRUE,
                                        CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process);
    CloseHandle(stdinRead);
    CloseHandle(stdoutWrite);
    if (nullOutput != INVALID_HANDLE_VALUE) CloseHandle(nullOutput);
    if (!created) {
        CloseHandle(stdoutRead); CloseHandle(stdinWrite);
        result.error = L"无法启动可访问的 Codex CLI";
        return result;
    }

    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
        info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &info, sizeof(info));
        AssignProcessToJobObject(job, process.hProcess);
    }
    CloseHandle(process.hThread);
    const DWORD startedAt = GetTickCount();
    const std::string initialize = "{\"method\":\"initialize\",\"id\":1,\"params\":{\"clientInfo\":{\"name\":\"codex_usage_card\",\"title\":\"Codex Usage Card\",\"version\":\"2.0.0\"},\"capabilities\":{}}}\n";
    bool initialized = WritePipe(stdinWrite, initialize);
    std::string line;
    while (initialized && ReadRpcLine(stdoutRead, process.hProcess, startedAt, line)) {
        if (JsonRpcId(line) == 1) break;
    }
    if (initialized) {
        initialized = WritePipe(stdinWrite, "{\"method\":\"initialized\",\"params\":{}}\n") &&
                      WritePipe(stdinWrite, "{\"method\":\"account/read\",\"id\":2,\"params\":{\"refreshToken\":false}}\n") &&
                      WritePipe(stdinWrite, "{\"method\":\"account/rateLimits/read\",\"id\":3,\"params\":{}}\n") &&
                      WritePipe(stdinWrite, "{\"method\":\"account/usage/read\",\"id\":4,\"params\":{}}\n");
    }

    std::string accountLine, limitsLine, usageLine;
    while (initialized && GetTickCount() - startedAt < kCliTimeoutMs && (accountLine.empty() || limitsLine.empty() || usageLine.empty())) {
        if (!ReadRpcLine(stdoutRead, process.hProcess, startedAt, line)) break;
        const int id = JsonRpcId(line);
        if (id == 2) accountLine = line;
        else if (id == 3) limitsLine = line;
        else if (id == 4) usageLine = line;
    }
    CloseHandle(stdinWrite);
    CloseHandle(stdoutRead);
    if (WaitForSingleObject(process.hProcess, 500) != WAIT_OBJECT_0) TerminateProcess(process.hProcess, 0);
    CloseHandle(process.hProcess);
    if (job) CloseHandle(job);

    UsageData data = EmptyUsage();
    std::wstring parseError;
    if (!accountLine.empty()) ParseAccountResponse(accountLine, data, parseError);
    if (limitsLine.empty() || !ParseRateLimitsResponse(limitsLine, data, parseError)) {
        result.error = parseError.empty() ? L"Codex CLI 未返回账户额度" : parseError;
        return result;
    }
    if (!usageLine.empty()) {
        std::wstring optionalError;
        ParseAccountUsageResponse(usageLine, data, optionalError);
    }
    data.source = DataSource::Cli;
    data.fetchedAt = UnixNow();
    if (data.plan.empty()) data.plan = L"当前账户";
    result.data = std::move(data);
    result.success = true;
    result.diagnostic = L"官方 Codex app-server";
    return result;
}

}  // namespace

RefreshResult ReadLatestSessionSnapshot() {
    RefreshResult result;
    wchar_t profile[32768] = {};
    const DWORD length = GetEnvironmentVariableW(L"USERPROFILE", profile, static_cast<DWORD>(std::size(profile)));
    if (length == 0 || length >= std::size(profile)) {
        result.error = L"无法定位用户目录";
        return result;
    }
    const std::wstring sessions = std::wstring(profile, length) + L"\\.codex\\sessions";
    std::vector<Candidate> candidates;
    EnumerateJsonl(sessions, candidates, 0);
    std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) { return Newer(a.modified, b.modified); });
    if (candidates.size() > 32) candidates.resize(32);
    for (const Candidate& candidate : candidates) {
        std::string text;
        if (!ReadFileTail(candidate.path, text)) continue;
        UsageData data;
        std::wstring error;
        if (ParseLatestLine(text, data, error)) {
            result.data = std::move(data);
            result.success = true;
            result.sessionPath = candidate.path;
            result.diagnostic = L"Codex 桌面会话快照";
            return result;
        }
    }
    result.error = candidates.empty() ? L"没有找到 Codex 会话" : L"近期会话中没有账户额度快照";
    return result;
}

RefreshResult RefreshCurrentAccount(const std::wstring& configuredCliPath, bool allowCli) {
    RefreshResult result;
    if (allowCli) {
        const std::wstring cli = ResolveCli(configuredCliPath);
        if (!cli.empty()) {
            RefreshResult cliResult = RefreshCli(cli);
            if (cliResult.success) {
                EnrichWithSessionUsage(cliResult.data);
                return cliResult;
            }
            RefreshResult session = ReadLatestSessionSnapshot();
            session.cliFound = true;
            if (!session.success) session.error = cliResult.error + L"；" + session.error;
            if (session.success) EnrichWithSessionUsage(session.data);
            return session;
        }
    }
    result = ReadLatestSessionSnapshot();
    if (result.success) EnrichWithSessionUsage(result.data);
    return result;
}

}  // namespace card
