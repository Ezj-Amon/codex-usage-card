#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <gdiplus.h>
#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "core.hpp"
#include "data_provider.hpp"
#include "yyjson.h"

using namespace Gdiplus;

namespace {

constexpr wchar_t kWindowClass[] = L"CodexUsageCard.NativeWindow";
constexpr wchar_t kWindowTitle[] = L"Codex Usage Card";
constexpr wchar_t kMutexName[] = L"Local\\CodexUsageCard.SingleInstance";
constexpr UINT kTrayMessage = WM_APP + 1;
constexpr UINT kShowExistingMessage = WM_APP + 2;
constexpr UINT kDataReadyMessage = WM_APP + 3;
constexpr UINT kAnimationTickMessage = WM_APP + 4;
constexpr UINT kTestCollapseMessage = WM_APP + 20;
constexpr UINT kTestExpandMessage = WM_APP + 21;
constexpr UINT kTestPinMessage = WM_APP + 22;
constexpr UINT kTestScaleMessage = WM_APP + 23;
constexpr UINT_PTR kRefreshTimer = 1;
constexpr UINT_PTR kClockTimer = 2;
constexpr UINT_PTR kInteractionTimer = 3;
constexpr int kHotkeyId = 0x4C31;

constexpr float kShadow = 8.0f;
constexpr float kCardWidth = 420.0f;
constexpr float kCardHeight = 576.0f;
constexpr ULONGLONG kSessionRefreshMs = 2000;
constexpr ULONGLONG kCliRefreshMs = 300000;
constexpr DWORD kAnimationTickMs = 8;
constexpr double kMoveAnimationMs = 220.0;

enum class DockEdge { None, Left, Right, Top };

enum MenuCommand : UINT {
    CmdToggleVisible = 1001,
    CmdRefresh,
    CmdDiagnostics,
    CmdToggleTopmost,
    CmdToggleClickThrough,
    CmdToggleAutoHide,
    CmdToggleStartup,
    CmdResetPosition,
    CmdScale80,
    CmdScale100,
    CmdScale120,
    CmdOpacity65,
    CmdOpacity70,
    CmdOpacity80,
    CmdOpacity90,
    CmdOpacity95,
    CmdExit
};

struct AppState {
    HINSTANCE instance = nullptr;
    HWND window = nullptr;
    HANDLE mutex = nullptr;
    ULONG_PTR gdiplusToken = 0;
    HICON trayIcon = nullptr;
    UINT taskbarCreated = 0;
    UINT dpi = 96;
    double userScale = 1.0;
    double visualScale = 1.0;
    double scaleAnimationFrom = 1.0;
    ULONGLONG scaleAnimationStarted = 0;
    int scaleAnchorX = 0;
    int scaleAnchorY = 0;
    double backgroundOpacity = 0.80;
    bool topmost = true;
    bool clickThrough = false;
    bool visible = true;
    bool autoHideEnabled = true;
    bool pointerInside = false;
    bool trackingMouse = false;
    bool menuOpen = false;
    bool dragging = false;
    bool collapsed = false;
    bool temporaryExpanded = false;
    bool pinnedExpanded = false;
    DockEdge dockEdge = DockEdge::None;
    RECT dockWork{};
    bool hasDockWork = false;
    int savedX = INT_MIN;
    int savedY = INT_MIN;
    int expandedX = INT_MIN;
    int expandedY = INT_MIN;
    LONG refreshInProgress = 0;
    ULONGLONG nextRefreshTick = 0;
    ULONGLONG nextSessionDiscoveryTick = 0;
    ULONGLONG hideDueTick = 0;
    bool moveAnimating = false;
    int moveStartX = 0;
    int moveStartY = 0;
    int moveTargetX = 0;
    int moveTargetY = 0;
    ULONGLONG moveAnimationStarted = 0;
    bool renderPending = false;
    HANDLE animationTimer = nullptr;
    LONG animationTickPending = 0;
    std::wstring lastClockSignature;
    card::UsageData usage = card::EmptyUsage();
    std::wstring dataErrorText;
    std::wstring dataDiagnostic;
    std::wstring sessionPath;
    FILETIME sessionWriteTime{};
    bool hasSessionWriteTime = false;
    std::wstring dataDirectory;
    std::wstring settingsPath;
    std::wstring configuredCliPath;
    std::wstring capturePath;
    bool captureAfterData = false;
    bool exitAfterCapture = false;
    bool dataLoaded = false;
    bool testMode = false;
    bool testSkipRefresh = false;
};

AppState g_app;

struct CachedFont {
    std::wstring family;
    int sizeTenths = 0;
    bool bold = false;
    std::unique_ptr<Font> font;
};

std::vector<CachedFont> g_fonts;
std::vector<BYTE> g_cachedPixels;
int g_cachedPixelWidth = 0;
int g_cachedPixelHeight = 0;

std::int64_t UnixNow() {
    FILETIME ft{};
    GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER value{};
    value.LowPart = ft.dwLowDateTime;
    value.HighPart = ft.dwHighDateTime;
    constexpr std::uint64_t kEpochDifference = 116444736000000000ULL;
    return value.QuadPart < kEpochDifference ? 0 : static_cast<std::int64_t>((value.QuadPart - kEpochDifference) / 10000000ULL);
}

std::wstring ClockSignature(std::int64_t now) {
    const bool stale = g_app.usage.fetchedAt <= 0 || now - g_app.usage.fetchedAt >= 600;
    return std::to_wstring(now / 60) + L":" + (stale ? L"1" : L"0");
}

double DeviceScale() {
    return (static_cast<double>(g_app.dpi) / 96.0) * g_app.visualScale;
}

float CardHeightDip() {
    return kCardHeight;
}

int WindowWidth() {
    return static_cast<int>(std::lround((kCardWidth + kShadow * 2.0f) * DeviceScale()));
}

int WindowHeight() {
    return static_cast<int>(std::lround((CardHeightDip() + kShadow * 2.0f) * DeviceScale()));
}

bool IsStale() {
    return g_app.usage.fetchedAt <= 0 || UnixNow() - g_app.usage.fetchedAt >= 600;
}

bool ReadUtf8File(const std::wstring& path, std::string& output) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 0 || size.QuadPart > 4 * 1024 * 1024) { CloseHandle(file); return false; }
    output.resize(static_cast<std::size_t>(size.QuadPart));
    DWORD read = 0;
    const bool ok = output.empty() || ReadFile(file, output.data(), static_cast<DWORD>(output.size()), &read, nullptr);
    CloseHandle(file);
    if (!ok) return false;
    output.resize(read);
    return true;
}

bool WriteUtf8File(const std::wstring& path, std::string_view content) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool ok = WriteFile(file, content.data(), static_cast<DWORD>(content.size()), &written, nullptr) && written == content.size();
    CloseHandle(file);
    return ok;
}

bool GetWriteTime(const std::wstring& path, FILETIME& output) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) return false;
    output = data.ftLastWriteTime;
    return true;
}

bool SameFileTime(const FILETIME& left, const FILETIME& right) {
    return left.dwLowDateTime == right.dwLowDateTime && left.dwHighDateTime == right.dwHighDateTime;
}

std::wstring JsonWide(yyjson_val* root, const char* key) {
    yyjson_val* value = yyjson_obj_get(root, key);
    return value && yyjson_is_str(value) ? card::Utf8ToWide(yyjson_get_str(value)) : std::wstring{};
}

DockEdge ParseDockEdge(const std::wstring& value) {
    if (value == L"left") return DockEdge::Left;
    if (value == L"right") return DockEdge::Right;
    if (value == L"top") return DockEdge::Top;
    return DockEdge::None;
}

const char* DockEdgeText(DockEdge edge) {
    if (edge == DockEdge::Left) return "left";
    if (edge == DockEdge::Right) return "right";
    if (edge == DockEdge::Top) return "top";
    return "none";
}

void InitializeDataPaths() {
    wchar_t localAppData[MAX_PATH] = {};
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA | CSIDL_FLAG_CREATE, nullptr, SHGFP_TYPE_CURRENT, localAppData))) {
        GetTempPathW(MAX_PATH, localAppData);
    }
    g_app.dataDirectory = std::wstring(localAppData) + L"\\CodexUsageCard";
    SHCreateDirectoryExW(nullptr, g_app.dataDirectory.c_str(), nullptr);
    g_app.settingsPath = g_app.dataDirectory + L"\\settings.json";
}

