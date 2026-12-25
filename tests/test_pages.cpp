#include "check.h"

#include "core/messages.h"
#include "ui/pages.h"
#include "ui/theme.h"

namespace {

const blueward::ui::UiButton* Find(const blueward::ui::UiModel& model, const std::wstring& id) {
    for (const blueward::ui::UiButton& button : model.buttons)
        if (button.id == id) return &button;
    return nullptr;
}

const blueward::ui::UiRow* FindRow(const blueward::ui::UiModel& model, const std::wstring& label) {
    for (const blueward::ui::UiRow& row : model.rows)
        if (row.label == label) return &row;
    return nullptr;
}

const blueward::ui::PlacedButton* FindPlaced(const blueward::ui::Layout& layout, const std::wstring& id) {
    for (const blueward::ui::PlacedButton& button : layout.buttons)
        if (button.id == id) return &button;
    return nullptr;
}

bool Overlaps(const blueward::ui::Rect& a, const blueward::ui::Rect& b) {
    return a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h;
}

void CheckWorkspaceBounds(const blueward::ui::Layout& layout, float width, float height) {
    CHECK(layout.sidebar.w == blueward::theme::kSidebarWidth);
    CHECK(layout.header.x == layout.sidebar.w);
    CHECK(layout.header.h == blueward::theme::kHeaderHeight);
    CHECK(layout.workspace.x == layout.sidebar.w);
    CHECK(layout.workspace.y == layout.header.h);
    for (std::size_t i = 0; i < layout.buttons.size(); ++i) {
        const auto& b = layout.buttons[i];
        CHECK(b.rect.x >= layout.workspace.x);
        CHECK(b.rect.y >= layout.workspace.y);
        CHECK(b.rect.x + b.rect.w <= width + 0.01f);
        CHECK(b.rect.y + b.rect.h <= height + 0.01f);
        for (std::size_t j = i + 1; j < layout.buttons.size(); ++j) {
            CHECK(!Overlaps(b.rect, layout.buttons[j].rect));
        }
    }
}

}  // namespace

