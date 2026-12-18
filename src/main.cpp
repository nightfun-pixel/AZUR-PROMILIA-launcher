// BLUEWARD entry point: DPI, COM, one instance, the launcher window and its message loop.

#include <windows.h>
#include <objbase.h>
#include <shellapi.h>

#include <string>

#include "app/app.h"
#include "app/headless.h"
#include "app/messages.h"
#include "app/single_instance.h"
#include "app/window.h"
#include "core/config.h"
#include "core/gamepath.h"
#include "core/launcher_pack.h"
#include "core/launcher_patch.h"
#include "core/log.h"
#include "core/text.h"
#include "ui/theme.h"

namespace {

std::wstring HitArgument(int argc, wchar_t** argv, const wchar_t* name) {
    for (int i = 1; i + 1 < argc; ++i)
        if (_wcsicmp(argv[i], name) == 0) return argv[i + 1];
    return {};
}

bool HasFlag(int argc, wchar_t** argv, const wchar_t* name) {
    for (int i = 1; i < argc; ++i)
        if (_wcsicmp(argv[i], name) == 0) return true;
    return false;
}

// Development checks: the same core calls the button makes, without the window. `--shoot` already
// exists for a headless render; these two exist so the launcher patch can be exercised and scripted
// on a real install.
int RunLauncherDevCheck(int code, const blueward::App& app) {
    blueward::OfficialLauncher launcher;
    if (!blueward::FindOfficialLauncher(app.Settings().gamePath, launcher)) {
        blueward::LogError(L"проверка лаунчера: официальный лаунчер не найден");
        return 2;
    }
    blueward::LogInfo(L"проверка лаунчера: " + launcher.dir);
    const auto running = [] { return blueward::IsProcessRunning(blueward::kGameLauncherExe); };
    std::wstring message;
    if (code == 0) {
        if (running()) {
            blueward::LogError(L"проверка лаунчера: лаунчер запущен");
            return 3;
        }
        blueward::LauncherPack pack;
        std::string error;
        if (!blueward::LoadLauncherPack(pack, error)) {
            blueward::LogError(L"проверка лаунчера: " + blueward::Widen(error));
            return 4;
        }
        blueward::LauncherPatchReport report;
        if (!blueward::ApplyOfficialLauncherPatch(launcher, app.StateDir(), pack, running, report, message)) {
            blueward::LogError(L"проверка лаунчера: [" + blueward::Widen(report.code) + L"] " + message);
            return 1;
        }
        blueward::LogInfo(L"проверка лаунчера: " + message);
        return 0;
    }
    if (!blueward::RestoreOfficialLauncher(launcher, app.StateDir(), running, message)) {
        blueward::LogError(L"проверка лаунчера: " + message);
        return 1;
    }
    blueward::LogInfo(L"проверка лаунчера: " + message);
    return 0;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    const wchar_t* kMutexName = L"Local\\BluewardLauncher";
    blueward::SingleInstance singleInstance;
    std::string mutexError;
    if (!singleInstance.Acquire(kMutexName, mutexError)) {
        if (mutexError == "ERROR_ALREADY_EXISTS")
            blueward::ActivateExistingWindow(blueward::LauncherWindow::kClassName, blueward::kMsgActivate);
        CoUninitialize();
        return 0;
    }

    blueward::App app;
    if (!app.Init(instance)) {
        MessageBoxW(nullptr,
                    L"Не удалось запустить BLUEWARD. Журнал: %LOCALAPPDATA%\\BLUEWARD\\logs\\launcher.log.",
                    L"BLUEWARD", MB_ICONERROR | MB_OK);
        CoUninitialize();
        return 1;
    }
    app.SetMutexHooks([&singleInstance, kMutexName] { singleInstance.Release(); },
                      [&singleInstance, kMutexName, &mutexError] { return singleInstance.Acquire(kMutexName, mutexError); });

    {
        int argc = 0;
        LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        int devCheck = -1;
        bool installQuiet = false;
        if (argv) {
            if (HasFlag(argc, argv, L"--launcher-patch")) devCheck = 0;
            else if (HasFlag(argc, argv, L"--launcher-restore")) devCheck = 1;
            installQuiet = HasFlag(argc, argv, L"--install-quiet");
            LocalFree(argv);
        }
        if (devCheck >= 0) {
            const int code = RunLauncherDevCheck(devCheck, app);
            app.Shutdown();
            CoUninitialize();
            return code;
        }
        if (installQuiet) {
            blueward::HeadlessOptions hopt;
            hopt.gameDir = app.Settings().gamePath;
            hopt.stateDir = app.StateDir();
            hopt.backupsDir = app.BackupsDir();
            hopt.stagingDir = app.StagingDir();
            hopt.downloadsDir = app.DownloadsDir();
            hopt.feedUrl = app.FeedUrl();
            hopt.gameRunning = [] { return blueward::IsProcessRunning(blueward::kGameExe); };
            hopt.launcherRunning = [] { return blueward::IsProcessRunning(blueward::kGameLauncherExe); };
            blueward::WinHttpClient http;
            const blueward::HeadlessResult res = blueward::RunInstallQuiet(hopt, http);
            if (res.exitCode == 0) blueward::LogInfo(L"install-quiet: " + res.message);
            else if (res.exitCode == 3) blueward::LogInfo(L"install-quiet [нет патча]: " + res.message);
            else blueward::LogError(L"install-quiet [" + blueward::Widen(res.errorCode) + L"]: " + res.message);
            app.Shutdown();
            CoUninitialize();
            return res.exitCode;
        }
    }

    std::wstring shoot;
    std::wstring shootPage;
    {
        int argc = 0;
        if (LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc)) {
            shoot = HitArgument(argc, argv, L"--shoot");
            shootPage = HitArgument(argc, argv, L"--shoot-page");
            LocalFree(argv);
        }
    }

    blueward::LauncherWindow window;
    if (!window.Create(instance, app, static_cast<int>(blueward::theme::kDefaultWidth),
                       static_cast<int>(blueward::theme::kDefaultHeight), !shoot.empty())) {
        MessageBoxW(nullptr, L"Не удалось создать окно BLUEWARD. Журнал: %LOCALAPPDATA%\\BLUEWARD\\logs\\launcher.log.",
                    L"BLUEWARD", MB_ICONERROR | MB_OK);
        app.Shutdown();
        CoUninitialize();
        return 1;
    }
    app.AttachWindow(&window);
    app.CheckFeed(false);

    if (!shoot.empty()) {
        if (_wcsicmp(shootPage.c_str(), L"files") == 0) app.SetPage(blueward::ui::Page::Files);
        else if (_wcsicmp(shootPage.c_str(), L"settings") == 0) app.SetPage(blueward::ui::Page::Settings);
        else if (_wcsicmp(shootPage.c_str(), L"operation") == 0) app.SetShootOperationDemo();
        else if (!shootPage.empty()) app.SetPage(blueward::ui::Page::Main);
        window.SetShoot(shoot, 2);
    }

    const int code = window.Run();
    app.Shutdown();
    CoUninitialize();
    return code;
}