void LoadSettings() {
    std::string text;
    if (!ReadUtf8File(g_app.settingsPath, text)) return;
    yyjson_doc* doc = yyjson_read(text.data(), text.size(), 0);
    if (!doc) return;
    yyjson_val* root = yyjson_doc_get_root(doc);
    if (root && yyjson_is_obj(root)) {
        auto getBool = [root](const char* name, bool fallback) {
            yyjson_val* value = yyjson_obj_get(root, name);
            return value && yyjson_is_bool(value) ? yyjson_get_bool(value) : fallback;
        };
        auto getInt = [root](const char* name, int fallback) {
            yyjson_val* value = yyjson_obj_get(root, name);
            return value && yyjson_is_int(value) ? static_cast<int>(yyjson_get_sint(value)) : fallback;
        };
        auto getDouble = [root](const char* name, double fallback) {
            yyjson_val* value = yyjson_obj_get(root, name);
            return value && yyjson_is_num(value) ? yyjson_get_num(value) : fallback;
        };
        g_app.savedX = getInt("windowX", INT_MIN);
        g_app.savedY = getInt("windowY", INT_MIN);
        g_app.expandedX = g_app.savedX;
        g_app.expandedY = g_app.savedY;
        g_app.userScale = std::clamp(getDouble("scale", 1.0), 0.8, 1.2);
        g_app.visualScale = g_app.userScale;
        g_app.backgroundOpacity = std::clamp(getDouble("backgroundOpacity", 0.80), 0.65, 0.95);
        g_app.topmost = getBool("topmost", true);
        g_app.clickThrough = getBool("clickThrough", false);
        g_app.visible = getBool("visible", true);
        g_app.autoHideEnabled = getBool("autoHideEnabled", true);
        g_app.dockEdge = ParseDockEdge(JsonWide(root, "dockEdge"));
        g_app.configuredCliPath = JsonWide(root, "codexCliPath");
    }
    yyjson_doc_free(doc);
}

void SaveSettings() {
    if (!g_app.window || g_app.testMode) return;
    RECT rect{};
    GetWindowRect(g_app.window, &rect);
    int x = rect.left, y = rect.top;
    if (g_app.dockEdge != DockEdge::None && g_app.expandedX != INT_MIN) { x = g_app.expandedX; y = g_app.expandedY; }
    std::string cli = card::WideToUtf8(g_app.configuredCliPath);
    std::string escapedCli;
    for (char ch : cli) { if (ch == '\\' || ch == '"') escapedCli.push_back('\\'); escapedCli.push_back(ch); }
    char json[1024] = {};
    const int length = std::snprintf(json, sizeof(json),
        "{\n  \"windowX\": %d,\n  \"windowY\": %d,\n  \"scale\": %.1f,\n  \"backgroundOpacity\": %.2f,\n  \"topmost\": %s,\n  \"clickThrough\": %s,\n  \"visible\": %s,\n  \"autoHideEnabled\": %s,\n  \"dockEdge\": \"%s\",\n  \"codexCliPath\": \"%s\"\n}\n",
        x, y, g_app.userScale, g_app.backgroundOpacity, g_app.topmost ? "true" : "false",
        g_app.clickThrough ? "true" : "false", g_app.visible ? "true" : "false",
        g_app.autoHideEnabled ? "true" : "false", DockEdgeText(g_app.dockEdge), escapedCli.c_str());
    if (length > 0) WriteUtf8File(g_app.settingsPath, std::string_view(json, static_cast<std::size_t>(length)));
}

void AddRoundedPath(GraphicsPath& path, float x, float y, float width, float height, float radius) {
    const float diameter = radius * 2.0f;
    path.AddArc(x, y, diameter, diameter, 180.0f, 90.0f);
    path.AddArc(x + width - diameter, y, diameter, diameter, 270.0f, 90.0f);
    path.AddArc(x + width - diameter, y + height - diameter, diameter, diameter, 0.0f, 90.0f);
    path.AddArc(x, y + height - diameter, diameter, diameter, 90.0f, 90.0f);
    path.CloseFigure();
}

void FillRounded(Graphics& graphics, const Color& color, float x, float y, float width, float height, float radius) {
    SolidBrush brush(color);
    GraphicsPath path;
    AddRoundedPath(path, x, y, width, height, std::min(radius, std::min(width, height) / 2.0f));
    graphics.FillPath(&brush, &path);
}

void DrawText(Graphics& graphics, const std::wstring& text, float x, float y, float width, float height,
              float size, bool bold, const Color& color, StringAlignment alignment = StringAlignmentNear,
              const wchar_t* family = L"Segoe UI") {
    const int sizeTenths = static_cast<int>(std::lround(size * 10.0f));
    Font* font = nullptr;
    for (CachedFont& cached : g_fonts) {
        if (cached.family == family && cached.sizeTenths == sizeTenths && cached.bold == bold) {
            font = cached.font.get();
            break;
        }
    }
    if (!font) {
        CachedFont cached;
        cached.family = family;
        cached.sizeTenths = sizeTenths;
        cached.bold = bold;
        cached.font = std::make_unique<Font>(family, size, bold ? FontStyleBold : FontStyleRegular, UnitPixel);
        font = cached.font.get();
        g_fonts.push_back(std::move(cached));
    }
    SolidBrush brush(color);
    StringFormat format(StringFormat::GenericTypographic());
    format.SetFormatFlags(StringFormatFlagsNoWrap | StringFormatFlagsNoClip);
    format.SetAlignment(alignment);
    RectF bounds(x, y, width, height);
    graphics.DrawString(text.c_str(), static_cast<INT>(text.size()), font, bounds, &format, &brush);
}

BYTE CardAlpha() {
    HIGHCONTRASTW contrast{};
    contrast.cbSize = sizeof(contrast);
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) && (contrast.dwFlags & HCF_HIGHCONTRASTON)) return 250;
    return static_cast<BYTE>(std::lround(g_app.backgroundOpacity * 255.0));
}

void DrawQuota(Graphics& graphics, const card::QuotaPeriod& period, const std::wstring& label,
               float y, std::int64_t now, bool showMarkers) {
    constexpr float left = 27.0f;
    constexpr float width = 366.0f;
    const Color primary(255, 45, 43, 40);
    const Color muted(255, 116, 112, 108);
    const Color accent(255, 94, 169, 183);
    const Color track(180, 203, 199, 196);
    DrawText(graphics, label, left, y, width, 27, 18.5f, true, primary);
    const float barY = y + 30.0f;
    FillRounded(graphics, track, left, barY, width, 8.0f, 4.0f);
    if (period.available) {
        const float fill = width * static_cast<float>(card::ClampPercent(period.remainingPercent) / 100.0);
        if (fill > 0.5f) FillRounded(graphics, accent, left, barY, fill, 8.0f, 4.0f);
        if (showMarkers) {
            SolidBrush marker(Color(220, 82, 78, 74));
            graphics.FillRectangle(&marker, left + width * .20f - 1.0f, barY - 1.0f, 2.0f, 10.0f);
            graphics.FillRectangle(&marker, left + width * .50f - 1.0f, barY - 1.0f, 2.0f, 10.0f);
        }
        wchar_t remaining[64] = {};
        if (period.resetsAt > 0 && period.resetsAt <= now) wcscpy_s(remaining, L"— 等待更新");
        else std::swprintf(remaining, 64, L"%.0f%% 剩余", card::ClampPercent(period.remainingPercent));
        DrawText(graphics, remaining, left, y + 47.0f, width * 0.5f, 22, 13.5f, false, primary);
        const std::wstring reset = period.resetsAt > now ? card::FormatResetCountdown(period.resetsAt, now) : L"等待 Codex 更新";
        DrawText(graphics, reset, left + width * 0.42f, y + 47.0f, width * 0.58f, 22, 12.0f, false, muted, StringAlignmentFar);
    } else {
        DrawText(graphics, L"暂无数据", left, y + 47.0f, width * 0.5f, 22, 13.5f, false, muted);
        DrawText(graphics, L"等待 Codex 返回", left + width * .42f, y + 47.0f, width * .58f, 22, 12.0f, false, muted, StringAlignmentFar);
    }
}