void RunPageTests() {
    {
        // T-019: no game folder -> folder picker is the primary Hero CTA.
        blueward::ui::AppView view;
        view.launcherVersion = L"0.2.0";
        view.localState = blueward::LocalState::NoGame;
        view.canInstall = false;
        const blueward::ui::UiModel model = blueward::ui::BuildMain(view);
        CHECK(Find(model, L"install") == nullptr);
        CHECK(Find(model, L"restore") == nullptr);
        const blueward::ui::UiButton* pick = Find(model, L"pick");
        CHECK(pick != nullptr);
        CHECK(pick && pick->label == L"Выбрать папку игры");
        CHECK(pick && pick->primary && pick->enabled);
        CHECK(model.buttons.size() == 1);
        CHECK(model.badge == L"Клиент не найден");
        CHECK(model.status == blueward::msg::FromUtf8(blueward::msg::kIdleNoGame));
        const blueward::ui::Layout layout = blueward::ui::ComputeLayout(model, 760.0f, 660.0f);
        CheckWorkspaceBounds(layout, 760.0f, 660.0f);
        const blueward::ui::PlacedButton* placed = FindPlaced(layout, L"pick");
        CHECK(placed != nullptr && placed->primary && placed->enabled);
        CHECK(layout.rows.empty());  // Main is a full-bleed Hero stage, not a 5-row modal card.
    }
    {
        // Missing folder with an error keeps update banner + error actions + Hero CTA without overlapping.
        blueward::ui::AppView view;
        view.launcherVersion = L"0.2.0";
        view.localState = blueward::LocalState::NoGame;
        view.launcherUpdate = true;
        view.latestLauncher = L"0.2.1";
        view.launcherFound = true;
        view.launcherState = blueward::OfficialLauncherState::Original;
        view.error = L"Не удалось открыть папку игры.";
        view.errorCode = L"E_NET";
        const blueward::ui::UiModel model = blueward::ui::BuildMain(view);
        CHECK(model.hasLauncherUpdate);
        CHECK(Find(model, L"pick") != nullptr);
        CHECK(Find(model, L"update") != nullptr);
        CHECK(Find(model, L"retry") != nullptr);
        CHECK(Find(model, L"copy") != nullptr);
        CHECK(Find(model, L"details") != nullptr);
        CHECK(Find(model, L"install") == nullptr);
        CHECK(Find(model, L"restore") == nullptr);
        CHECK(Find(model, L"play") == nullptr);
        const blueward::ui::Layout layout = blueward::ui::ComputeLayout(model, 760.0f, 660.0f);
        CheckWorkspaceBounds(layout, 760.0f, 660.0f);
        CHECK(layout.updateBanner.w > 200.0f);

        // Recovery still owns Main primary CTA, and a running job transitions into Operation panel.
        view.error.clear();
        view.errorCode.clear();
        view.unfinished = true;
        const blueward::ui::UiModel recovering = blueward::ui::BuildMain(view);
        CHECK(Find(recovering, L"recover") != nullptr);
        CHECK(Find(recovering, L"pick") == nullptr);
        view.unfinished = false;
        view.job = blueward::ui::Job::Checking;
        const blueward::ui::UiModel busy = blueward::ui::BuildMain(view);
        CHECK(Find(busy, L"cancel") != nullptr);
        CHECK(Find(busy, L"pick") == nullptr);
    }
    {
        // Repairable Unknown error promotes `repair_install` ("Восстановить и установить") as primary CTA.
        blueward::ui::AppView view;
        view.hasGame = true;
        view.localState = blueward::LocalState::Ready;
        view.canInstall = true;
        view.error = L"Файл x.r изменён неизвестным образом.";
        view.errorCode = L"E_VERSION_BEFORE_REPAIRABLE";
        const blueward::ui::UiModel repairable = blueward::ui::BuildMain(view);
        const blueward::ui::UiButton* repair = Find(repairable, L"repair_install");
        CHECK(repair != nullptr);
        CHECK(repair && repair->label == L"Восстановить и установить");
        CHECK(repair && repair->primary && repair->enabled);
        CHECK(blueward::ui::ActionFromError(L"E_VERSION_BEFORE_REPAIRABLE") == blueward::ui::Action::Repair);
        CHECK(blueward::ui::ActionStatus(blueward::ui::Action::Repair) ==
              blueward::msg::FromUtf8(blueward::msg::kRepairing));
        CHECK(blueward::ui::ActionStatus(blueward::ui::Action::OpenYostar) == L"Открываю лаунчер Yostar…");

        view.errorCode = L"E_VERSION_BEFORE";
        const blueward::ui::UiModel plain = blueward::ui::BuildMain(view);
        CHECK(Find(plain, L"repair_install") == nullptr);
    }
    {
        // Outdated client revision (e.g. 35107087 when feed-index reports 35381908) guides user
        // to update via Yostar launcher and promotes `Открыть Yostar` when official launcher exists.
        blueward::ui::AppView view;
        view.hasGame = true;
        view.gameVersion = L"1.0.2";
        view.resourceRevision = L"35107087";
        view.feedChecked = true;
        view.noPatch = true;
        view.gameOutdated = true;
        view.latestAvailableRevision = L"35381908";
        view.localState = blueward::LocalState::Ready;
        view.canInstall = false;
        view.launcherFound = true;
        const blueward::ui::UiModel model = blueward::ui::BuildMain(view);
        CHECK(model.isOutdated);
        CHECK(model.badge == L"Клиент устарел");
        CHECK(model.lead.find(L"35107087") != std::wstring::npos);
        CHECK(model.lead.find(L"35381908") != std::wstring::npos);
        const blueward::ui::UiButton* updateGame = Find(model, L"update_game");
        CHECK(updateGame != nullptr && updateGame->primary && updateGame->enabled);
        CHECK(updateGame && updateGame->label == L"Обновить игру и перевод");
        const blueward::ui::UiButton* yostar = Find(model, L"yostar");
        CHECK(yostar != nullptr && !yostar->primary && yostar->enabled);
        CHECK(Find(model, L"check") != nullptr);
        CHECK(Find(model, L"install") == nullptr);

        view.gameRunning = true;
        const blueward::ui::UiModel runningModel = blueward::ui::BuildMain(view);
        const blueward::ui::UiButton* updateDisabled = Find(runningModel, L"update_game");
        CHECK(updateDisabled != nullptr && !updateDisabled->enabled);
    }
    {
        // Builtin-only tree ("resources not downloaded yet") distinguishes pending resources from missing patch.
        blueward::ui::AppView view;
        view.hasGame = true;
        view.gameVersion = L"1.0.2";
        view.resourceRevision = L"3075915";
        view.resourcesDownloaded = false;
        view.localState = blueward::LocalState::NeedsGameUpdate;
        view.canInstall = false;
        view.feedChecked = true;
        view.noPatch = true;
        view.launcherFound = true;
        const blueward::ui::UiModel model = blueward::ui::BuildMain(view);
        CHECK(model.badge == L"Ресурсы не скачаны");
        CHECK(model.status == blueward::msg::FromUtf8(blueward::msg::kResourcesPending));
        CHECK(Find(model, L"yostar") != nullptr);
        const blueward::ui::UiModel files = blueward::ui::BuildFiles(view);
        const blueward::ui::UiRow* pkg = FindRow(files, L"Пакет перевода");
        CHECK(pkg && pkg->value == L"Ресурсы ещё не скачаны");
    }
    {
        // Ready state with known download size offers `Установить перевод` primary CTA + size hint.
        blueward::ui::AppView view;
        view.hasGame = true;
        view.gameVersion = L"1.0.2";
        view.resourceRevision = L"35381908";
        view.feedChecked = true;
        view.patchAvailable = true;
        view.downloadSizeBytes = 190945280ull;
        view.localState = blueward::LocalState::Ready;
        view.canInstall = true;
        const blueward::ui::UiModel model = blueward::ui::BuildMain(view);
        CHECK(model.badge == L"Готово к установке");
        CHECK(model.lead.find(L"МБ") != std::wstring::npos);
        const blueward::ui::UiButton* install = Find(model, L"install");
        CHECK(install != nullptr && install->enabled && install->primary);
    }
    {
        // Running game / Yostar launcher raises process warning banner on Hero.
        blueward::ui::AppView view;
        view.hasGame = true;
        view.gameVersion = L"1.0.2";
        view.resourceRevision = L"35381908";
        view.localState = blueward::LocalState::Ready;
        view.gameRunning = true;
        const blueward::ui::UiModel model = blueward::ui::BuildMain(view);
        CHECK(model.isRunningWarning);
        CHECK(!model.notice.empty());
        const blueward::ui::Layout layout = blueward::ui::ComputeLayout(model, 940.0f, 660.0f);
        CHECK(layout.message.h > 0.0f);
        CheckWorkspaceBounds(layout, 940.0f, 660.0f);
    }
    {
        // Installed + previous version + update -> `Обновить перевод` primary CTA + Play/Restore/Previous secondary.
        blueward::ui::AppView view;
        view.hasGame = true;
        view.gameVersion = L"1.0.2";
        view.resourceRevision = L"35381908";
        view.localState = blueward::LocalState::Installed;
        view.canInstall = true;
        view.installed = true;
        view.installedVersion = L"2026.12.16-1";
        view.updateAvailable = true;
        view.latestPatch = L"2026.12.18-1";
        view.previousAvailable = true;
        const blueward::ui::UiModel model = blueward::ui::BuildMain(view);
        const blueward::ui::UiButton* install = Find(model, L"install");
        CHECK(install && install->primary && install->enabled && install->label == L"Обновить перевод");
        CHECK(Find(model, L"play") != nullptr);
        CHECK(Find(model, L"restore") != nullptr);
        CHECK(Find(model, L"previous") != nullptr);
        for (const float w : {760.0f, 940.0f, 1100.0f}) {
            const blueward::ui::Layout layout = blueward::ui::ComputeLayout(model, w, 660.0f);
            CheckWorkspaceBounds(layout, w, 660.0f);
        }
    }
    {
        // Operation view: 4-stage telemetry, 8px progress bar, speed/bytes metrics, locked sidebar navigation.
        blueward::ui::AppView view;
        view.hasGame = true;
        view.gameVersion = L"1.0.2";
        view.resourceRevision = L"35381908";
        view.job = blueward::ui::Job::Installing;
        view.progress = 0.42;
        view.stageIndex = 1;
        view.status = L"Скачиваем патч… 42 %";
        view.stageNote = L"Загрузка delta-архива v2";
        view.metricsLeft = L"76.4 МБ из 182.1 МБ";
        view.metricsRight = L"24.6 МБ/с · ~4 сек";
        const blueward::ui::UiModel model = blueward::ui::BuildMain(view);
        CHECK(model.showProgress);
        CHECK(model.showStages);
        CHECK(model.stageIndex == 1);
        CHECK(model.percent == L"42 %");
        CHECK(model.metricsLeft == L"76.4 МБ из 182.1 МБ");
        CHECK(model.metricsRight == L"24.6 МБ/с · ~4 сек");
        CHECK(Find(model, L"cancel") != nullptr);

        const blueward::ui::Layout layout = blueward::ui::ComputeLayout(model, 940.0f, 660.0f);
        CHECK(layout.progress.h == 8.0f);
        CHECK(layout.stageStrip.w > 200.0f);
        CHECK(layout.metricsRow.w > 200.0f);
        for (const auto& nav : layout.navButtons) CHECK(!nav.enabled);  // Navigation locked while busy.
        CheckWorkspaceBounds(layout, 940.0f, 660.0f);
    }
    {
        // Telemetry formatting helpers.
        CHECK(blueward::ui::FormatPercent(0.0) == L"0 %");
        CHECK(blueward::ui::FormatPercent(-1.0) == L"0 %");
        CHECK(blueward::ui::FormatPercent(0.4249) == L"42 %");
        CHECK(blueward::ui::FormatPercent(1.0) == L"100 %");
        CHECK(blueward::ui::FormatBytes(512) == L"512 Б");
        CHECK(blueward::ui::FormatBytes(2048) == L"2 КБ");
        CHECK(blueward::ui::FormatBytes(5ull * 1024 * 1024) == L"5.0 МБ");
        CHECK(blueward::ui::FormatSpeed(2.5 * 1024.0 * 1024.0) == L"2.5 МБ/с");
        CHECK(blueward::ui::FormatEta(45.0) == L"~45 сек");
        CHECK(blueward::ui::FormatEta(90.0) == L"~1 мин 30 сек");
    }
    {
        // Inline-action subpages (Files & Settings) across all supported window sizes.
        blueward::ui::AppView view;
        view.hasGame = true;
        view.gamePath = L"D:\\YostarGames\\AZUPRO_JP";
        view.gameVersion = L"1.0.2";
        view.resourceRevision = L"35381908";
        view.launcherVersion = L"0.2.0";
        view.telegram = L"https://t.me/nightwave_ru";
        view.launcherFound = true;
        view.targetCount = 64;
        view.repairTotal = 13;
        view.repairLocal = 4;
        view.repairRemote = 9;
        view.packageRevisions = {{L"default_package", L"35381908"}, {L"raw_base_package", L"35381908"}};

        const blueward::ui::UiModel files = blueward::ui::BuildFiles(view);
        CHECK(files.page == blueward::ui::Page::Files);
        CHECK(files.rows.size() == 6);
        CHECK(FindRow(files, L"Цели манифеста") != nullptr);
        CHECK(FindRow(files, L"Пакеты игры") != nullptr);
        CHECK(Find(files, L"check") != nullptr);
        CHECK(Find(files, L"repair") != nullptr);
        CHECK(Find(files, L"opengame") != nullptr);

        const blueward::ui::UiModel settings = blueward::ui::BuildSettings(view);
        CHECK(settings.page == blueward::ui::Page::Settings);
        CHECK(settings.rows.size() == 6);
        CHECK(FindRow(settings, L"Кэш оригиналов") != nullptr);
        CHECK(FindRow(settings, L"Telegram") != nullptr);
        CHECK(Find(settings, L"pick") != nullptr);
        CHECK(Find(settings, L"toggle") != nullptr);
        CHECK(Find(settings, L"toggles") != nullptr);
        CHECK(Find(settings, L"clear_cache") != nullptr);
        CHECK(Find(settings, L"openlog") != nullptr);
        CHECK(settings.footer == blueward::msg::FromUtf8(blueward::msg::kAbout));

        for (const float w : {760.0f, 940.0f, 1100.0f}) {
            CheckWorkspaceBounds(blueward::ui::ComputeLayout(files, w, 660.0f), w, 660.0f);
            CheckWorkspaceBounds(blueward::ui::ComputeLayout(settings, w, 660.0f), w, 660.0f);
        }
    }
    {
        // Escape, WindowTitle, and default geometry constants.
        using blueward::ui::EscapeIntent;
        using blueward::ui::Job;
        CHECK(blueward::ui::EscapeAction(blueward::ui::Page::Main, Job::None) == EscapeIntent::Close);
        CHECK(blueward::ui::EscapeAction(blueward::ui::Page::Files, Job::None) == EscapeIntent::Back);
        CHECK(blueward::ui::EscapeAction(blueward::ui::Page::Settings, Job::None) == EscapeIntent::Back);
        CHECK(blueward::ui::EscapeAction(blueward::ui::Page::Main, Job::Installing) == EscapeIntent::Cancel);
        CHECK(blueward::ui::EscapeAction(blueward::ui::Page::Main, Job::Restoring) == EscapeIntent::Ignore);
        static_assert(blueward::theme::kDefaultWidth == 940.0f);
        static_assert(blueward::theme::kDefaultHeight == 660.0f);
        static_assert(blueward::theme::kMinWidth == 760.0f);
        static_assert(blueward::theme::kMinHeight == 660.0f);
        static_assert(blueward::theme::kHeaderHeight == 44.0f);
        CHECK(blueward::theme::kSidebarWidth == 208.0f);
    }
}
