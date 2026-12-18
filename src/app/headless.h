#pragma once
// Headless installer runner for `--install-quiet` (no UI window, clean exit codes).

#include <string>

#include "core/http.h"
#include "core/installer.h"

namespace blueward {

struct HeadlessResult {
    int exitCode = 4;  // 0 = ok / already installed, 2 = running, 3 = no patch, 4 = error
    std::string errorCode;
    std::wstring message;
};

struct HeadlessOptions {
    std::wstring gameDir;
    std::wstring stateDir;
    std::wstring backupsDir;
    std::wstring stagingDir;
    std::wstring downloadsDir;
    std::string feedUrl;
    RunningProbe gameRunning;
    RunningProbe launcherRunning;
};

HeadlessResult RunInstallQuiet(const HeadlessOptions& options, HttpClient& http);

}  // namespace blueward