void DrawCard(Graphics& graphics) {
    graphics.SetSmoothingMode(SmoothingModeAntiAlias);
    graphics.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
    graphics.SetCompositingQuality(CompositingQualityHighQuality);
    const float cardHeight = CardHeightDip();
    for (int i = 6; i >= 1; --i) {
        const BYTE alpha = static_cast<BYTE>(2 + (7 - i) * 2);
        FillRounded(graphics, Color(alpha, 30, 26, 22), kShadow - i * 0.5f, kShadow + i * 0.2f,
                    kCardWidth + i, cardHeight + i * 0.7f, 12.0f + i * 0.4f);
    }
    const BYTE backgroundAlpha = CardAlpha();
    FillRounded(graphics, Color(backgroundAlpha, 244, 240, 236), kShadow, kShadow, kCardWidth, cardHeight, 10.0f);
    graphics.TranslateTransform(kShadow, kShadow);

    const Color primary(255, 45, 43, 40);
    const Color muted(255, 112, 108, 104);
    const Color divider(178, 190, 185, 181);
    const Color accent(255, 94, 169, 183);
    const Color warning(255, 184, 83, 45);
    const std::int64_t now = UnixNow();
    const bool stale = IsStale();

    DrawText(graphics, g_app.usage.title, 27, 18, 220, 30, 20.0f, true, primary);
    const std::wstring compactStatus = g_app.refreshInProgress ? L"正在更新…" :
        (!g_app.dataErrorText.empty() && g_app.usage.quotaPeriods.empty() ? L"等待 Codex 数据" : card::FormatUpdatedText(g_app.usage.fetchedAt, now));
    DrawText(graphics, compactStatus, 27, 47, 270, 23, 12.5f, false, stale ? warning : muted);
    DrawText(graphics, g_app.usage.plan, 280, 47, 113, 23, 13.0f, false, muted, StringAlignmentFar);
    Pen dividerPen(divider, 1.0f);
    graphics.DrawLine(&dividerPen, 27, 73, 393, 73);

    card::QuotaPeriod weekly;
    card::QuotaPeriod spark;
    bool weeklyFound = false, sparkFound = false;
    for (const card::QuotaPeriod& period : g_app.usage.quotaPeriods) {
        std::wstring lowered = period.label;
        for (wchar_t& ch : lowered) ch = static_cast<wchar_t>(towlower(ch));
        if (lowered.find(L"spark") != std::wstring::npos) {
            if (!sparkFound) { spark = period; sparkFound = true; }
        } else if (!weeklyFound && period.windowDurationMins == 10080) {
            weekly = period; weeklyFound = true;
        }
    }
    if (!weeklyFound) {
        for (const card::QuotaPeriod& period : g_app.usage.quotaPeriods) {
            std::wstring lowered = period.label;
            for (wchar_t& ch : lowered) ch = static_cast<wchar_t>(towlower(ch));
            if (lowered.find(L"spark") == std::wstring::npos) { weekly = period; weeklyFound = true; break; }
        }
    }
    DrawQuota(graphics, weekly, L"每周", 96.0f, now, true);
    DrawQuota(graphics, spark, L"Codex Spark Weekly", 174.0f, now, false);

    graphics.DrawLine(&dividerPen, 27.0f, 259.0f, 393.0f, 259.0f);
    DrawText(graphics, L"限额重置额度", 27, 278, 200, 27, 18.0f, true, primary);
    const std::wstring resetCount = g_app.usage.resetCreditsAvailable >= 0
        ? std::to_wstring(std::max(0, g_app.usage.resetCreditsAvailable)) + L" 次可用" : L"— 次可用";
    DrawText(graphics, resetCount, 27, 307, 130, 25, 14.5f, true, primary);
    std::wstring resetTime = g_app.usage.resetCreditExpiresAt > now
        ? card::FormatDuration(g_app.usage.resetCreditExpiresAt - now) : L"等待 Codex 返回";
    DrawText(graphics, L"\xE121", 244, 306, 22, 24, 15.0f, false, muted, StringAlignmentNear, L"Segoe Fluent Icons");
    DrawText(graphics, resetTime, 264, 307, 129, 24, 12.5f, false, muted, StringAlignmentFar);
    const std::wstring credits = g_app.usage.credits.available
        ? L"Credits 余额  " + card::FormatCredits(g_app.usage.credits.balance, g_app.usage.credits.unlimited)
        : L"Credits 余额  —";
    DrawText(graphics, credits, 208, 331, 185, 22, 11.5f, false, muted, StringAlignmentFar);

    const bool haveCost = g_app.usage.tokens.estimatedCostAvailable;
    DrawText(graphics, L"今日估算", 27, 357, 170, 22, 13.0f, false, muted);
    DrawText(graphics, L"30d 估算", 215, 357, 178, 22, 13.0f, false, muted);
    DrawText(graphics, haveCost ? card::FormatMoney(g_app.usage.tokens.todayEstimatedCost) : L"—", 27, 379, 170, 27, 18.0f, true, primary);
    DrawText(graphics, haveCost ? card::FormatMoney(g_app.usage.tokens.cost30d) : L"—", 215, 379, 178, 27, 18.0f, true, primary);
    DrawText(graphics, L"最近 token 用量", 27, 410, 170, 22, 13.0f, false, muted);
    DrawText(graphics, L"近 30 天 token 用量", 215, 410, 178, 22, 13.0f, false, muted);
    DrawText(graphics, g_app.usage.tokens.available ? card::FormatTokenAmount(g_app.usage.tokens.recentTokens) : L"—", 27, 432, 170, 27, 18.0f, true, primary);
    DrawText(graphics, g_app.usage.tokens.available ? card::FormatTokenAmount(g_app.usage.tokens.tokens30d) : L"—", 215, 432, 178, 27, 18.0f, true, primary);

    const std::vector<double> values = haveCost ? card::NormalizeDailyTokens(g_app.usage.tokens.dailyCosts)
                                                 : card::NormalizeDailyTokens(g_app.usage.tokens.dailyTokens);
    double maximum = 1.0;
    for (double value : values) maximum = std::max(maximum, value);
    constexpr float chartWidth = 366.0f, chartHeight = 55.0f, gap = 3.0f, chartTop = 470.0f;
    const float barWidth = (chartWidth - gap * 29.0f) / 30.0f;
    for (std::size_t i = 0; i < values.size(); ++i) {
        const float height = values[i] <= 0.0 ? 1.5f : std::max(3.0f, chartHeight * static_cast<float>(values[i] / maximum));
        FillRounded(graphics, Color(205, accent.GetR(), accent.GetG(), accent.GetB()),
                    27.0f + static_cast<float>(i) * (barWidth + gap), chartTop + chartHeight - height,
                    barWidth, height, std::min(2.0f, barWidth / 2.0f));
    }
    const std::wstring maxLabel = haveCost ? card::FormatMoney(g_app.usage.tokens.peakDailyCost) :
        (g_app.usage.tokens.available ? card::FormatTokenAmount(g_app.usage.tokens.peakDailyTokens) : L"—");
    DrawText(graphics, maxLabel, 280, 451, 113, 20, 11.5f, false, muted, StringAlignmentFar);

    const std::wstring model = g_app.usage.tokens.model.empty() ? L"—" : g_app.usage.tokens.model;
    DrawText(graphics, L"最常用模型：" + model, 27, 532, 366, 21, 12.0f, false, muted);
    const std::wstring footer = !g_app.dataErrorText.empty() && g_app.usage.quotaPeriods.empty()
        ? g_app.dataErrorText : L"根据 Token 用量估算 · 不是订阅账单";
    DrawText(graphics, footer, 27, 553, 366, 20, 11.5f, false,
             !g_app.dataErrorText.empty() && g_app.usage.quotaPeriods.empty() ? warning : muted);
    graphics.ResetTransform();
}

void DrawDockHandle(Graphics& graphics) {
    if (!g_app.collapsed || g_app.dockEdge == DockEdge::None) return;
    const Color handle(255, 94, 169, 183);
    if (g_app.dockEdge == DockEdge::Left) {
        FillRounded(graphics, handle, kShadow + kCardWidth - 8.0f, kShadow, 8.0f, CardHeightDip(), 4.0f);
    } else if (g_app.dockEdge == DockEdge::Right) {
        FillRounded(graphics, handle, kShadow, kShadow, 8.0f, CardHeightDip(), 4.0f);
    } else {
        FillRounded(graphics, handle, kShadow, kShadow + CardHeightDip() - 8.0f, kCardWidth, 8.0f, 4.0f);
    }
}

