#include "app/headless.h"

#include <atomic>

#include "core/download.h"
#include "core/feed.h"
#include "core/fileio.h"
#include "core/gamepath.h"
#include "core/log.h"
#include "core/messages.h"
#include "core/sha256.h"
#include "core/text.h"

namespace blueward {

HeadlessResult RunInstallQuiet(const HeadlessOptions& options, HttpClient& http) {
    HeadlessResult out;
    auto runningAny = [&] {
        return (options.gameRunning && options.gameRunning()) ||
               (options.launcherRunning && options.launcherRunning());
    };
    if (options.launcherRunning && options.launcherRunning()) {
        out.exitCode = 2;
        out.errorCode = "E_LAUNCHER_RUNNING";
        out.message = msg::FromUtf8(msg::kLauncherRunning);
        return out;
    }
    if (options.gameRunning && options.gameRunning()) {
        out.exitCode = 2;
        out.errorCode = "E_GAME_RUNNING";
        out.message = msg::FromUtf8(msg::kGameRunning);
        return out;
    }
    if (!IsGameDir(options.gameDir)) {
        out.exitCode = 4;
        out.errorCode = "E_GAME_INVALID";
        out.message = msg::FromUtf8(msg::kGameInvalid);
        return out;
    }

    const std::wstring localRev = LocalResourceRevision(options.gameDir);
    if (localRev.empty()) {
        out.exitCode = 4;
        out.errorCode = "E_VERSION_REVISION";
        out.message = msg::FromUtf8(msg::kNeedsGameUpdate);
        return out;
    }

    std::string error;
    FeedCheck feed;
    const FeedStatus fs = FetchFeed(http, Narrow(localRev), feed, error, options.feedUrl);
    if (fs == FeedStatus::Error) {
        out.exitCode = 4;
        out.errorCode = feed.errorCode.empty() ? "E_NET" : feed.errorCode;
        out.message = L"Не удалось получить список обновлений: " + Widen(error);
        return out;
    }
    if (fs == FeedStatus::NoPatch) {
        out.exitCode = 3;
        out.errorCode = "E_NO_PATCH";
        out.message = msg::NoPatch(Widen(feed.localRevision));
        return out;
    }

    InstallPlan plan;
    if (!BuildPlan(feed.patchManifest, options.gameDir, plan, error)) {
        out.exitCode = 4;
        out.errorCode = plan.errorCode.empty() ? "E_TARGET" : plan.errorCode;
        out.message = L"Не удалось найти файлы игры: " + Widen(error);
        return out;
    }
    if (!CheckGameVersion(plan, ReadGameVersion(options.gameDir), out.message)) {
        out.exitCode = 4;
        out.errorCode = "E_GAME_VERSION";
        return out;
    }
    std::string revCode;
    if (!CheckGameRevision(plan, out.message, &revCode)) {
        out.exitCode = 4;
        out.errorCode = revCode;
        return out;
    }

    const GateSummary summary = CheckBeforeDetailed(plan, options.stateDir);
    if (summary.result == GateResult::AlreadyInstalled) {
        out.exitCode = 0;
        out.message = msg::FromUtf8(msg::kAlreadyInstalled);
        return out;
    }
    if (summary.result == GateResult::NeedsRestore) {
        if (summary.nonRepairableCount > 0 || summary.unfixableMissingCount > 0 ||
            (summary.localBackupCount == 0 && summary.remoteRepairableCount == 0)) {
            out.exitCode = 4;
            out.errorCode = summary.code.empty() ? "E_VERSION_BEFORE" : summary.code;
            out.message = summary.detail;
            return out;
        }
        std::atomic<bool> cancel{false};
        BatchRepairReport rep;
        std::string repCode;
        if (!RepairBatch(plan, summary, options.stateDir, options.backupsDir, http, {}, cancel, rep, out.message, &repCode, runningAny)) {
            out.exitCode = 4;
            out.errorCode = repCode;
            return out;
        }
    } else if (summary.result != GateResult::Ok) {
        out.exitCode = 4;
        out.errorCode = summary.code.empty() ? "E_VERSION_BEFORE" : summary.code;
        out.message = summary.detail;
        return out;
    }

    if (plan.deltaArchive && summary.usedManaged && !SelectFullPatch(plan, error)) {
        out.exitCode = 4;
        out.errorCode = "E_MANIFEST_SCHEMA";
        out.message = L"Манифест не предлагает полный архив для обновления: " + Widen(error);
        return out;
    }
    if (runningAny()) {
        out.exitCode = 2;
        out.errorCode = (options.launcherRunning && options.launcherRunning()) ? "E_LAUNCHER_RUNNING" : "E_GAME_RUNNING";
        out.message = msg::FromUtf8(out.errorCode == "E_LAUNCHER_RUNNING" ? msg::kLauncherRunning : msg::kGameRunning);
        return out;
    }

    MakeDirs(options.downloadsDir);
    MakeDirs(options.stagingDir);
    const std::wstring sha12 = Widen(plan.zipSha256.substr(0, 12));
    const std::wstring zip = options.downloadsDir + L"\\patch-" + Widen(plan.resourceRevision) + L"-" + sha12 + L".zip";
    bool zipReady = false;
    std::string existingHash;
    if (FileExists(zip) && FileSize(zip) == plan.zipSize && Sha256File(zip, existingHash) && existingHash == plan.zipSha256)
        zipReady = true;
    std::atomic<bool> cancel{false};
    if (!zipReady) {
        const std::wstring part = zip + L".part";
        DownloadResult download = DownloadToPart(http, plan.archiveUrl, part, plan.zipSize, plan.zipSha256, {}, cancel);
        if (!download.ok) {
            out.exitCode = 4;
            out.errorCode = "E_DOWNLOAD";
            out.message = L"Не удалось скачать перевод: " + Widen(download.error);
            return out;
        }
        RemoveFile(zip);
        if (!MoveFileExW(part.c_str(), zip.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            out.exitCode = 4;
            out.errorCode = "E_DOWNLOAD";
            out.message = L"Не удалось сохранить архив перевода.";
            return out;
        }
    }

    const std::wstring staging = options.stagingDir + L"\\" + Widen(plan.resourceRevision) + L"-" +
                                 Widen(plan.patchVersion) + L"-" + sha12;
    InstallOptions installOpts;
    installOpts.gameRunning = runningAny;
    installOpts.cancel = &cancel;
    InstallReport report;
    if (!ApplyInstall(plan, zip, staging, options.stateDir, options.backupsDir, installOpts, report, out.message)) {
        out.exitCode = 4;
        out.errorCode = report.code;
        return out;
    }
    out.exitCode = 0;
    out.errorCode.clear();
    return out;
}

}  // namespace blueward
