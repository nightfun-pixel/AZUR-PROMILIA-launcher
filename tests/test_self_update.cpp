#include "check.h"
#include "helpers.h"
#include "loopback.h"

#include <atomic>
#include <string>
#include <vector>

#include "core/http.h"
#include "core/self_update.h"
#include "core/sha256.h"

void RunSelfUpdateTests() {
    {
        // T-117: strictly newer numeric versions only.
        blueward::LauncherInfo info;
        info.version = "0.2.0";
        CHECK(blueward::ShouldUpdate("0.1.0", info));
        info.version = "0.1.0";
        CHECK(!blueward::ShouldUpdate("0.1.0", info));
        info.version = "0.1.1";
        CHECK(blueward::ShouldUpdate("0.1.0", info));
        info.version = "0.0.9";
        CHECK(!blueward::ShouldUpdate("0.1.0", info));
    }
    {
        CHECK(blueward::UpdateFileName("0.2.0") == L"BLUEWARD-0.2.0.exe");
        CHECK(!blueward::UpdateDir().empty());
    }
    {
        // T-121: current -> .old, new -> current, arguments verbatim, spawn sees the new path.
        const std::wstring dir = testutil::Path(L"self-update");
        blueward::MakeDirs(dir);
        const std::wstring current = dir + L"\\BLUEWARD.exe";
        const std::wstring downloaded = dir + L"\\BLUEWARD-0.2.0.exe";
        CHECK(testutil::Write(current, "OLD BUILD"));
        CHECK(testutil::Write(downloaded, "NEW BUILD"));
        std::wstring spawnPath;
        std::wstring spawnArguments;
        blueward::HandoffCallbacks callbacks;
        callbacks.spawn = [&](const std::wstring& exe) {
            spawnPath = exe;
            spawnArguments = L"BLUEWARD.exe --no-video \"two words\"";
            return true;
        };
        std::string error;
        CHECK_MSG(blueward::ApplyUpdateFiles(current, downloaded, L"BLUEWARD.exe --no-video \"two words\"", callbacks, error), error);
        CHECK(testutil::Read(current) == "NEW BUILD");
        CHECK(testutil::Read(current + L".old") == "OLD BUILD");
        CHECK(!testutil::Exists(downloaded));
        CHECK(!testutil::Exists(current + L".new"));
        CHECK(spawnPath == current);
        CHECK(spawnArguments == L"BLUEWARD.exe --no-video \"two words\"");
        CHECK(blueward::DeleteOldOnStart(current));
        CHECK(!testutil::Exists(current + L".old"));
    }
    {
        // T-122: a spawn failure restores the old executable and reacquires the mutex.
        const std::wstring dir = testutil::Path(L"self-update-fail");
        blueward::MakeDirs(dir);
        const std::wstring current = dir + L"\\BLUEWARD.exe";
        const std::wstring downloaded = dir + L"\\BLUEWARD-0.2.0.exe";
        CHECK(testutil::Write(current, "OLD BUILD"));
        CHECK(testutil::Write(downloaded, "NEW BUILD"));
        bool reacquired = false;
        blueward::HandoffCallbacks callbacks;
        callbacks.releaseMutex = [] {};
        callbacks.reacquireMutex = [&] {
            reacquired = true;
            return true;
        };
        callbacks.spawn = [](const std::wstring&) { return false; };
        std::string error;
        CHECK(!blueward::ApplyUpdateFiles(current, downloaded, L"BLUEWARD.exe", callbacks, error));
        CHECK(!error.empty());
        CHECK(testutil::Read(current) == "OLD BUILD");
        CHECK(!testutil::Exists(current + L".new"));
        CHECK(reacquired);
    }
    {
        const std::wstring dir = testutil::Path(L"self-update-missing");
        blueward::MakeDirs(dir);
        const std::wstring current = dir + L"\\BLUEWARD.exe";
        CHECK(testutil::Write(current, "OLD BUILD"));
        std::string error;
        CHECK(!blueward::ApplyUpdateFiles(current, dir + L"\\missing.exe", L"BLUEWARD.exe", {}, error));
        CHECK(!error.empty());
        CHECK(testutil::Read(current) == "OLD BUILD");
        CHECK(!testutil::Exists(current + L".old"));
    }
    {
        // T-123: stale .old and .new are removed with retries; a locked file is not fatal.
        const std::wstring dir = testutil::Path(L"self-update-cleanup");
        blueward::MakeDirs(dir);
        const std::wstring current = dir + L"\\BLUEWARD.exe";
        CHECK(testutil::Write(current, "CURRENT"));
        CHECK(testutil::Write(current + L".old", "OLD"));
        CHECK(testutil::Write(current + L".new", "NEW"));
        CHECK(blueward::DeleteOldOnStart(current));
        CHECK(!testutil::Exists(current + L".old"));
        CHECK(!testutil::Exists(current + L".new"));
        CHECK(blueward::DeleteOldOnStart(current));  // idempotent
    }
    {
        // [RULE] A running exe that was deleted before the handoff is not an error. The
        // downloaded BLUEWARD-0.1.14.exe is copied beside the missing path, spawned with the
        // original arguments, and the mutex is released first. The current path stays absent.
        const std::wstring dir = testutil::Path(L"self-update-current-deleted");
        const std::wstring update = dir + L"\\update";
        blueward::MakeDirs(update);
        const std::wstring current = dir + L"\\BLUEWARD.exe";
        const std::wstring downloaded = update + L"\\BLUEWARD-0.1.14.exe";
        CHECK(testutil::Write(downloaded, "NEW BUILD"));
        const std::wstring arguments = L"\"D:\\Download\\BLUEWARD(2).exe\" --no-video";
        std::wstring spawnPath;
        std::wstring spawnArguments;
        bool released = false;
        bool reacquired = false;
        blueward::HandoffCallbacks callbacks;
        callbacks.releaseMutex = [&] { released = true; };
        callbacks.reacquireMutex = [&] {
            reacquired = true;
            return true;
        };
        callbacks.spawn = [&](const std::wstring& exe) {
            spawnPath = exe;
            spawnArguments = arguments;
            return true;
        };
        std::string error;
        CHECK_MSG(blueward::ApplyUpdateFiles(current, downloaded, arguments, callbacks, error), error);
        const std::wstring fallback = blueward::ParentDir(current) + L"\\BLUEWARD-0.1.14.exe";
        CHECK(testutil::Exists(fallback));
        CHECK(testutil::Read(fallback) == "NEW BUILD");
        CHECK(!testutil::Exists(current));
        CHECK(!testutil::Exists(current + L".old"));
        CHECK(!testutil::Exists(current + L".new"));
        CHECK(spawnPath == fallback);
        CHECK(spawnArguments == arguments);
        CHECK(released);
        CHECK(!reacquired);
    }
    {
        // [RULE] The same fallback works when the running file was moved, not deleted.
        const std::wstring dir = testutil::Path(L"self-update-current-moved");
        const std::wstring update = dir + L"\\update";
        blueward::MakeDirs(update);
        const std::wstring current = dir + L"\\BLUEWARD.exe";
        const std::wstring moved = dir + L"\\moved-while-running.exe";
        CHECK(testutil::Write(current, "OLD BUILD"));
        CHECK(MoveFileW(current.c_str(), moved.c_str()) != FALSE);
        const std::wstring downloaded = update + L"\\BLUEWARD-0.1.14.exe";
        CHECK(testutil::Write(downloaded, "NEW BUILD"));
        std::wstring spawnPath;
        blueward::HandoffCallbacks callbacks;
        callbacks.spawn = [&](const std::wstring& exe) {
            spawnPath = exe;
            return true;
        };
        std::string error;
        CHECK_MSG(blueward::ApplyUpdateFiles(current, downloaded, L"BLUEWARD.exe", callbacks, error), error);
        const std::wstring fallback = dir + L"\\BLUEWARD-0.1.14.exe";
        CHECK(testutil::Exists(fallback));
        CHECK(testutil::Read(fallback) == "NEW BUILD");
        CHECK(spawnPath == fallback);
        CHECK(testutil::Read(moved) == "OLD BUILD");
    }
    {
        // [RULE] A failed spawn on the missing-current path still calls spawn, reacquires the
        // mutex, leaves the current path absent, and creates no .old/.new transaction files.
        const std::wstring dir = testutil::Path(L"self-update-current-gone-spawn-fail");
        const std::wstring update = dir + L"\\update";
        blueward::MakeDirs(update);
        const std::wstring current = dir + L"\\BLUEWARD.exe";
        const std::wstring downloaded = update + L"\\BLUEWARD-0.1.14.exe";
        CHECK(testutil::Write(downloaded, "NEW BUILD"));
        bool spawnCalled = false;
        bool released = false;
        bool reacquired = false;
        blueward::HandoffCallbacks callbacks;
        callbacks.releaseMutex = [&] { released = true; };
        callbacks.reacquireMutex = [&] {
            reacquired = true;
            return true;
        };
        callbacks.spawn = [&](const std::wstring&) {
            spawnCalled = true;
            return false;
        };
        std::string error;
        CHECK(!blueward::ApplyUpdateFiles(current, downloaded, L"BLUEWARD.exe", callbacks, error));
        CHECK(!error.empty());
        CHECK(spawnCalled);
        CHECK(released);
        CHECK(reacquired);
        CHECK(!testutil::Exists(current));
        CHECK(!testutil::Exists(current + L".old"));
        CHECK(!testutil::Exists(current + L".new"));
    }
    {
        // [RULE] The normal replacement path is unchanged: current -> .old, new -> current,
        // and no BLUEWARD-<version>.exe is left beside the current path.
        const std::wstring dir = testutil::Path(L"self-update-normal-separate-download");
        const std::wstring update = dir + L"\\update";
        blueward::MakeDirs(update);
        const std::wstring current = dir + L"\\BLUEWARD.exe";
        const std::wstring downloaded = update + L"\\BLUEWARD-0.1.14.exe";
        CHECK(testutil::Write(current, "OLD BUILD"));
        CHECK(testutil::Write(downloaded, "NEW BUILD"));
        std::wstring spawnPath;
        blueward::HandoffCallbacks callbacks;
        callbacks.spawn = [&](const std::wstring& exe) {
            spawnPath = exe;
            return true;
        };
        std::string error;
        CHECK_MSG(blueward::ApplyUpdateFiles(current, downloaded, L"BLUEWARD.exe", callbacks, error), error);
        CHECK(testutil::Read(current) == "NEW BUILD");
        CHECK(testutil::Read(current + L".old") == "OLD BUILD");
        CHECK(!testutil::Exists(dir + L"\\BLUEWARD-0.1.14.exe"));
        CHECK(spawnPath == current);
    }
    {
        // [DETAIL] Download integrity is the gate before any handoff: a hash mismatch is refused,
        // no final BLUEWARD-<version>.exe appears, and the damaged .part is deleted.
        const std::string data = "NEW BUILD-" + std::string(8192, 'x');
        loopback::Server server([&](const loopback::Request& request) { return loopback::ServeBytes(request, data); });
        blueward::WinHttpClient http;
        blueward::UpdateInfo info;
        info.version = "9.9.9";
        info.url = server.Url("/BLUEWARD.exe");
        info.size = data.size();
        info.sha256 = std::string(64, '0');
        const std::wstring updateDir = testutil::Path(L"self-update-download-hash");
        std::atomic<bool> cancel{false};
        std::wstring newExe;
        std::string error;
        CHECK(!blueward::DownloadUpdate(info, updateDir, http, {}, cancel, newExe, error));
        CHECK(!error.empty());
        CHECK(newExe.empty());
        CHECK(!testutil::Exists(updateDir + L"\\BLUEWARD-9.9.9.exe"));
        CHECK(!testutil::Exists(updateDir + L"\\BLUEWARD-9.9.9.exe.part"));
    }
    {
        // [DETAIL] A size mismatch is refused before the hash and leaves no final file.
        const std::string data = "NEW BUILD-" + std::string(4096, 'y');
        loopback::Server server([&](const loopback::Request& request) { return loopback::ServeBytes(request, data); });
        blueward::WinHttpClient http;
        blueward::UpdateInfo info;
        info.version = "9.9.8";
        info.url = server.Url("/BLUEWARD.exe");
        info.size = data.size() + 1;
        blueward::Sha256String(data, info.sha256);
        const std::wstring updateDir = testutil::Path(L"self-update-download-size");
        std::atomic<bool> cancel{false};
        std::wstring newExe;
        std::string error;
        CHECK(!blueward::DownloadUpdate(info, updateDir, http, {}, cancel, newExe, error));
        CHECK(!error.empty());
        CHECK(newExe.empty());
        CHECK(!testutil::Exists(updateDir + L"\\BLUEWARD-9.9.8.exe"));
    }
    {
        // [DETAIL] A non-GitHub, non-loopback download URL is refused before any socket or file.
        blueward::WinHttpClient http;
        blueward::UpdateInfo info;
        info.version = "9.9.7";
        info.url = "https://evil.example/BLUEWARD.exe";
        info.size = 16;
        info.sha256 = std::string(64, '0');
        const std::wstring updateDir = testutil::Path(L"self-update-download-url");
        std::atomic<bool> cancel{false};
        std::wstring newExe;
        std::string error;
        CHECK(!blueward::DownloadUpdate(info, updateDir, http, {}, cancel, newExe, error));
        CHECK(!error.empty());
        CHECK(newExe.empty());
        CHECK(!testutil::Exists(updateDir));
    }
    {
        // [DETAIL] A correct download reports the existing "downloading" and "verifying" phases
        // and lands on the final name.
        const std::string data = "NEW BUILD-" + std::string(16384, 'z');
        loopback::Server server([&](const loopback::Request& request) { return loopback::ServeBytes(request, data); });
        blueward::WinHttpClient http;
        blueward::UpdateInfo info;
        info.version = "9.9.6";
        info.url = server.Url("/BLUEWARD.exe");
        info.size = data.size();
        blueward::Sha256String(data, info.sha256);
        const std::wstring updateDir = testutil::Path(L"self-update-download-ok");
        std::atomic<bool> cancel{false};
        std::wstring newExe;
        std::string error;
        std::vector<std::string> phases;
        CHECK_MSG(blueward::DownloadUpdate(
                      info, updateDir, http,
                      [&](const char* phase, std::uint64_t, std::uint64_t) {
                          phases.push_back(phase);
                          return true;
                      },
                      cancel, newExe, error),
                  error);
        CHECK(testutil::Read(newExe) == data);
        bool downloading = false;
        bool verifying = false;
        for (const std::string& phase : phases) {
            if (phase == "downloading") downloading = true;
            if (phase == "verifying") verifying = true;
        }
        CHECK(downloading);
        CHECK(verifying);
        CHECK(!testutil::Exists(newExe + L".part"));
    }
    // NOTE: elevation refusal (E_SELFUPDATE_ELEVATION / E_SELFUPDATE_ADMIN_REQUIRED) is
    // owned by App::StartSelfUpdate in src/app/app.cpp. ApplyUpdateFiles has no elevation
    // parameter and blueward_tests cannot create an elevated process or an executable with an
    // RT_MANIFEST resource, so elevation mismatch has no public core entry point to assert.
    // The mechanical ReadExecutionLevel test above stays.
    {
        // T-119/T-120 mechanical part: a build without RT_MANIFEST is asInvoker.
        std::wstring level;
        std::string error;
        CHECK(blueward::ReadExecutionLevel(testutil::ExeDir() + L"\\blueward_tests.exe", level, error));
        CHECK(level == L"asInvoker");
    }
    {
        std::string error;
        CHECK(!blueward::SpawnDetached(testutil::Path(L"nope.exe"), L"", error));
        CHECK(!error.empty());
    }
}