void RenderWindow() {
    if (!g_app.window) return;
    const int width = WindowWidth(), height = WindowHeight();
    HDC screen = GetDC(nullptr);
    HDC memory = CreateCompatibleDC(screen);
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width; info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1; info.bmiHeader.biBitCount = 32; info.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ previous = SelectObject(memory, dib);
    std::memset(bits, 0, static_cast<std::size_t>(width) * height * 4);
    Bitmap bitmap(width, height, width * 4, PixelFormat32bppPARGB, static_cast<BYTE*>(bits));
    Graphics graphics(&bitmap);
    graphics.Clear(Color(0, 0, 0, 0));
    graphics.ScaleTransform(static_cast<REAL>(DeviceScale()), static_cast<REAL>(DeviceScale()));
    DrawCard(graphics);
    graphics.Flush(FlushIntentionSync);
    g_cachedPixels.assign(static_cast<BYTE*>(bits), static_cast<BYTE*>(bits) + static_cast<std::size_t>(width) * height * 4);
    g_cachedPixelWidth = width;
    g_cachedPixelHeight = height;
    if (g_app.collapsed && g_app.dockEdge != DockEdge::None) {
        graphics.ScaleTransform(static_cast<REAL>(DeviceScale()), static_cast<REAL>(DeviceScale()));
        DrawDockHandle(graphics);
        graphics.Flush(FlushIntentionSync);
        graphics.ResetTransform();
    }
    if (!g_app.capturePath.empty() && (!g_app.captureAfterData || g_app.dataLoaded)) {
        const CLSID pngEncoder = {0x557cf406, 0x1a04, 0x11d3, {0x9a, 0x73, 0x00, 0x00, 0xf8, 0x1e, 0xf3, 0x2e}};
        bitmap.Save(g_app.capturePath.c_str(), &pngEncoder, nullptr);
        g_app.capturePath.clear();
        if (g_app.exitAfterCapture) PostMessageW(g_app.window, WM_CLOSE, 0, 0);
    }
    RECT rect{}; GetWindowRect(g_app.window, &rect);
    POINT destination{rect.left, rect.top}, source{0, 0};
    SIZE size{width, height};
    BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    UpdateLayeredWindow(g_app.window, screen, &destination, &size, memory, &source, 0, &blend, ULW_ALPHA);
    SelectObject(memory, previous);
    DeleteObject(dib); DeleteDC(memory); ReleaseDC(nullptr, screen);
}

void RequestRender() {
    if (g_app.moveAnimating) {
        g_app.renderPending = true;
        return;
    }
    RenderWindow();
}

void PresentCachedStateFrame() {
    if (g_cachedPixels.empty() || g_cachedPixelWidth != WindowWidth() || g_cachedPixelHeight != WindowHeight()) {
        RequestRender();
        return;
    }
    HDC screen = GetDC(nullptr);
    HDC memory = CreateCompatibleDC(screen);
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = g_cachedPixelWidth;
    info.bmiHeader.biHeight = -g_cachedPixelHeight;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ previous = SelectObject(memory, dib);
    std::memcpy(bits, g_cachedPixels.data(), g_cachedPixels.size());
    Bitmap bitmap(g_cachedPixelWidth, g_cachedPixelHeight, g_cachedPixelWidth * 4,
                  PixelFormat32bppPARGB, static_cast<BYTE*>(bits));
    if (g_app.collapsed && g_app.dockEdge != DockEdge::None) {
        Graphics graphics(&bitmap);
        graphics.SetSmoothingMode(SmoothingModeAntiAlias);
        graphics.ScaleTransform(static_cast<REAL>(DeviceScale()), static_cast<REAL>(DeviceScale()));
        DrawDockHandle(graphics);
        graphics.Flush(FlushIntentionSync);
    }
    RECT rect{};
    GetWindowRect(g_app.window, &rect);
    POINT destination{rect.left, rect.top}, source{0, 0};
    SIZE size{g_cachedPixelWidth, g_cachedPixelHeight};
    BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    UpdateLayeredWindow(g_app.window, screen, &destination, &size, memory, &source, 0, &blend, ULW_ALPHA);
    SelectObject(memory, previous);
    DeleteObject(dib);
    DeleteDC(memory);
    ReleaseDC(nullptr, screen);
}

void PresentCachedScaledFrame(int x, int y, int width, int height) {
    if (g_cachedPixels.empty() || g_cachedPixelWidth <= 0 || g_cachedPixelHeight <= 0) return;
    HDC screen = GetDC(nullptr);
    HDC memory = CreateCompatibleDC(screen);
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width; info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1; info.bmiHeader.biBitCount = 32; info.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ previous = SelectObject(memory, dib);
    BITMAPINFO sourceInfo{};
    sourceInfo.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    sourceInfo.bmiHeader.biWidth = g_cachedPixelWidth;
    sourceInfo.bmiHeader.biHeight = -g_cachedPixelHeight;
    sourceInfo.bmiHeader.biPlanes = 1;
    sourceInfo.bmiHeader.biBitCount = 32;
    sourceInfo.bmiHeader.biCompression = BI_RGB;
    SetStretchBltMode(memory, HALFTONE);
    SetBrushOrgEx(memory, 0, 0, nullptr);
    StretchDIBits(memory, 0, 0, width, height, 0, 0, g_cachedPixelWidth, g_cachedPixelHeight,
                  g_cachedPixels.data(), &sourceInfo, DIB_RGB_COLORS, SRCCOPY);
    POINT destination{x, y}, sourcePoint{0, 0};
    SIZE size{width, height};
    BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    UpdateLayeredWindow(g_app.window, screen, &destination, &size, memory, &sourcePoint, 0, &blend, ULW_ALPHA);
    SelectObject(memory, previous);
    DeleteObject(dib); DeleteDC(memory); ReleaseDC(nullptr, screen);
}

MONITORINFO MonitorInfoForWindow() {
    RECT rect{}; GetWindowRect(g_app.window, &rect);
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    GetMonitorInfoW(MonitorFromRect(&rect, MONITOR_DEFAULTTONEAREST), &info);
    return info;
}

void UpdateDockWorkArea() {
    POINT anchor{g_app.expandedX == INT_MIN ? 0 : g_app.expandedX + WindowWidth() / 2,
                 g_app.expandedY == INT_MIN ? 0 : g_app.expandedY + WindowHeight() / 2};
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (GetMonitorInfoW(MonitorFromPoint(anchor, MONITOR_DEFAULTTONEAREST), &info)) {
        g_app.dockWork = info.rcWork;
        g_app.hasDockWork = true;
    }
}

