#pragma once
// The single table of user-visible Russian messages and stable error codes (SPEC FR-7, FR-82).
// No other module invents a user-facing sentence; it asks for a code's text here.

#include <string>

namespace blueward::msg {

inline constexpr const char* kRestoreNone = "Оригинал уже возвращён.";
inline constexpr const char* kAlreadyInstalled = "Перевод уже установлен";
inline constexpr const char* kGameRunning = "Закройте игру: AzurPromiliaJP.exe уже запущен.";
inline constexpr const char* kLauncherRunning = "Закройте официальный лаунчер: AZUPRO_JP_Gamelauncher.exe уже запущен.";
inline constexpr const char* kAbout = "Неофициальный фанатский инструмент. Не связан с Yostar или Manjuu.";
inline constexpr const char* kGameInvalid = "В выбранной папке нет AzurPromiliaJP.exe и AzurPromiliaJP_Data\\StreamingAssets\\.res.";
inline constexpr const char* kIdleReady = "Готово к установке";
inline constexpr const char* kIdleNoGame = "Игра не найдена";
inline constexpr const char* kIdleInstalled = "Перевод установлен";
inline constexpr const char* kGameOutdatedTitle = "Обновите клиент игры";
inline constexpr const char* kRevisionUnknown = "Ревизия ресурсов не определена — запустите игру и пройдите загрузку на первом экране.";
inline constexpr const char* kNeedsGameUpdate = "Ревизия ресурсов не определена — пройдите загрузку на первом экране";
inline constexpr const char* kResourcesPending =
    "Ресурсы игры ещё не скачаны. Запустите игру один раз и дождитесь окончания загрузки на первом экране — файлы не изменены.";
inline constexpr const char* kDeltaNeedsFull =
    "На диске установлен предыдущий перевод — для обновления нужен полный архив. Повторите проверку обновлений.";
inline constexpr const char* kChecking = "Проверяем обновления…";
inline constexpr const char* kPreflight = "Проверяем файлы игры…";
inline constexpr const char* kDownloading = "Скачиваем патч…";
inline constexpr const char* kVerifyingArchive = "Проверяем архив…";
inline constexpr const char* kExtracting = "Распаковываем…";
inline constexpr const char* kVerifyingPayloads = "Проверяем файлы перевода…";
inline constexpr const char* kBackingUp = "Создаём резервные копии…";
inline constexpr const char* kApplying = "Устанавливаем перевод…";
inline constexpr const char* kCommitting = "Завершаем установку…";
inline constexpr const char* kDone = "Готово. Запустите игру.";
inline constexpr const char* kRollingBack = "Откатываем изменения…";
inline constexpr const char* kRolledBack = "Установка отменена. Все файлы игры восстановлены.";
inline constexpr const char* kRollbackFailed = "Откат выполнен не полностью…";
inline constexpr const char* kRestoring = "Возвращаем оригинальные файлы…";
inline constexpr const char* kRestoringPrevious = "Возвращаем предыдущую версию перевода…";
inline constexpr const char* kRestored = "Оригинальные файлы восстановлены.";
inline constexpr const char* kRestorePartial = "Восстановлены не все файлы…";
inline constexpr const char* kPreviousNone = "Предыдущая версия перевода не сохранена.";
inline constexpr const char* kPreviousUnusable = "Снимок предыдущей версии не подходит к установленному переводу. Файлы не изменены.";
inline constexpr const char* kSelfChecking = "Проверяем обновление BLUEWARD…";
inline constexpr const char* kSelfDownloading = "Скачиваем BLUEWARD…";
inline constexpr const char* kSelfVerifying = "Проверяем BLUEWARD…";
inline constexpr const char* kSelfHandoff = "Перезапускаем BLUEWARD…";
inline constexpr const char* kRepairing = "Скачиваем оригинал…";
inline constexpr const char* kRepairVerifying = "Проверяем оригинал…";
inline constexpr const char* kUnfinished = "Незавершённая установка";
inline constexpr const char* kUnknown = "неизвестна";
inline constexpr const char* kLauncherPatching = "Переводим официальный лаунчер…";
inline constexpr const char* kLauncherPatched = "Русский перевод лаунчера установлен. Запустите лаунчер заново.";
inline constexpr const char* kLauncherAlready = "Перевод лаунчера уже установлен.";
inline constexpr const char* kLauncherRestoring = "Возвращаем оригинальный лаунчер…";
inline constexpr const char* kLauncherRestored = "Оригинальный лаунчер восстановлен.";
inline constexpr const char* kLauncherRestoreNone = "Оригинальный лаунчер уже на месте.";
inline constexpr const char* kLauncherNotFound = "Официальный лаунчер не найден.";
inline constexpr const char* kLauncherUnsupported = "Эта версия официального лаунчера не поддерживается. Обновите BLUEWARD.";
inline constexpr const char* kLauncherForeign = "Файл лаунчера изменён другим инструментом. Верните оригинал и повторите.";
inline constexpr const char* kLauncherBroken = "Не удалось прочитать файл лаунчера: app.asar повреждён.";
inline constexpr const char* kLauncherNoOriginal = "Сохранённый оригинал лаунчера не найден — вернуть его можно только переустановкой лаунчера.";

inline std::wstring FromUtf8(const char* text) {
    if (!text) return {};
    std::wstring out;
    // ASCII and the Russian alphabet are enough for this table; the caller may use core/text.h
    // for anything else. This avoids a dependency cycle with the logging module.
    const unsigned char* bytes = reinterpret_cast<const unsigned char*>(text);
    std::size_t i = 0;
    while (bytes[i]) {
        unsigned cp = 0;
        int extra = 0;
        if (bytes[i] < 0x80) {
            cp = bytes[i];
        } else if ((bytes[i] & 0xE0) == 0xC0) {
            cp = bytes[i] & 0x1F;
            extra = 1;
        } else if ((bytes[i] & 0xF0) == 0xE0) {
            cp = bytes[i] & 0x0F;
            extra = 2;
        } else {
            cp = bytes[i] & 0x07;
            extra = 3;
        }
        ++i;
        for (int k = 0; k < extra && bytes[i]; ++k, ++i) cp = (cp << 6) | (bytes[i] & 0x3F);
        if (cp <= 0xFFFF) out.push_back(static_cast<wchar_t>(cp));
        else {
            cp -= 0x10000;
            out.push_back(static_cast<wchar_t>(0xD800 + (cp >> 10)));
            out.push_back(static_cast<wchar_t>(0xDC00 + (cp & 0x3FF)));
        }
    }
    return out;
}

inline std::wstring RevisionUpdate(const std::wstring& revision) {
    return L"Сначала обновите игру до " + revision +
           L" — запустите игру и пройдите загрузку на первом экране. Файлы не изменены.";
}
// installed_at is written as UTC ISO-8601. The success line shows the same moment in a form a
// person can read: 04.12.2026 13:45 UTC.
inline std::wstring HumanUtc(const std::wstring& iso) {
    if (iso.size() >= 16 && iso[4] == L'-' && iso[7] == L'-' && (iso[10] == L'T' || iso[10] == L' ')) {
        return iso.substr(8, 2) + L"." + iso.substr(5, 2) + L"." + iso.substr(0, 4) + L" " + iso.substr(11, 5) + L" UTC";
    }
    return iso;
}
inline std::wstring Installed(const std::wstring& version, const std::wstring& installedAt) {
    std::wstring text = L"Готово: перевод " + version + L" установлен";
    if (!installedAt.empty()) text += L" · " + HumanUtc(installedAt);
    return text;
}
// `resourcesPending`: the client has never downloaded resources, so the local revision is the
// installed base and there is nothing to match yet. That is a different instruction from "no patch
// for this revision".
inline std::wstring NoPatch(const std::wstring& revision, bool resourcesPending = false) {
    if (resourcesPending) return FromUtf8(kResourcesPending);
    return revision.empty() ? L"Патч для этой ревизии ещё не выпущен" : L"Патч для ревизии " + revision + L" ещё не выпущен";
}
inline std::wstring NoPatchRow(const std::wstring& revision, bool resourcesPending = false) {
    if (resourcesPending) return L"Ресурсы ещё не скачаны";
    return revision.empty() ? L"Патч не выпущен" : L"Патч не выпущен для " + revision;
}

inline std::wstring GateDetailMissing(const std::wstring& basename) { return L"Не найден файл: " + basename + L"."; }
inline std::wstring GateDetailMissingRepairable(const std::wstring& basename) {
    return L"Не найден файл: " + basename + L". Нажмите „Скачать оригинал“.";
}
// A target holds another translation's output (the installed version or the one it replaced), or
// bytes that match no identity at all. The launcher never overwrites either: the vanilla file has
// to come back first so the transaction starts from a known base.
inline std::wstring GateDetailPrevious(const std::wstring& basename) {
    return L"Сначала верните оригинал: " + basename + L" изменён другим переводом. Затем установите перевод заново.";
}
inline std::wstring GateDetailForeign(const std::wstring& basename) {
    return L"Файл " + basename + L" изменён неизвестным образом. Сначала верните оригинал, затем установите перевод заново.";
}
// The manifest carries the pristine bytes for this payload, so the launcher can do what the old
// sentence asked the user to do by hand: download the original.
inline std::wstring GateDetailRepairable(const std::wstring& basename) {
    return L"Файл " + basename + L" изменён неизвестным образом. Нажмите „Скачать оригинал“.";
}
inline std::wstring RepairNone(const std::wstring& basename) {
    return L"Для файла " + basename + L" нет записи восстановления в манифесте.";
}
inline std::wstring RepairUrl(const std::wstring& basename) {
    return L"Ссылка на оригинал файла " + basename + L" отклонена.";
}
inline std::wstring RepairDownload(const std::wstring& basename) {
    return L"Не удалось скачать оригинал файла " + basename + L".";
}
inline std::wstring RepairSize(const std::wstring& basename) {
    return L"Размер скачанного оригинала " + basename + L" не совпадает с манифестом.";
}
inline std::wstring RepairHash(const std::wstring& basename) {
    return L"SHA-256 скачанного оригинала " + basename + L" не совпадает с манифестом.";
}
inline std::wstring RepairWrite(const std::wstring& basename) {
    return L"Не удалось заменить файл " + basename + L" восстановленным оригиналом.";
}
inline std::wstring Repaired(const std::wstring& basename) { return L"Оригинал " + basename + L" восстановлен."; }
inline std::wstring RepairCancelled() { return L"Восстановление отменено."; }

inline std::wstring GateDetailBatchRepair(int total, int localCount, int remoteCount, std::uint64_t remoteBytes) {
    const std::uint64_t mb = (remoteBytes + (1024ull * 1024ull - 1)) / (1024ull * 1024ull);
    std::wstring s = L"Файлы игры изменены (";
    s += std::to_wstring(total) + L" шт.). ";
    if (localCount > 0 && remoteCount > 0) {
        s += L"Из локальных копий: " + std::to_wstring(localCount) + L", с сервера: " + std::to_wstring(remoteCount) +
             L" (~" + std::to_wstring(mb) + L" МБ).";
    } else if (remoteCount > 0) {
        s += L"С сервера будет скачано: " + std::to_wstring(remoteCount) + L" (~" + std::to_wstring(mb) + L" МБ).";
    } else {
        s += L"Все оригиналы найдены в локальных резервных копиях.";
    }
    return s;
}

inline std::wstring GateDetailPartialUnfixable(int unfixableCount, int fixableCount, const std::wstring& firstUnfixable) {
    std::wstring s = L"Не удалось автоматически восстановить " + std::to_wstring(unfixableCount) + L" файл(ов), начиная с " +
                     firstUnfixable + L".";
    if (fixableCount > 0) {
        s += L" Для остальных " + std::to_wstring(fixableCount) + L" оригиналы доступны.";
    }
    return s;
}

inline std::wstring RepairBatchPhase(int index, int total, const std::wstring& basename, bool fromLocal) {
    return (fromLocal ? L"Восстанавливаем из копии (" : L"Скачиваем оригинал (") + std::to_wstring(index) + L" из " +
           std::to_wstring(total) + L"): " + basename + L"…";
}

inline std::wstring BatchRepaired(int repairedCount, int localCount, int remoteCount) {
    std::wstring s = L"Восстановлено оригиналов: " + std::to_wstring(repairedCount);
    if (localCount > 0 || remoteCount > 0) {
        s += L" (локально: " + std::to_wstring(localCount) + L", с сервера: " + std::to_wstring(remoteCount) + L")";
    }
    return s + L".";
}

inline std::wstring PreviousSnapshotBroken(const std::wstring& basename) {
    return L"Снимок предыдущей версии повреждён: " + basename + L". Файлы не изменены.";
}
inline std::wstring PreviousTargetChanged(const std::wstring& basename) {
    return L"Файлы перевода изменились после установки: " + basename + L". Файлы не изменены.";
}
inline std::wstring PreviousWriteFailed(const std::wstring& basename) {
    return L"Не удалось вернуть предыдущую версию: " + basename + L".";
}
inline std::wstring PreviousRestored(const std::wstring& version) { return L"Восстановлен перевод " + version + L"."; }

inline std::wstring GameVersion(const std::wstring& manifestVersion, const std::wstring& localVersion) {
    return L"Патч рассчитан на игру " + manifestVersion + L", установлена версия " + localVersion + L". Обновите игру. Файлы не изменены.";
}

}  // namespace blueward::msg
