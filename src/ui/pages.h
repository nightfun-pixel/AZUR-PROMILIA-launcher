#pragma once
// Pure page model. BuildMain/BuildSettings read an AppView and return rows and buttons; no window,
// no Direct2D, no COM. The layout below turns that model into rectangles that both the renderer and
// the hit test use, so a click can never disagree with what is drawn.

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "core/baseline_state.h"
#include "core/launcher_patch.h"

namespace blueward::ui {

enum class Page { Main, Files, Settings };

enum class Job { None, Checking, Installing, Restoring, Updating, UpdatingGame, Launcher };

// The action a click started. App keeps the last one so "Повторить" can re-run exactly what
// failed instead of guessing from an error-code substring.
enum class Action { None, Install, Restore, Previous, Recover, Launcher, SelfUpdate, CheckFeed, Play, Repair, RepairAndInstall, OpenYostar, UpdateGameAndPatch, ClearOriginalsCache };

struct AppView {
    Page page = Page::Main;
    bool hasGame = false;
    std::wstring gamePath;
    std::wstring gameVersion;
    std::wstring resourceRevision;
    // False when the game tree carries no delta manifest: the client has never finished downloading
    // resources, so the revision shown is the installed base one.
    bool resourcesDownloaded = true;
    std::wstring requiredRevision;  // patch revision from the feed; empty when no patch exists
    bool feedChecked = false;
    bool feedChecking = false;
    bool patchAvailable = false;
    bool noPatch = false;
    bool gameOutdated = false;
    std::wstring latestAvailableRevision;
    std::uint64_t downloadSizeBytes = 0;
    bool installed = false;
    std::wstring installedVersion;
    std::wstring installedAt;
    // The previous translation version is on disk and can be restored; the rollback action is
    // shown only when this is true.
    bool previousAvailable = false;
    bool updateAvailable = false;
    std::wstring latestPatch;
    bool launcherUpdate = false;
    std::wstring latestLauncher;
    bool unfinished = false;
    bool gameRunning = false;
    bool yostarRunning = false;
    Job job = Job::None;
    double progress = 0.0;  // 0..1
    bool indeterminate = false;
    int stageIndex = 0;     // 0..3: Проверка, Загрузка, Распаковка, Установка
    std::wstring status;
    std::wstring metricsLeft;
    std::wstring metricsRight;
    std::wstring feedback;
    // Last successful action line. It survives RefreshState and is shown until the next action, so
    // "Готово: перевод … установлен" is not replaced by the idle line on the same frame.
    std::wstring result;
    std::wstring error;
    std::wstring errorCode;
    std::wstring telegram;
    std::wstring discord = L"https://discord.gg/hMuCmrAuw";
    std::wstring github = L"https://github.com/nightfun-pixel/ap-launcher";
    std::wstring launcherVersion;
    bool video = true;
    bool checkUpdates = true;
    bool canInstall = true;
    LocalState localState = LocalState::NoGame;
    std::wstring gateDetail;
    std::wstring gateCode;
    bool launcherFound = false;
    OfficialLauncherState launcherState = OfficialLauncherState::NotFound;
    bool launcherOwned = false;  // state.json names a patch BLUEWARD applied to this archive
    int targetCount = 0;
    int repairTotal = 0;
    int repairLocal = 0;
    int repairRemote = 0;
    int repairUnfixable = 0;
    std::uint64_t repairRemoteBytes = 0;
    std::wstring stageNote;
    std::size_t originalsCacheCount = 0;
    std::uint64_t originalsCacheBytes = 0;
    std::vector<std::pair<std::wstring, std::wstring>> packageRevisions;
};

struct UiRow {
    std::wstring kind;      // "path", "text", "version", "link", "toggle", "about"
    std::wstring label;
    std::wstring value;
    bool emphasis = false;
    std::wstring actionId;  // optional inline button rendered inside this row on subpages
    std::wstring actionLabel;
    bool actionEnabled = true;
};

struct UiButton {
    std::wstring id;
    std::wstring label;
    bool primary = false;
    bool enabled = true;
};

struct UiModel {
    Page page = Page::Main;
    std::wstring title;
    std::wstring headerTitle;
    std::wstring subtitle;
    std::wstring lead;
    std::wstring badge;
    std::wstring notice;
    std::vector<UiRow> rows;
    std::vector<UiButton> buttons;
    bool showProgress = false;
    bool showStages = false;
    bool indeterminate = false;
    int stageIndex = 0;
    double progress = 0.0;
    std::wstring percent;
    std::wstring status;
    std::wstring stageNote;
    std::wstring metricsLeft;
    std::wstring metricsRight;
    bool success = false;  // status is a successful action result, not an idle hint
    bool isOutdated = false;
    bool isRunningWarning = false;
    bool hasLauncherUpdate = false;
    std::wstring launcherUpdateText;
    std::wstring feedback;
    std::wstring error;
    std::wstring errorCode;
    std::wstring footer;
    std::vector<std::wstring> links;  // labels of secondary links, e.g. Telegram
};

bool IsBusy(Job job);
// Cancellation exists for a feed/check/install job and for the self-update download. Restore and
// the official-launcher patch are not interruptible, so their "Отмена" stays disabled.
bool JobCancellable(Job job);
UiModel BuildMain(const AppView& view);
UiModel BuildFiles(const AppView& view);
UiModel BuildSettings(const AppView& view);

// The status line a click shows before the worker reports its first phase.
std::wstring ActionStatus(Action action);
// Fallback for an error that outlived its action (for example a feed check from startup).
Action ActionFromError(const std::wstring& errorCode);

// Esc: close an idle main window, go back from settings, cancel a cancellable job, ignore the rest.
enum class EscapeIntent { Close, Back, Cancel, Ignore };
EscapeIntent EscapeAction(Page page, Job job);

// Window title for the screen reader and the taskbar; carries the current status or the error.
std::wstring WindowTitle(const UiModel& model);

// "42 %" from 0.42; clamped to 0..100.
std::wstring FormatPercent(double progress);
std::wstring FormatBytes(std::uint64_t bytes);
std::wstring FormatSpeed(double bytesPerSec);
std::wstring FormatEta(double seconds);

struct Rect {
    float x = 0, y = 0, w = 0, h = 0;
    bool Contains(float px, float py) const { return px >= x && py >= y && px < x + w && py < y + h; }
};

struct PlacedButton {
    std::wstring id;
    Rect rect;
    bool primary = false;
    bool enabled = true;
    bool quiet = false;  // subtle outline/text button rather than solid block
};

struct PlacedRow {
    Rect rect;
    std::size_t index = 0;
};

struct Layout {
    Rect sidebar;
    Rect header;
    Rect workspace;
    Rect card;
    Rect title;
    Rect badge;
    Rect subtitle;
    Rect lead;
    Rect updateBanner;
    Rect progress;
    Rect metricsRow;
    Rect stageStrip;
    Rect message;
    Rect feedbackBar;
    std::vector<PlacedRow> rows;
    std::vector<PlacedButton> navButtons;    // main, files, settings in left sidebar
    std::vector<PlacedButton> sidebarLinks;  // telegram, discord, github in sidebar footer
    std::vector<PlacedButton> buttons;
    std::vector<PlacedButton> headerButtons;  // minimize, close
    float contentTop = 0;
    float contentBottom = 0;
};

Layout ComputeLayout(const UiModel& model, float width, float height);

}  // namespace blueward::ui