void ApplyInteractionStyles() {
    LONG_PTR style = GetWindowLongPtrW(g_app.window, GWL_EXSTYLE);
    style |= WS_EX_NOACTIVATE;
    if (g_app.clickThrough && !g_app.collapsed) style |= WS_EX_TRANSPARENT;
    else style &= ~WS_EX_TRANSPARENT;
    SetWindowLongPtrW(g_app.window, GWL_EXSTYLE, style);
    SetWindowPos(g_app.window, g_app.topmost ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

void EnsureExpandedVisible() {
    if (!g_app.hasDockWork) UpdateDockWorkArea();
    const RECT work = g_app.hasDockWork ? g_app.dockWork : MonitorInfoForWindow().rcWork;
    const int width = WindowWidth(), height = WindowHeight();
    const int margin = static_cast<int>(24 * DeviceScale());
    g_app.expandedX = std::clamp(g_app.expandedX, static_cast<int>(work.left) - width + margin,
                                 static_cast<int>(work.right) - margin);
    g_app.expandedY = std::clamp(g_app.expandedY, static_cast<int>(work.top) - height + margin,
                                 static_cast<int>(work.bottom) - margin);
}

double EaseOutCubic(double value) {
    const double inverse = 1.0 - std::clamp(value, 0.0, 1.0);
    return 1.0 - inverse * inverse * inverse;
}

double EaseInOutSmooth(double value) {
    const double clamped = std::clamp(value, 0.0, 1.0);
    return clamped * clamped * (3.0 - 2.0 * clamped);
}

VOID CALLBACK AnimationTimerProc(PVOID, BOOLEAN) {
    const HWND window = g_app.window;
    if (!window) return;
    if (InterlockedCompareExchange(&g_app.animationTickPending, 1, 0) == 0 &&
        !PostMessageW(window, kAnimationTickMessage, 0, 0)) {
        InterlockedExchange(&g_app.animationTickPending, 0);
    }
}

void StartAnimationDriver() {
    if (g_app.animationTimer) return;
    HANDLE timer = nullptr;
    if (CreateTimerQueueTimer(&timer, nullptr, AnimationTimerProc, nullptr, 0, kAnimationTickMs,
                              WT_EXECUTEDEFAULT)) {
        g_app.animationTimer = timer;
    } else {
        SetTimer(g_app.window, kInteractionTimer, 8, nullptr);
    }
}

void StopAnimationDriver() {
    HANDLE timer = g_app.animationTimer;
    g_app.animationTimer = nullptr;
    if (timer) DeleteTimerQueueTimer(nullptr, timer, INVALID_HANDLE_VALUE);
    InterlockedExchange(&g_app.animationTickPending, 0);
    if (g_app.window && IsWindow(g_app.window)) SetTimer(g_app.window, kInteractionTimer, 16, nullptr);
}

void BeginMoveAnimation(int targetX, int targetY) {
    RECT rect{};
    GetWindowRect(g_app.window, &rect);
    g_app.moveStartX = rect.left;
    g_app.moveStartY = rect.top;
    g_app.moveTargetX = targetX;
    g_app.moveTargetY = targetY;
    g_app.moveAnimating = g_app.moveStartX != targetX || g_app.moveStartY != targetY;
    if (g_app.moveAnimating) {
        g_app.moveAnimationStarted = GetTickCount64();
        StartAnimationDriver();
    } else {
        SetWindowPos(g_app.window, nullptr, targetX, targetY, WindowWidth(), WindowHeight(), SWP_NOACTIVATE | SWP_NOZORDER);
        if (g_app.renderPending) {
            g_app.renderPending = false;
            RenderWindow();
        }
    }
}

void PositionForDock(bool collapsed, bool animate = false) {
    if (g_app.dockEdge == DockEdge::None) return;
    if (!g_app.hasDockWork) UpdateDockWorkArea();
    const RECT work = g_app.hasDockWork ? g_app.dockWork : MonitorInfoForWindow().rcWork;
    const int width = WindowWidth(), height = WindowHeight();
    const int handle = std::max(4, static_cast<int>((kShadow + 8.0f) * DeviceScale()));
    EnsureExpandedVisible();
    int x = g_app.expandedX, y = g_app.expandedY;
    if (g_app.dockEdge == DockEdge::Left) x = collapsed ? work.left - width + handle : work.left;
    else if (g_app.dockEdge == DockEdge::Right) x = collapsed ? work.right - handle : work.right - width;
    else if (g_app.dockEdge == DockEdge::Top) y = collapsed ? work.top - height + handle : work.top;
    if (g_app.dockEdge != DockEdge::Top) y = std::clamp(y, static_cast<int>(work.top), static_cast<int>(work.bottom) - height);
    else x = std::clamp(x, static_cast<int>(work.left), static_cast<int>(work.right) - width);
    if (animate) BeginMoveAnimation(x, y);
    else SetWindowPos(g_app.window, nullptr, x, y, width, height, SWP_NOACTIVATE | SWP_NOZORDER);
}

void StepAnimations() {
    const ULONGLONG now = GetTickCount64();
    if (g_app.scaleAnimationStarted != 0) {
        const double progress = std::min(1.0, static_cast<double>(now - g_app.scaleAnimationStarted) / 220.0);
        const double eased = EaseOutCubic(progress);
        g_app.visualScale = g_app.scaleAnimationFrom + (g_app.userScale - g_app.scaleAnimationFrom) * eased;
        if (progress >= 1.0) { g_app.visualScale = g_app.userScale; g_app.scaleAnimationStarted = 0; }
        const int width = WindowWidth(), height = WindowHeight();
        if (g_app.dockEdge != DockEdge::None) {
            PositionForDock(g_app.collapsed, false);
        } else {
            const int x = g_app.scaleAnchorX - width / 2;
            const int y = g_app.scaleAnchorY - height / 2;
            g_app.expandedX = x; g_app.expandedY = y;
            SetWindowPos(g_app.window, nullptr, x, y, width, height, SWP_NOACTIVATE | SWP_NOZORDER);
        }
        RenderWindow();
    }
    if (g_app.moveAnimating && g_app.scaleAnimationStarted == 0) {
        const double progress = std::min(1.0, static_cast<double>(now - g_app.moveAnimationStarted) / kMoveAnimationMs);
        const double eased = EaseInOutSmooth(progress);
        const int x = static_cast<int>(std::lround(g_app.moveStartX + (g_app.moveTargetX - g_app.moveStartX) * eased));
        const int y = static_cast<int>(std::lround(g_app.moveStartY + (g_app.moveTargetY - g_app.moveStartY) * eased));
        SetWindowPos(g_app.window, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOZORDER);
        if (progress >= 1.0) {
            g_app.moveAnimating = false;
            if (g_app.renderPending) {
                g_app.renderPending = false;
                RenderWindow();
            }
        }
    }
}

void FinishMoveAnimation() {
    if (!g_app.moveAnimating) return;
    SetWindowPos(g_app.window, nullptr, g_app.moveTargetX, g_app.moveTargetY, 0, 0,
                 SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOZORDER);
    g_app.moveAnimating = false;
    StopAnimationDriver();
    if (g_app.renderPending) {
        g_app.renderPending = false;
        RenderWindow();
    }
}

void CollapseDocked() {
    if (!g_app.autoHideEnabled || g_app.dockEdge == DockEdge::None || g_app.collapsed || g_app.menuOpen || g_app.dragging || g_app.pinnedExpanded) return;
    g_app.collapsed = true;
    g_app.temporaryExpanded = false;
    g_app.hideDueTick = 0;
    PresentCachedStateFrame();
    PositionForDock(true, true);
    ApplyInteractionStyles();
}

void ExpandDocked(bool pin) {
    if (g_app.dockEdge == DockEdge::None) return;
    if (g_app.collapsed) {
        g_app.collapsed = false;
        PresentCachedStateFrame();
        PositionForDock(false, true);
    }
    g_app.temporaryExpanded = !pin;
    g_app.pinnedExpanded = pin;
    g_app.hideDueTick = 0;
    ApplyInteractionStyles();
}

void ScheduleHide(ULONGLONG delay = 900) {
    if (g_app.autoHideEnabled && g_app.dockEdge != DockEdge::None && !g_app.pinnedExpanded) g_app.hideDueTick = GetTickCount64() + delay;
}

void DetectDock() {
    RECT rect{}; GetWindowRect(g_app.window, &rect);
    MONITORINFO info = MonitorInfoForWindow();
    const int threshold = std::max(8, static_cast<int>(12 * DeviceScale()));
    const int width = rect.right - rect.left, height = rect.bottom - rect.top;
    g_app.dockEdge = DockEdge::None;
    if (std::abs(rect.left - info.rcWork.left) <= threshold) g_app.dockEdge = DockEdge::Left;
    else if (std::abs(rect.right - info.rcWork.right) <= threshold) g_app.dockEdge = DockEdge::Right;
    else if (std::abs(rect.top - info.rcWork.top) <= threshold) g_app.dockEdge = DockEdge::Top;
    g_app.expandedX = rect.left; g_app.expandedY = rect.top;
    g_app.dockWork = info.rcWork; g_app.hasDockWork = true;
    if (g_app.dockEdge == DockEdge::Left) g_app.expandedX = info.rcWork.left;
    else if (g_app.dockEdge == DockEdge::Right) g_app.expandedX = info.rcWork.right - width;
    else if (g_app.dockEdge == DockEdge::Top) g_app.expandedY = info.rcWork.top;
    g_app.collapsed = false; g_app.temporaryExpanded = false; g_app.pinnedExpanded = false;
    EnsureExpandedVisible();
    if (g_app.dockEdge != DockEdge::None) BeginMoveAnimation(g_app.expandedX, g_app.expandedY);
    else SetWindowPos(g_app.window, nullptr, g_app.expandedX, g_app.expandedY, width, height, SWP_NOACTIVATE | SWP_NOZORDER);
    if (g_app.dockEdge != DockEdge::None) ScheduleHide(1200);
    SaveSettings();
}

void ResizeAndRender() {
    if (!g_app.window) return;
    if (g_app.moveAnimating) {
        g_app.renderPending = true;
        return;
    }
    if (g_app.dockEdge != DockEdge::None) PositionForDock(g_app.collapsed);
    else {
        RECT rect{}; GetWindowRect(g_app.window, &rect);
        SetWindowPos(g_app.window, nullptr, rect.left, rect.top, WindowWidth(), WindowHeight(), SWP_NOACTIVATE | SWP_NOZORDER);
    }
    RequestRender();
}

void ResetPosition() {
    RECT work{}; SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    g_app.dockEdge = DockEdge::None; g_app.collapsed = false; g_app.pinnedExpanded = false;
    g_app.hasDockWork = false;
    g_app.expandedX = work.right - WindowWidth() - static_cast<int>(32 * DeviceScale());
    g_app.expandedY = work.top + static_cast<int>(64 * DeviceScale());
    SetWindowPos(g_app.window, nullptr, g_app.expandedX, g_app.expandedY, WindowWidth(), WindowHeight(), SWP_NOACTIVATE | SWP_NOZORDER);
    ApplyInteractionStyles(); SaveSettings();
}

bool IsStartupEnabled() {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) return false;
    const LONG found = RegQueryValueExW(key, L"CodexUsageCard", nullptr, nullptr, nullptr, nullptr);
    RegCloseKey(key); return found == ERROR_SUCCESS;
}

void SetStartupEnabled(bool enabled) {
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, nullptr, 0,
                        KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS) return;
    if (enabled) {
        wchar_t path[32768] = {}; GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
        const std::wstring command = L"\"" + std::wstring(path) + L"\"";
        RegSetValueExW(key, L"CodexUsageCard", 0, REG_SZ, reinterpret_cast<const BYTE*>(command.c_str()),
                       static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)));
    } else RegDeleteValueW(key, L"CodexUsageCard");
    RegCloseKey(key);
}

