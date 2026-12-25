#include "ui/pages.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "core/messages.h"
#include "core/version.h"
#include "ui/theme.h"

namespace blueward::ui {

namespace {

std::wstring ActionDisplayTitle(Action action, Job job) {
    switch (action) {
        case Action::Install:
        case Action::RepairAndInstall: return L"Установка перевода";
        case Action::Repair: return L"Восстановление оригиналов";
        case Action::Restore: return L"Возврат оригинала";
        case Action::Previous: return L"Возврат предыдущей версии";
        case Action::Recover: return L"Завершение отката";
        case Action::Launcher: return L"Перевод лаунчера Yostar";
        case Action::SelfUpdate: return L"Обновление BLUEWARD";
        case Action::UpdateGameAndPatch: return L"Обновление игры и перевода";
        case Action::CheckFeed: return L"Проверка обновлений";
        default: break;
    }
    switch (job) {
        case Job::Updating: return L"Обновление BLUEWARD";
        case Job::UpdatingGame: return L"Обновление игры и перевода";
        case Job::Restoring: return L"Восстановление файлов";
        case Job::Launcher: return L"Лаунчер Yostar";
        case Job::Checking: return L"Проверка обновлений";
        case Job::Installing: return L"Установка перевода";
        case Job::None: break;
    }
    return L"Операция";
}

std::wstring BuildPackageSummary(const AppView& view, const std::wstring& fallbackRev) {
    if (view.packageRevisions.empty()) return view.hasGame ? fallbackRev : L"не прочитаны";
    std::vector<std::wstring> revOrder;
    for (const auto& [pkg, prev] : view.packageRevisions) {
        if (std::find(revOrder.begin(), revOrder.end(), prev) == revOrder.end()) revOrder.push_back(prev);
    }
    std::wstring pkgSummary;
    for (const std::wstring& prev : revOrder) {
        std::wstring list;
        for (const auto& [pkg, p] : view.packageRevisions) {
            if (p != prev) continue;
            std::wstring shortName = pkg;
            const std::size_t pos = shortName.rfind(L"_package");
            if (pos != std::wstring::npos) shortName = shortName.substr(0, pos);
            if (shortName == L"raw_nostreaming") shortName = L"nostr";
            else if (shortName == L"raw_streaming") shortName = L"stream";
            else if (shortName == L"raw_base") shortName = L"base";
            if (!list.empty()) list += L", ";
            list += shortName;
        }
        if (!pkgSummary.empty()) pkgSummary += L" · ";
        pkgSummary += prev + L" (" + list + L")";
    }
    return pkgSummary.empty() ? fallbackRev : pkgSummary;
}

float EstimateButtonWidth(const UiButton& btn, bool primary, float maxW) {
    if (primary) {
        const float raw = 64.0f + static_cast<float>(btn.label.size()) * 9.2f;
        return std::clamp(raw, 210.0f, std::min(310.0f, maxW));
    }
    const float raw = 34.0f + static_cast<float>(btn.label.size()) * 7.8f;
    return std::clamp(raw, 118.0f, std::min(230.0f, maxW));
}

}  // namespace

bool IsBusy(Job job) { return job != Job::None; }

bool JobCancellable(Job job) {
    switch (job) {
        case Job::Checking:
        case Job::Installing:
        case Job::Updating:
        case Job::UpdatingGame:
            return true;
        default:
            return false;
    }
}

std::wstring ActionStatus(Action action) {
    switch (action) {
        case Action::Install: return msg::FromUtf8(msg::kPreflight);
        case Action::Restore: return msg::FromUtf8(msg::kRestoring);
        case Action::Previous: return msg::FromUtf8(msg::kRestoringPrevious);
        case Action::Recover: return msg::FromUtf8(msg::kRollingBack);
        case Action::Launcher: return msg::FromUtf8(msg::kLauncherPatching);
        case Action::SelfUpdate: return msg::FromUtf8(msg::kSelfChecking);
        case Action::CheckFeed: return msg::FromUtf8(msg::kChecking);
        case Action::Repair: return msg::FromUtf8(msg::kRepairing);
        case Action::Play: return L"Запускаю игру…";
        case Action::RepairAndInstall: return msg::FromUtf8(msg::kRepairing);
        case Action::OpenYostar: return L"Открываю лаунчер Yostar…";
        case Action::UpdateGameAndPatch: return L"Проверяем обновление игры…";
        case Action::ClearOriginalsCache: return L"Очищаем кэш оригиналов…";
        case Action::None: break;
    }
    return {};
}

Action ActionFromError(const std::wstring& errorCode) {
    const auto has = [&](const wchar_t* needle) { return errorCode.find(needle) != std::wstring::npos; };
    if (has(L"GAME_UPDATE") || has(L"GAME_MAJOR_UPDATE")) return Action::UpdateGameAndPatch;
    if (has(L"LAUNCHER")) return Action::Launcher;
    if (has(L"PREVIOUS")) return Action::Previous;
    if (has(L"SELFUPDATE")) return Action::SelfUpdate;
    if (has(L"REPAIR")) return Action::Repair;
    if (has(L"RESTORE")) return Action::Restore;
    if (has(L"ROLLBACK")) return Action::Recover;
    if (has(L"FEED")) return Action::CheckFeed;
    return Action::Install;
}

EscapeIntent EscapeAction(Page page, Job job) {
    if (IsBusy(job)) return JobCancellable(job) ? EscapeIntent::Cancel : EscapeIntent::Ignore;
    return page != Page::Main ? EscapeIntent::Back : EscapeIntent::Close;
}

std::wstring WindowTitle(const UiModel& model) {
    if (!model.error.empty()) {
        std::wstring text = L"BLUEWARD — ошибка: " + model.error;
        if (text.size() > 160) text = text.substr(0, 159) + L"…";
        return text;
    }
    if (!model.status.empty()) return L"BLUEWARD — " + model.status;
    return L"BLUEWARD";
}

std::wstring FormatPercent(double progress) {
    if (!(progress > 0.0)) return L"0 %";
    const double clamped = std::min(1.0, progress);
    const int percent = static_cast<int>(std::lround(clamped * 100.0));
    return std::to_wstring(percent) + L" %";
}

std::wstring FormatBytes(std::uint64_t bytes) {
    wchar_t buf[48]{};
    const double d = static_cast<double>(bytes);
    if (bytes >= (1ull << 30)) {
        std::swprintf(buf, 48, L"%.2f ГБ", d / static_cast<double>(1ull << 30));
    } else if (bytes >= (1ull << 20)) {
        std::swprintf(buf, 48, L"%.1f МБ", d / static_cast<double>(1ull << 20));
    } else if (bytes >= 1024ull) {
        std::swprintf(buf, 48, L"%.0f КБ", d / 1024.0);
    } else {
        std::swprintf(buf, 48, L"%llu Б", static_cast<unsigned long long>(bytes));
    }
    return buf;
}

std::wstring FormatSpeed(double bytesPerSec) {
    if (!(bytesPerSec > 0.0)) return L"—";
    wchar_t buf[48]{};
    if (bytesPerSec >= 1024.0 * 1024.0) {
        std::swprintf(buf, 48, L"%.1f МБ/с", bytesPerSec / (1024.0 * 1024.0));
    } else {
        std::swprintf(buf, 48, L"%.0f КБ/с", bytesPerSec / 1024.0);
    }
    return buf;
}

std::wstring FormatEta(double seconds) {
    if (!(seconds >= 0.0) || seconds > 86400.0) return L"";
    const int totalSec = std::max(1, static_cast<int>(std::lround(seconds)));
    if (totalSec < 60) return L"~" + std::to_wstring(totalSec) + L" сек";
    const int mins = totalSec / 60;
    const int rem = totalSec % 60;
    if (mins < 60) {
        return rem > 0 ? (L"~" + std::to_wstring(mins) + L" мин " + std::to_wstring(rem) + L" сек")
                       : (L"~" + std::to_wstring(mins) + L" мин");
    }
    return L"~" + std::to_wstring(mins / 60) + L" ч";
}

UiModel BuildMain(const AppView& view) {
    UiModel model;
    model.page = Page::Main;
    model.headerTitle = L"Главная";

    const bool busy = IsBusy(view.job);
    const std::wstring revLabel =
        view.resourceRevision.empty() ? std::wstring(msg::FromUtf8(msg::kUnknown)) : view.resourceRevision;
    if (view.hasGame) {
        const std::wstring gver =
            view.gameVersion.empty() ? std::wstring(msg::FromUtf8(msg::kUnknown)) : view.gameVersion;
        model.subtitle = L"Клиент " + gver + L" · Ревизия " + revLabel;
    } else {
        model.subtitle = L"Папка клиента AzurPromiliaJP.exe ещё не выбрана";
    }

    if (view.launcherUpdate && !busy) {
        model.hasLauncherUpdate = true;
        model.launcherUpdateText = L"Доступна новая версия BLUEWARD " + view.latestLauncher;
        model.buttons.push_back({L"update", L"Обновить", false, true});
    }
    model.feedback = view.feedback;

    if (busy) {
        model.badge = L"Выполняется операция";
        model.title = ActionDisplayTitle(Action::None, view.job);
        model.lead = view.gameVersion.empty() ? L"" : (L"Клиент " + view.gameVersion + L" · Ревизия " + revLabel);
        model.showProgress = (view.job == Job::Checking || view.job == Job::Installing ||
                              view.job == Job::Updating || view.job == Job::UpdatingGame ||
                              view.job == Job::Restoring || view.job == Job::Launcher);
        model.showStages = (view.job == Job::Checking || view.job == Job::Installing ||
                            view.job == Job::Updating || view.job == Job::UpdatingGame);
        model.stageIndex = std::clamp(view.stageIndex, 0, 3);
        model.indeterminate = view.indeterminate || (view.job == Job::Restoring || view.job == Job::Launcher);
        model.progress = std::clamp(view.progress, 0.0, 1.0);
        model.percent = model.indeterminate ? L"•••" : FormatPercent(view.progress);
        model.status = view.status;
        model.stageNote = view.stageNote;
        model.metricsLeft = view.metricsLeft;
        model.metricsRight = view.metricsRight;
        model.error = view.error;
        model.errorCode = view.errorCode;
        model.buttons.push_back({L"cancel", L"Отмена", true, JobCancellable(view.job)});
        return model;
    }

    // Idle Hero stage
    const bool gateReady = view.hasGame && view.canInstall;
    const bool playWithoutPatch = view.hasGame && view.feedChecked && view.noPatch &&
                                  view.localState == LocalState::Ready && view.resourcesDownloaded &&
                                  !view.installed && view.error.empty() && !view.gameOutdated;
    const bool offerPrevious = view.installed && view.previousAvailable && view.error.empty();

    if (!view.error.empty()) {
        model.badge = view.errorCode.empty() ? L"Ошибка" : L"Ошибка · " + view.errorCode;
    } else if (view.unfinished) {
        model.badge = L"Незавершённый откат";
    } else if (!view.hasGame) {
        model.badge = L"Клиент не найден";
    } else if (view.localState == LocalState::NeedsGameUpdate && !view.resourcesDownloaded) {
        model.badge = L"Ресурсы не скачаны";
    } else if (view.gameOutdated) {
        model.badge = L"Клиент устарел";
        model.isOutdated = true;
    } else if (view.feedChecking) {
        model.badge = L"Проверка обновлений…";
    } else if (view.noPatch) {
        model.badge = L"Патч ещё не выпущен";
    } else if (view.updateAvailable && !view.latestPatch.empty()) {
        model.badge = L"Доступно обновление · " + view.latestPatch;
    } else if (view.installed) {
        model.badge = view.installedVersion.empty() ? L"Перевод установлен" : L"Установлен · " + view.installedVersion;
    } else {
        model.badge = L"Готово к установке";
    }

    if (!view.hasGame) {
        model.title = L"Выберите папку\nс игрой";
        model.lead = L"Укажите папку, где находится AzurPromiliaJP.exe. После этого можно сразу поставить перевод.";
    } else if (view.localState == LocalState::NeedsGameUpdate && !view.resourcesDownloaded) {
        model.title = L"Скачайте ресурсы\nв игре";
        model.lead = msg::FromUtf8(msg::kResourcesPending);
    } else if (view.gameOutdated) {
        model.title = L"Доступно обновление\nигры";
        const std::wstring targetRev =
            view.latestAvailableRevision.empty() ? L"актуальную" : view.latestAvailableRevision;
        model.lead = L"У вас ревизия " + revLabel + L", а доступна " + targetRev +
                     L". BLUEWARD может обновить игру с официального CDN и сразу поставить перевод.";
    } else {
        model.title = L"Azur Promilia\nна русском";
        if (view.noPatch) {
            model.lead = L"Для ревизии " + revLabel + L" перевод ещё готовится. Можно запустить игру без перевода.";
        } else if (view.updateAvailable && !view.latestPatch.empty()) {
            model.lead = L"Вышел пакет " + view.latestPatch +
                         (view.downloadSizeBytes > 0 ? (L" (" + FormatBytes(view.downloadSizeBytes) + L")") : L"") +
                         L". Старые сохранения оригиналов сохраняются автоматически.";
        } else if (view.installed) {
            model.lead = L"Русская локализация активна" +
                         (view.installedAt.empty() ? L"." : (L" · " + msg::HumanUtc(view.installedAt) + L".")) +
                         L" Вы можете запустить игру или в один клик вернуть японский оригинал.";
        } else {
            model.lead = L"Сюжет, задания, интерфейс и карты на русском языке." +
                         (view.downloadSizeBytes > 0 ? (L" Размер загрузки: ~" + FormatBytes(view.downloadSizeBytes) + L".") : L"");
        }
    }

    if (view.error.empty() && (view.gameRunning || view.yostarRunning)) {
        model.isRunningWarning = true;
        if (view.gameRunning && view.yostarRunning) {
            model.notice = L"Игра и лаунчер Yostar запущены — закройте их перед изменением файлов.";
        } else if (view.yostarRunning) {
            model.notice = L"Лаунчер Yostar сейчас запущен — закройте его перед установкой или откатом.";
        } else {
            model.notice = L"AzurPromiliaJP.exe запущен — закройте игру перед установкой или откатом.";
        }
    }

    // Primary Hero CTA + clean contextual secondary actions (never overcrowded)
    if (view.unfinished) {
        model.buttons.push_back({L"recover", L"Завершить откат", true, true});
    } else if (!view.hasGame) {
        model.buttons.push_back({L"pick", L"Выбрать папку игры", true, true});
    } else if (view.errorCode == L"E_VERSION_BEFORE_REPAIRABLE") {
        model.buttons.push_back({L"repair_install", L"Восстановить и установить", true, true});
    } else if (view.gameOutdated) {
        const bool canUpdate = view.hasGame && !view.gameRunning && !view.yostarRunning;
        model.buttons.push_back({L"update_game", L"Обновить игру и перевод", true, canUpdate});
        if (view.launcherFound) {
            model.buttons.push_back({L"yostar", L"Открыть Yostar", false, true});
        }
        model.buttons.push_back({L"check", L"Проверить снова", false, true});
    } else if (view.localState == LocalState::NeedsGameUpdate && !view.resourcesDownloaded) {
        if (view.launcherFound) {
            model.buttons.push_back({L"yostar", L"Открыть Yostar", true, true});
            model.buttons.push_back({L"check", L"Проверить снова", false, true});
        } else {
            model.buttons.push_back({L"check", L"Проверить снова", true, true});
        }
    } else if (view.noPatch) {
        if (playWithoutPatch) {
            model.buttons.push_back({L"play", L"Играть без перевода", true, true});
            model.buttons.push_back({L"check", L"Проверить обновления", false, true});
        } else {
            model.buttons.push_back({L"check", L"Проверить обновления", true, true});
        }
    } else if (view.updateAvailable) {
        model.buttons.push_back({L"install", L"Обновить перевод", true, gateReady});
        model.buttons.push_back({L"play", L"Играть", false, true});
        model.buttons.push_back({L"restore", L"Вернуть оригинал", false, view.installed});
        if (offerPrevious) model.buttons.push_back({L"previous", L"Предыдущая версия", false, true});
    } else if (view.installed) {
        model.buttons.push_back({L"play", L"Играть", true, true});
        model.buttons.push_back({L"install", L"Переустановить", false, gateReady});
        model.buttons.push_back({L"restore", L"Вернуть оригинал", false, true});
        if (offerPrevious) model.buttons.push_back({L"previous", L"Предыдущая версия", false, true});
    } else {
        model.buttons.push_back({L"install", L"Установить перевод", true, gateReady});
        if (view.launcherFound)
            model.buttons.push_back({L"launcher", view.launcherOwned ? L"Вернуть Yostar" : L"Перевести Yostar", false, true});
    }

    // Add launcher Yostar button subtly if not already added in Ready branch
    if (view.hasGame && !view.unfinished && view.launcherFound && !view.gameOutdated &&
        view.error.empty() && (view.installed || view.noPatch) && model.buttons.size() < 4) {
        bool already = false;
        for (const auto& b : model.buttons)
            if (b.id == L"launcher") already = true;
        if (!already)
            model.buttons.push_back({L"launcher", view.launcherOwned ? L"Вернуть Yostar" : L"Перевести Yostar", false, true});
    }

    if (!view.error.empty()) {
        model.buttons.push_back({L"retry", L"Повторить", false, true});
        model.buttons.push_back({L"copy", L"Скопировать ошибку", false, true});
        model.buttons.push_back({L"details", L"Подробнее", false, true});
    }

    if (!view.error.empty()) {
        model.status = view.status;
    } else if (view.feedChecking && view.hasGame) {
        model.status = L"Проверка: ресурс " + revLabel;
    } else if (view.noPatch && view.hasGame) {
        model.status = view.gameOutdated
                           ? L"Клиент устарел (" + revLabel + L" < " + view.latestAvailableRevision + L")"
                           : msg::NoPatch(view.resourceRevision, !view.resourcesDownloaded);
    } else if (!view.result.empty()) {
        model.status = view.result;
        model.success = true;
    } else {
        switch (view.localState) {
            case LocalState::NoGame: model.status = msg::FromUtf8(msg::kIdleNoGame); break;
            case LocalState::NeedsGameUpdate: model.status = msg::FromUtf8(msg::kNeedsGameUpdate); break;
            case LocalState::Ready: model.status = msg::FromUtf8(msg::kIdleReady); break;
            case LocalState::Installed: model.status = msg::FromUtf8(msg::kIdleInstalled); break;
        }
    }
    model.error = view.error;
    model.errorCode = view.errorCode;
    if (!view.telegram.empty()) model.links.push_back(L"Telegram");
    return model;
}

UiModel BuildFiles(const AppView& view) {
    UiModel model;
    model.page = Page::Files;
    model.headerTitle = L"Патчи и файлы";
    model.title = L"Патчи и файлы";
    const std::wstring rev = view.resourceRevision.empty() ? std::wstring(msg::FromUtf8(msg::kUnknown)) : view.resourceRevision;
    model.subtitle = L"Схема 2 (до 600 целей) · Ревизия " + rev;
    model.feedback = view.feedback;

    const bool busy = IsBusy(view.job);
    if (view.launcherUpdate && !busy) {
        model.hasLauncherUpdate = true;
        model.launcherUpdateText = L"Доступна новая версия BLUEWARD " + view.latestLauncher;
    }

    std::wstring patchRow = L"не установлен";
    if (view.installed) {
        patchRow = view.installedVersion + (view.installedAt.empty() ? L"" : L" · " + msg::HumanUtc(view.installedAt));
    } else if (view.patchAvailable && !view.latestPatch.empty()) {
        patchRow = L"доступен " + view.latestPatch +
                   (view.downloadSizeBytes > 0 ? L" (~" + FormatBytes(view.downloadSizeBytes) + L")" : L"");
    } else if (view.gameOutdated && !view.latestAvailableRevision.empty()) {
        patchRow = L"клиент устарел · актуален для " + view.latestAvailableRevision;
    } else if (view.noPatch) {
        patchRow = msg::NoPatchRow(view.resourceRevision, !view.resourcesDownloaded);
    }

    const std::wstring targetsText =
        view.targetCount > 0 ? std::to_wstring(view.targetCount) + L" файлов (лимит 600)" : L"манифест патча не загружен";

    std::wstring repairText = L"Локальные .apbak готовы";
    if (view.repairTotal > 0) {
        repairText = L"Изменено " + std::to_wstring(view.repairTotal) + L": локально " +
                     std::to_wstring(view.repairLocal) + L", с сервера " + std::to_wstring(view.repairRemote);
        if (view.repairUnfixable > 0) repairText += L", вручную " + std::to_wstring(view.repairUnfixable);
    }

    const std::wstring pkgSummary = BuildPackageSummary(view, rev);

    std::wstring yostarStatus = L"не найден";
    switch (view.launcherState) {
        case OfficialLauncherState::Original: yostarStatus = L"японский оригинал"; break;
        case OfficialLauncherState::Patched: yostarStatus = L"русский перевод"; break;
        case OfficialLauncherState::Modified: yostarStatus = L"изменён другим инструментом"; break;
        case OfficialLauncherState::NotFound: break;
    }

    model.rows.push_back({L"version", L"Пакет перевода", patchRow, view.installed, L"check", L"Проверить", !busy});
    model.rows.push_back({L"text", L"Цели манифеста", targetsText, view.targetCount > 0, L"restore", L"Вернуть оригинал",
                          view.installed && !busy});
    model.rows.push_back({L"text", L"Целостность файлов", repairText, view.repairTotal > 0, L"repair", L"Проверить и починить",
                          view.hasGame && !busy});
    model.rows.push_back({L"text", L"Пакеты игры", pkgSummary, false, L"launcher",
                          view.launcherOwned ? L"Вернуть Yostar" : L"Перевести Yostar", view.launcherFound && !busy});
    model.rows.push_back({L"text", L"Лаунчер Yostar", yostarStatus, view.launcherState == OfficialLauncherState::Patched,
                          L"yostar", L"Открыть Yostar", view.launcherFound && !busy});
    model.rows.push_back({L"path", L"Папка игры", view.hasGame ? view.gamePath : L"Не выбрана", true, L"opengame",
                          L"Открыть папку", view.hasGame && !busy});

    // Populate model.buttons so hit-testing, accessibility, Tab order, and tests stay 100% consistent.
    for (const UiRow& row : model.rows) {
        if (!row.actionId.empty()) {
            model.buttons.push_back({row.actionId, row.actionLabel, row.actionId == L"check", row.actionEnabled});
        }
    }
    model.buttons.push_back({L"openlog", L"Открыть журнал", false, true});

    model.status = view.status;
    model.error = view.error;
    model.errorCode = view.errorCode;
    return model;
}

UiModel BuildSettings(const AppView& view) {
    UiModel model;
    model.page = Page::Settings;
    model.headerTitle = L"Настройки";
    model.title = L"Настройки";
    model.subtitle = L"BLUEWARD " + (view.launcherVersion.empty() ? std::wstring(kBluewardVersionW) : view.launcherVersion);
    model.feedback = view.feedback;

    const bool busy = IsBusy(view.job);
    if (view.launcherUpdate && !busy) {
        model.hasLauncherUpdate = true;
        model.launcherUpdateText = L"Доступна новая версия BLUEWARD " + view.latestLauncher;
    }

    const std::wstring tgDisplay = view.telegram.empty() ? L"https://t.me/nightwave_ru" : view.telegram;
    model.rows.push_back({L"path", L"Папка игры", view.hasGame ? view.gamePath : L"Не выбрана", true, L"pick",
                          L"Выбрать папку", !busy});
    model.rows.push_back({L"toggle", L"Видео на фоне", view.video ? L"Включено" : L"Выключено", false, L"toggle",
                          view.video ? L"Выключить" : L"Включить", !busy});
    model.rows.push_back({L"toggle", L"Обновления", view.checkUpdates ? L"Проверять при запуске" : L"Вручную", false,
                          L"toggles", view.checkUpdates ? L"Отключить" : L"Включить", !busy});
    const std::wstring cacheText = view.originalsCacheCount > 0
                                       ? (std::to_wstring(view.originalsCacheCount) + L" файлов · " +
                                          FormatBytes(view.originalsCacheBytes))
                                       : L"Пусто";
    model.rows.push_back({L"text", L"Кэш оригиналов", cacheText, false, L"clear_cache", L"Очистить кэш", !busy});
    model.rows.push_back({L"link", L"Telegram", tgDisplay, true, L"telegram", L"Открыть", true});
    model.rows.push_back({L"about", L"Версия",
                          model.subtitle + (view.launcherUpdate ? L" · доступно " + view.latestLauncher : L" · последняя версия"),
                          view.launcherUpdate,
                          view.launcherUpdate ? L"update" : L"openlog",
                          view.launcherUpdate ? L"Обновить" : L"Открыть журнал",
                          view.launcherUpdate ? !busy : true});
    model.footer = msg::FromUtf8(msg::kAbout);

    for (const UiRow& row : model.rows) {
        if (!row.actionId.empty()) {
            model.buttons.push_back({row.actionId, row.actionLabel, false, row.actionEnabled});
        }
    }
    if (view.launcherUpdate) {
        model.buttons.push_back({L"openlog", L"Открыть журнал", false, true});
    }
    model.status = view.status;
    model.error = view.error;
    model.errorCode = view.errorCode;
    return model;
}

Layout ComputeLayout(const UiModel& model, float width, float height) {
    Layout layout;
    const float sidebarW = theme::kSidebarWidth;
    const float headerH = theme::kHeaderHeight;
    layout.sidebar = {0, 0, sidebarW, std::max(320.0f, height)};
    layout.header = {sidebarW, 0, std::max(240.0f, width - sidebarW), headerH};
    layout.workspace = {sidebarW, headerH, std::max(240.0f, width - sidebarW), std::max(240.0f, height - headerH)};

    // Sidebar navigation & community links
    const float navX = 12.0f;
    const float navW = sidebarW - 24.0f;
    const bool lockNav = model.showProgress;
    layout.navButtons.push_back({L"nav_main", {navX, 92.0f, navW, 36.0f}, model.page == Page::Main, !lockNav});
    layout.navButtons.push_back({L"nav_files", {navX, 134.0f, navW, 36.0f}, model.page == Page::Files, !lockNav});
    layout.navButtons.push_back({L"nav_settings", {navX, 176.0f, navW, 36.0f}, model.page == Page::Settings, !lockNav});

    const float linkStartY = std::max(240.0f, height - 116.0f);
    layout.sidebarLinks.push_back({L"telegram", {navX, linkStartY, navW, 28.0f}, false, true});
    layout.sidebarLinks.push_back({L"discord", {navX, linkStartY + 32.0f, navW, 28.0f}, false, true});
    layout.sidebarLinks.push_back({L"github", {navX, linkStartY + 64.0f, navW, 28.0f}, false, true});

    // Caption controls
    float headerX = width - 42.0f;
    layout.headerButtons.push_back({L"close", {headerX, 8.0f, 32.0f, 28.0f}, false, true});
    headerX -= 36.0f;
    layout.headerButtons.push_back({L"minimize", {headerX, 8.0f, 32.0f, 28.0f}, false, true});

    const bool compact = width < 920.0f || height < 680.0f;
    const float padX = compact ? 24.0f : 44.0f;
    const float padTop = compact ? 18.0f : 32.0f;
    const float innerW = std::max(280.0f, layout.workspace.w - padX * 2.0f);
    float y = layout.workspace.y + padTop;

    // Optional slim self-update banner
    if (model.hasLauncherUpdate && !model.showProgress) {
        const float bw = std::min(760.0f, innerW);
        layout.updateBanner = {layout.workspace.x + padX, y, bw, 36.0f};
        y += 48.0f;
    }

    if (model.page == Page::Main && model.showProgress) {
        // Dedicated Operation Panel
        const float opW = std::min(620.0f, innerW);
        const float opX = layout.workspace.x + padX;
        const float opH = model.showStages ? 316.0f : 264.0f;
        layout.card = {opX, y + (compact ? 12.0f : 28.0f), opW, std::min(opH, layout.workspace.y + layout.workspace.h - y - 24.0f)};
        const float ix = layout.card.x + 28.0f;
        const float iw = layout.card.w - 56.0f;
        layout.badge = {ix, layout.card.y + 22.0f, iw, 20.0f};
        layout.title = {ix, layout.card.y + 46.0f, iw, 34.0f};
        float cy = layout.card.y + 88.0f;
        if (model.showStages) {
            layout.stageStrip = {ix, cy, iw, 36.0f};
            cy += 48.0f;
        }
        layout.message = {ix, cy, iw - 84.0f, 44.0f};
        layout.progress = {ix, cy + 52.0f, iw, 8.0f};
        layout.metricsRow = {ix, cy + 68.0f, iw, 20.0f};

        for (const UiButton& b : model.buttons) {
            if (b.id == L"cancel") {
                layout.buttons.push_back({b.id, {ix, layout.card.y + layout.card.h - 54.0f, 148.0f, 36.0f}, true, b.enabled, false});
            }
        }
        return layout;
    }

    if (model.page == Page::Main) {
        // Full-bleed Hero stage on Main
        const float heroW = std::min(580.0f, innerW);
        const float heroX = layout.workspace.x + padX;
        layout.card = {heroX, y, heroW, std::max(260.0f, layout.workspace.y + layout.workspace.h - y - 20.0f)};
        layout.contentTop = y;

        float cy = y + (compact ? 4.0f : 16.0f);
        layout.badge = {heroX, cy, std::min(340.0f, heroW), 26.0f};
        cy += 38.0f;

        const bool multiTitle = model.title.find(L'\n') != std::wstring::npos;
        const float titleH = multiTitle ? 86.0f : 44.0f;
        layout.title = {heroX, cy, heroW, titleH};
        cy += titleH + 8.0f;

        layout.subtitle = {heroX, cy, heroW, 20.0f};
        cy += 28.0f;

        layout.lead = {heroX, cy, std::min(500.0f, heroW), 58.0f};
        cy += 64.0f;

        if (!model.error.empty()) {
            const float errH = model.error.size() > 110 ? 96.0f : 78.0f;
            layout.message = {heroX, cy, heroW, errH};
            cy += errH + 14.0f;
        } else if (!model.notice.empty()) {
            layout.message = {heroX, cy, heroW, 42.0f};
            cy += 52.0f;
        } else if (model.success && !model.status.empty()) {
            layout.message = {heroX, cy, heroW, 28.0f};
            cy += 36.0f;
        }
        layout.contentBottom = cy;

        // Place Primary CTA + wrapped secondary row + optional updateBanner button
        const float bottomLimit = layout.workspace.y + layout.workspace.h - 28.0f;
        float bx = heroX;
        float by = std::min(cy + 4.0f, bottomLimit - 96.0f);
        bool hadPrimary = false;
        for (const UiButton& btn : model.buttons) {
            if (btn.id == L"update") continue;  // placed in the top updateBanner strip
            if (btn.primary && !hadPrimary) {
                const float bw = EstimateButtonWidth(btn, true, heroW);
                layout.buttons.push_back({btn.id, {bx, by, bw, 44.0f}, true, btn.enabled, false});
                by += 54.0f;
                bx = heroX;
                hadPrimary = true;
            } else {
                const float bw = EstimateButtonWidth(btn, false, heroW);
                if (bx > heroX && bx + bw > heroX + heroW) {
                    bx = heroX;
                    by += 40.0f;
                }
                layout.buttons.push_back({btn.id, {bx, by, bw, 34.0f}, false, btn.enabled, true});
                bx += bw + 8.0f;
            }
        }
        if (model.hasLauncherUpdate && layout.updateBanner.w > 0.0f) {
            layout.buttons.push_back(
                {L"update", {layout.updateBanner.x + layout.updateBanner.w - 116.0f, layout.updateBanner.y + 4.0f, 108.0f, 28.0f},
                 false, true, false});
        }
        if (!model.feedback.empty()) {
            layout.feedbackBar = {heroX, layout.workspace.y + layout.workspace.h - 32.0f, heroW, 22.0f};
        }
        return layout;
    }

    // Files & Settings: clean full-width charcoal list with right-aligned inline action per row
    const float docW = std::min(760.0f, innerW);
    const float docX = layout.workspace.x + padX;
    layout.card = {docX, y, docW, std::max(260.0f, layout.workspace.y + layout.workspace.h - y - 16.0f)};
    layout.title = {docX, y, docW, 38.0f};
    layout.subtitle = {docX, y + 40.0f, docW, 20.0f};
    float ry = y + 74.0f;
    layout.contentTop = ry;

    const float rowH = compact ? 50.0f : 56.0f;
    const float inlineBtnW = compact ? 156.0f : 176.0f;
    for (std::size_t i = 0; i < model.rows.size(); ++i) {
        const UiRow& row = model.rows[i];
        const Rect r{docX, ry, docW, rowH};
        layout.rows.push_back({r, i});
        if (!row.actionId.empty()) {
            layout.buttons.push_back({row.actionId,
                                      {docX + docW - inlineBtnW, ry + (rowH - 32.0f) * 0.5f, inlineBtnW, 32.0f},
                                      row.actionId == L"check",
                                      row.actionEnabled,
                                      row.actionId != L"check"});
        }
        ry += rowH;
    }
    layout.contentBottom = ry;

    // Standalone bottom utility buttons that didn't belong to a specific row (e.g. openlog on Files)
    float extraX = docX;
    const float extraY = ry + 14.0f;
    for (const UiButton& b : model.buttons) {
        bool placedInRow = false;
        for (const UiRow& r : model.rows)
            if (r.actionId == b.id) placedInRow = true;
        if (!placedInRow) {
            const float bw = EstimateButtonWidth(b, false, docW);
            layout.buttons.push_back({b.id, {extraX, extraY, bw, 32.0f}, false, b.enabled, true});
            extraX += bw + 10.0f;
        }
    }
    if (model.hasLauncherUpdate && layout.updateBanner.w > 0.0f) {
        layout.buttons.push_back(
            {L"update", {layout.updateBanner.x + layout.updateBanner.w - 116.0f, layout.updateBanner.y + 4.0f, 108.0f, 28.0f},
             false, true, false});
    }
    if (!model.feedback.empty()) {
        layout.feedbackBar = {docX, layout.workspace.y + layout.workspace.h - 32.0f, docW, 22.0f};
    }
    return layout;
}

}  // namespace blueward::ui
