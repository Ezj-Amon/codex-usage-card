#pragma once

#include <string>

#include "core.hpp"

namespace card {

struct RefreshResult {
    UsageData data;
    bool success = false;
    bool cliFound = false;
    std::wstring error;
    std::wstring diagnostic;
    std::wstring sessionPath;
};

RefreshResult RefreshCurrentAccount(const std::wstring& configuredCliPath, bool allowCli);
RefreshResult ReadLatestSessionSnapshot();

}  // namespace card