void SetVisible(bool visible) {
    g_app.visible = visible;
    if (visible) {
        ShowWindow(g_app.window, SW_SHOWNOACTIVATE);
        SetWindowPos(g_app.window, g_app.topmost ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        RenderWindow();
    } else ShowWindow(g_app.window, SW_HIDE);
    SaveSettings();
}

HICON CreateTrayIcon() {
    Bitmap bitmap(32, 32, PixelFormat32bppARGB);
    Graphics graphics(&bitmap);
    graphics.SetSmoothingMode(SmoothingModeAntiAlias);
    graphics.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
    graphics.Clear(Color(0, 0, 0, 0));
    FillRounded(graphics, Color(255, 66, 151, 169), 2.0f, 2.0f, 28.0f, 28.0f, 8.0f);
    FontFamily fluent(L"Segoe Fluent Icons");
    const wchar_t* family = fluent.IsAvailable() ? L"Segoe Fluent Icons" : L"Segoe MDL2 Assets";
    Font font(family, 17.0f, FontStyleRegular, UnitPixel);
    SolidBrush brush(Color(255, 255, 255, 255));
    StringFormat format(StringFormat::GenericTypographic());
    format.SetAlignment(StringAlignmentCenter);
    format.SetLineAlignment(StringAlignmentCenter);
    RectF bounds(2.0f, 1.0f, 28.0f, 29.0f);
    graphics.DrawString(L"\xE943", 1, &font, bounds, &format, &brush);
    HICON icon = nullptr;
    bitmap.GetHICON(&icon);
    return icon;
}

void AddTrayIcon() {
    NOTIFYICONDATAW data{}; data.cbSize = sizeof(data); data.hWnd = g_app.window; data.uID = 1;
    data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP; data.uCallbackMessage = kTrayMessage; data.hIcon = g_app.trayIcon;
    wcscpy_s(data.szTip, L"Codex 用量卡片");
    if (Shell_NotifyIconW(NIM_ADD, &data)) { data.uVersion = NOTIFYICON_VERSION_4; Shell_NotifyIconW(NIM_SETVERSION, &data); }
}

void RemoveTrayIcon() {
    NOTIFYICONDATAW data{}; data.cbSize = sizeof(data); data.hWnd = g_app.window; data.uID = 1;
    Shell_NotifyIconW(NIM_DELETE, &data);
}

struct RefreshThreadInput { HWND window; std::wstring cliPath; bool allowCli; };

DWORD WINAPI RefreshThreadProc(void* raw) {
    RefreshThreadInput* input = static_cast<RefreshThreadInput*>(raw);
    card::RefreshResult* result = new card::RefreshResult(card::RefreshCurrentAccount(input->cliPath, input->allowCli));
    const HWND window = input->window;
    delete input;
    if (!PostMessageW(window, kDataReadyMessage, 0, reinterpret_cast<LPARAM>(result))) delete result;
    return 0;
}

void StartRefresh(bool allowCli) {
    if (InterlockedCompareExchange(&g_app.refreshInProgress, 1, 0) != 0) return;
    RefreshThreadInput* input = new RefreshThreadInput{g_app.window, g_app.configuredCliPath, allowCli};
    HANDLE thread = CreateThread(nullptr, 0, RefreshThreadProc, input, 0, nullptr);
    if (thread) CloseHandle(thread);
    else { delete input; InterlockedExchange(&g_app.refreshInProgress, 0); }
    RequestRender();
}

void ShowDiagnostics() {
    std::wstring text = L"数据来源：" + card::SourceLabel(g_app.usage.source) + L"\n";
    text += L"更新时间：" + card::FormatUpdatedText(g_app.usage.fetchedAt, UnixNow()) + L"\n";
    text += L"状态：" + (IsStale() ? std::wstring(L"旧数据") : std::wstring(L"新鲜")) + L"\n";
    if (!g_app.dataDiagnostic.empty()) text += L"通道：" + g_app.dataDiagnostic + L"\n";
    if (!g_app.dataErrorText.empty()) text += L"最近错误：" + g_app.dataErrorText + L"\n";
    text += L"\n程序不会读取 auth.json、账户邮箱或认证 token。";
    MessageBoxW(nullptr, text.c_str(), L"Codex 用量卡片 · 数据诊断", MB_OK | MB_ICONINFORMATION | MB_SETFOREGROUND);
}

void SetScale(double value) {
    value = std::clamp(value, 0.8, 1.2);
    if (std::abs(value - g_app.userScale) < .001) return;
    RECT rect{}; GetWindowRect(g_app.window, &rect);
    g_app.scaleAnchorX = (rect.left + rect.right) / 2;
    g_app.scaleAnchorY = (rect.top + rect.bottom) / 2;
    g_app.moveAnimating = false;
    const double from = g_app.visualScale;
    g_app.userScale = value;
    constexpr int frames = 6;
    for (int frame = 1; frame <= frames; ++frame) {
        g_app.visualScale = from + (value - from) * EaseOutCubic(static_cast<double>(frame) / frames);
        const int width = WindowWidth(), height = WindowHeight();
        int x = 0, y = 0;
        if (g_app.dockEdge != DockEdge::None) {
            PositionForDock(g_app.collapsed, false);
            RECT rect{}; GetWindowRect(g_app.window, &rect);
            x = rect.left; y = rect.top;
        } else {
            x = g_app.scaleAnchorX - width / 2;
            y = g_app.scaleAnchorY - height / 2;
            g_app.expandedX = x; g_app.expandedY = y;
            SetWindowPos(g_app.window, nullptr, x, y, width, height, SWP_NOACTIVATE | SWP_NOZORDER);
        }
        PresentCachedScaledFrame(x, y, width, height);
    }
    g_app.visualScale = value;
    g_app.scaleAnimationStarted = 0;
    RenderWindow();
    SaveSettings();
}
void SetOpacity(double value) { g_app.backgroundOpacity = std::clamp(value, 0.65, 0.95); RequestRender(); SaveSettings(); }

void ExecuteMenuCommand(UINT command) {
    switch (command) {
        case CmdToggleVisible: SetVisible(!g_app.visible); break;
        case CmdRefresh: StartRefresh(true); break;
        case CmdDiagnostics: ShowDiagnostics(); break;
        case CmdToggleTopmost:
            g_app.topmost = !g_app.topmost;
            SetWindowPos(g_app.window, g_app.topmost ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            SaveSettings(); break;
        case CmdToggleClickThrough: g_app.clickThrough = !g_app.clickThrough; ApplyInteractionStyles(); SaveSettings(); break;
        case CmdToggleAutoHide:
            g_app.autoHideEnabled = !g_app.autoHideEnabled;
            if (!g_app.autoHideEnabled && g_app.collapsed) ExpandDocked(true);
            SaveSettings(); break;
        case CmdToggleStartup: SetStartupEnabled(!IsStartupEnabled()); break;
        case CmdResetPosition: ResetPosition(); break;
        case CmdScale80: SetScale(0.8); break; case CmdScale100: SetScale(1.0); break; case CmdScale120: SetScale(1.2); break;
        case CmdOpacity65: SetOpacity(0.65); break; case CmdOpacity70: SetOpacity(0.70); break;
        case CmdOpacity80: SetOpacity(0.80); break; case CmdOpacity90: SetOpacity(0.90); break; case CmdOpacity95: SetOpacity(0.95); break;
        case CmdExit: DestroyWindow(g_app.window); break;
        default: break;
    }
}

void ShowContextMenu(POINT point) {
    FinishMoveAnimation();
    g_app.menuOpen = true;
    HMENU menu = CreatePopupMenu(), scaleMenu = CreatePopupMenu(), opacityMenu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, CmdToggleVisible, g_app.visible ? L"隐藏卡片" : L"显示卡片");
    AppendMenuW(menu, MF_STRING, CmdRefresh, g_app.refreshInProgress ? L"正在刷新…" : L"立即刷新当前账户");
    AppendMenuW(menu, MF_STRING, CmdDiagnostics, L"数据来源诊断");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (g_app.topmost ? MF_CHECKED : 0), CmdToggleTopmost, L"置顶");
    AppendMenuW(menu, MF_STRING | (g_app.autoHideEnabled ? MF_CHECKED : 0), CmdToggleAutoHide, L"贴边自动收起");
    AppendMenuW(menu, MF_STRING | (g_app.clickThrough ? MF_CHECKED : 0), CmdToggleClickThrough, L"鼠标穿透  (Ctrl+Alt+C)");
    AppendMenuW(menu, MF_STRING | (IsStartupEnabled() ? MF_CHECKED : 0), CmdToggleStartup, L"开机启动");
    AppendMenuW(scaleMenu, MF_STRING | (std::abs(g_app.userScale - 0.8) < 0.01 ? MF_CHECKED : 0), CmdScale80, L"80%");
    AppendMenuW(scaleMenu, MF_STRING | (std::abs(g_app.userScale - 1.0) < 0.01 ? MF_CHECKED : 0), CmdScale100, L"100%");
    AppendMenuW(scaleMenu, MF_STRING | (std::abs(g_app.userScale - 1.2) < 0.01 ? MF_CHECKED : 0), CmdScale120, L"120%");
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(scaleMenu), L"卡片缩放");
    const struct { UINT command; double value; const wchar_t* label; } opacityItems[] = {
        {CmdOpacity65, .65, L"65%"}, {CmdOpacity70, .70, L"70%"}, {CmdOpacity80, .80, L"80%（推荐）"},
        {CmdOpacity90, .90, L"90%"}, {CmdOpacity95, .95, L"95%"}};
    for (const auto& item : opacityItems) AppendMenuW(opacityMenu, MF_STRING | (std::abs(g_app.backgroundOpacity - item.value) < .01 ? MF_CHECKED : 0), item.command, item.label);
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(opacityMenu), L"卡片透明度");
    AppendMenuW(menu, MF_STRING, CmdResetPosition, L"重置位置");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, CmdExit, L"退出");
    SetForegroundWindow(g_app.window);
    const UINT command = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY,
                                          point.x, point.y, g_app.window, nullptr);
    PostMessageW(g_app.window, WM_NULL, 0, 0);
    DestroyMenu(menu);
    g_app.menuOpen = false;
    g_app.trackingMouse = false;
    POINT cursor{};
    RECT windowRect{};
    GetCursorPos(&cursor);
    GetWindowRect(g_app.window, &windowRect);
    g_app.pointerInside = PtInRect(&windowRect, cursor) != FALSE;
    if (command) ExecuteMenuCommand(command);
    if (IsWindow(g_app.window) && !g_app.pointerInside) ScheduleHide();
}

LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == g_app.taskbarCreated) { AddTrayIcon(); return 0; }
    switch (message) {
        case WM_CREATE: g_app.window = window; return 0;
        case kShowExistingMessage: SetVisible(true); if (g_app.collapsed) ExpandDocked(true); return 0;
        case kTestCollapseMessage:
            if (g_app.testMode) { g_app.pointerInside = false; CollapseDocked(); }
            return 0;
        case kTestExpandMessage:
            if (g_app.testMode) ExpandDocked(false);
            return 0;
        case kTestPinMessage:
            if (g_app.testMode) ExpandDocked(true);
            return 0;
        case kTestScaleMessage:
            if (g_app.testMode) SetScale(g_app.userScale < 1.1 ? 1.2 : 1.0);
            return 0;
        case kDataReadyMessage: {
            card::RefreshResult* result = reinterpret_cast<card::RefreshResult*>(lParam);
            InterlockedExchange(&g_app.refreshInProgress, 0);
            if (result) {
                if (result->success) {
                    g_app.usage = std::move(result->data);
                    g_app.dataErrorText.clear();
                    g_app.dataDiagnostic = result->diagnostic;
                    g_app.sessionPath = result->sessionPath;
                    if (!g_app.sessionPath.empty()) g_app.hasSessionWriteTime = GetWriteTime(g_app.sessionPath, g_app.sessionWriteTime);
                } else g_app.dataErrorText = result->error.empty() ? L"无法读取当前账户数据" : result->error;
                delete result;
            }
            g_app.dataLoaded = true;
            g_app.nextRefreshTick = GetTickCount64() + (g_app.usage.source == card::DataSource::Cli ? kCliRefreshMs : kSessionRefreshMs);
            if (g_app.usage.source == card::DataSource::Session) g_app.nextSessionDiscoveryTick = GetTickCount64() + 60000;
            g_app.lastClockSignature = ClockSignature(UnixNow());
            ResizeAndRender();
            return 0;
        }
        case kAnimationTickMessage: {
            StepAnimations();
            const bool active = g_app.moveAnimating || g_app.scaleAnimationStarted != 0;
            if (active) DwmFlush();
            else StopAnimationDriver();
            InterlockedExchange(&g_app.animationTickPending, 0);
            return 0;
        }
        case WM_TIMER:
            if (wParam == kRefreshTimer) {
                if (g_app.testSkipRefresh) return 0;
                if (GetTickCount64() >= g_app.nextRefreshTick) {
                    if (g_app.usage.source == card::DataSource::Session) {
                        FILETIME current{};
                        const bool changed = !g_app.hasSessionWriteTime || !GetWriteTime(g_app.sessionPath, current) || !SameFileTime(current, g_app.sessionWriteTime);
                        const bool discover = GetTickCount64() >= g_app.nextSessionDiscoveryTick;
                        if (changed || discover) StartRefresh(false);
                        else g_app.nextRefreshTick = GetTickCount64() + kSessionRefreshMs;
                    } else StartRefresh(true);
                }
            } else if (wParam == kClockTimer) {
                const std::wstring signature = ClockSignature(UnixNow());
                if (signature != g_app.lastClockSignature) { g_app.lastClockSignature = signature; RequestRender(); }
            } else if (wParam == kInteractionTimer) {
                if (g_app.moveAnimating && !g_app.animationTimer) {
                    StepAnimations();
                    if (g_app.moveAnimating) DwmFlush();
                    else StopAnimationDriver();
                }
                if (g_app.temporaryExpanded && g_app.clickThrough) {
                    POINT point{}; GetCursorPos(&point); RECT rect{}; GetWindowRect(window, &rect);
                    if (!PtInRect(&rect, point)) ScheduleHide();
                }
                if (g_app.hideDueTick && GetTickCount64() >= g_app.hideDueTick) CollapseDocked();
            }
            return 0;
        case WM_HOTKEY:
            if (wParam == kHotkeyId) {
                g_app.clickThrough = !g_app.clickThrough; ApplyInteractionStyles();
                if (!g_app.visible) SetVisible(true); if (g_app.collapsed) ExpandDocked(true); SaveSettings();
            }
            return 0;
        case WM_MOUSEMOVE: {
            if (!g_app.trackingMouse) {
                TRACKMOUSEEVENT tracking{sizeof(TRACKMOUSEEVENT), TME_LEAVE, window, 0};
                TrackMouseEvent(&tracking); g_app.trackingMouse = true;
            }
            if (g_app.collapsed) ExpandDocked(false);
            if (!g_app.pointerInside) g_app.pointerInside = true;
            g_app.hideDueTick = 0;
            return 0;
        }
        case WM_MOUSELEAVE:
            g_app.trackingMouse = false; g_app.pointerInside = false; ScheduleHide(); return 0;
        case WM_LBUTTONDOWN:
            if (g_app.temporaryExpanded) { g_app.temporaryExpanded = false; g_app.pinnedExpanded = true; g_app.hideDueTick = 0; return 0; }
            if (!g_app.clickThrough) {
                g_app.moveAnimating = false;
                g_app.dragging = true; ReleaseCapture(); SendMessageW(window, WM_NCLBUTTONDOWN, HTCAPTION, 0);
                g_app.dragging = false; DetectDock();
            }
            return 0;
        case WM_RBUTTONUP: { POINT point{}; GetCursorPos(&point); ShowContextMenu(point); return 0; }
        case WM_NCHITTEST: {
            if (g_app.clickThrough && !g_app.collapsed) return HTTRANSPARENT;
            const LRESULT hit = DefWindowProcW(window, message, wParam, lParam);
            if (hit == HTCLIENT) {
                POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)}; ScreenToClient(window, &point);
                const double scale = DeviceScale();
                RECT cardRect{static_cast<LONG>(kShadow * scale), static_cast<LONG>(kShadow * scale),
                              static_cast<LONG>((kShadow + kCardWidth) * scale),
                              static_cast<LONG>((kShadow + CardHeightDip()) * scale)};
                if (!PtInRect(&cardRect, point)) return HTTRANSPARENT;
            }
            return hit;
        }
        case WM_DISPLAYCHANGE:
            g_app.hasDockWork = false;
            if (g_app.dockEdge != DockEdge::None) { UpdateDockWorkArea(); PositionForDock(g_app.collapsed); }
            else ResetPosition();
            return 0;
        case WM_DPICHANGED: {
            g_app.dpi = HIWORD(wParam);
            const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
            SetWindowPos(window, nullptr, suggested->left, suggested->top,
                         WindowWidth(), WindowHeight(), SWP_NOACTIVATE | SWP_NOZORDER);
            if (g_app.dockEdge != DockEdge::None) PositionForDock(g_app.collapsed);
            RenderWindow(); return 0;
        }
        case kTrayMessage:
            if (LOWORD(lParam) == WM_CONTEXTMENU || LOWORD(lParam) == WM_RBUTTONUP) {
                POINT point{}; GetCursorPos(&point); ShowContextMenu(point);
            } else if (LOWORD(lParam) == WM_LBUTTONUP || LOWORD(lParam) == NIN_SELECT || LOWORD(lParam) == NIN_KEYSELECT) {
                if (!g_app.visible) SetVisible(true); else if (g_app.collapsed) ExpandDocked(true); else SetVisible(false);
            }
            return 0;
        case WM_QUERYENDSESSION: SaveSettings(); return TRUE;
        case WM_DESTROY:
            StopAnimationDriver();
            SaveSettings(); KillTimer(window, kRefreshTimer); KillTimer(window, kClockTimer); KillTimer(window, kInteractionTimer);
            UnregisterHotKey(window, kHotkeyId); RemoveTrayIcon();
            if (g_app.trayIcon) { DestroyIcon(g_app.trayIcon); g_app.trayIcon = nullptr; }
            PostQuitMessage(0); return 0;
        default: return DefWindowProcW(window, message, wParam, lParam);
    }
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    g_app.instance = instance;
    g_app.mutex = CreateMutexW(nullptr, TRUE, kMutexName);
    if (!g_app.mutex) return 1;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        if (HWND existing = FindWindowW(kWindowClass, nullptr)) PostMessageW(existing, kShowExistingMessage, 0, 0);
        CloseHandle(g_app.mutex); return 0;
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    GdiplusStartupInput gdiplusInput;
    if (GdiplusStartup(&g_app.gdiplusToken, &gdiplusInput, nullptr) != Ok) return 2;
    InitializeDataPaths(); LoadSettings();
    wchar_t testDock[16] = {};
    const DWORD testDockLength = GetEnvironmentVariableW(L"CODEX_CARD_TEST_DOCK", testDock, static_cast<DWORD>(std::size(testDock)));
    if (testDockLength > 0 && testDockLength < std::size(testDock)) {
        g_app.testMode = true;
        g_app.dockEdge = ParseDockEdge(testDock);
        g_app.visible = true;
        g_app.autoHideEnabled = true;
        g_app.clickThrough = false;
    }
    const std::wstring commandLine = GetCommandLineW();
    const std::wstring testPrefix = L"--test-dock=";
    const std::size_t testPosition = commandLine.find(testPrefix);
    if (testPosition != std::wstring::npos) {
        const std::size_t valueStart = testPosition + testPrefix.size();
        const std::size_t valueEnd = commandLine.find_first_of(L" \t\"", valueStart);
        g_app.testMode = true;
        g_app.dockEdge = ParseDockEdge(commandLine.substr(valueStart, valueEnd - valueStart));
        g_app.visible = true;
        g_app.autoHideEnabled = true;
        g_app.clickThrough = false;
    }
    wchar_t capturePath[32768] = {};
    const DWORD captureLength = GetEnvironmentVariableW(L"CODEX_CARD_CAPTURE", capturePath, static_cast<DWORD>(std::size(capturePath)));
    if (captureLength > 0 && captureLength < std::size(capturePath)) {
        g_app.capturePath.assign(capturePath, captureLength);
        g_app.testMode = true;
        g_app.dockEdge = DockEdge::None;
        g_app.autoHideEnabled = false;
        g_app.collapsed = false;
        g_app.visible = true;
    }
    wchar_t captureFlag[8] = {};
    g_app.captureAfterData = GetEnvironmentVariableW(L"CODEX_CARD_CAPTURE_AFTER_DATA", captureFlag, static_cast<DWORD>(std::size(captureFlag))) > 0;
    g_app.exitAfterCapture = GetEnvironmentVariableW(L"CODEX_CARD_EXIT_AFTER_CAPTURE", captureFlag, static_cast<DWORD>(std::size(captureFlag))) > 0;
    g_app.testSkipRefresh = GetEnvironmentVariableW(L"CODEX_CARD_TEST_NO_REFRESH", captureFlag, static_cast<DWORD>(std::size(captureFlag))) > 0;

    g_app.trayIcon = CreateTrayIcon();
    WNDCLASSEXW windowClass{}; windowClass.cbSize = sizeof(windowClass); windowClass.lpfnWndProc = WindowProc;
    windowClass.hInstance = instance; windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW); windowClass.lpszClassName = kWindowClass;
    windowClass.hIcon = g_app.trayIcon; windowClass.hIconSm = g_app.trayIcon;
    if (!RegisterClassExW(&windowClass)) return 3;
    const DWORD extendedStyle = WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
    HWND window = CreateWindowExW(extendedStyle, kWindowClass, kWindowTitle, WS_POPUP, CW_USEDEFAULT, CW_USEDEFAULT,
                                  WindowWidth(), WindowHeight(), nullptr, nullptr, instance, nullptr);
    if (!window) return 4;
    g_app.window = window; g_app.dpi = GetDpiForWindow(window);
    g_app.taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    AddTrayIcon();
    RegisterHotKey(window, kHotkeyId, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'C');
    g_app.lastClockSignature = ClockSignature(UnixNow());
    SetTimer(window, kRefreshTimer, 2000, nullptr); SetTimer(window, kClockTimer, 60000, nullptr); SetTimer(window, kInteractionTimer, 16, nullptr);

    if (g_app.savedX == INT_MIN || g_app.savedY == INT_MIN) ResetPosition();
    else {
        g_app.expandedX = g_app.savedX; g_app.expandedY = g_app.savedY;
        UpdateDockWorkArea();
        SetWindowPos(window, nullptr, g_app.expandedX, g_app.expandedY,
                     WindowWidth(), WindowHeight(), SWP_NOACTIVATE | SWP_NOZORDER);
        EnsureExpandedVisible();
        if (g_app.dockEdge != DockEdge::None) { PositionForDock(false); ScheduleHide(1200); }
    }
    ApplyInteractionStyles();
    if (g_app.visible) ShowWindow(window, SW_SHOWNOACTIVATE);
    RenderWindow();
    if (!g_app.testSkipRefresh) StartRefresh(true);

    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) { TranslateMessage(&message); DispatchMessageW(&message); }
    g_fonts.clear();
    GdiplusShutdown(g_app.gdiplusToken);
    if (g_app.mutex) { ReleaseMutex(g_app.mutex); CloseHandle(g_app.mutex); }
    return static_cast<int>(message.wParam);
}
