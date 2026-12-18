[English](RELEASE-0.2.0.md) · [Русский](RELEASE-0.2.0.ru.md)

# BLUEWARD 0.2.0

0.2.0 is the UI and reliability release for `patch-35381908`: full-bleed charcoal/cobalt shell matching `blueward.tech`, 600-payload schema-2 support, one-click batch repair of locally modified files, 4-stage transfer telemetry with download speed and ETA, live process detection, and `feed-index.json` detection for outdated game clients.

> Status: built and verified locally; release publication follows.

## What changed

- **Schema 2 capacity & signature updates**: `src/core/manifest.h` / `manifest.cpp` raise the schema-2 target limit to 600 entries (`kMaxPatchFilesSchema2`) with full per-entry zstd delta/fallback support (64 targets active in `patch-35381908`).
- **One-click batch repair (`RepairBatch`)**: when Gate B hits modified targets (`E_VERSION_BEFORE_REPAIRABLE`), `Восстановить и установить` repairs every locally cached `.apbak` original and downloads remaining pristine assets in a single monotonic pass with cumulative byte progress and throttled SHA-256 verification.
- **Outdated client guidance (`feed-index.json`)**: when a client revision has no manifest (`NoPatch`), `src/core/feed.cpp` checks `feed-index.json` next to `manifest.json` (`latest_revision`) numerically. If `localRevision < latest_revision` (e.g. `35107087` vs `35381908`), the Hero screen shows `Обновите игру через Yostar` and offers `Открыть Yostar` instead of suggesting no translation exists.
- **Full-bleed 0.2.0 shell (`src/ui/pages.cpp`, `renderer.cpp`, `theme.h`)**: persistent sidebar (`Главная`, `Патчи и файлы`, `Настройки`) and community links (`Telegram`, `Discord`, `GitHub` via fixed `IsAllowedExternalUrl`), Hero stage over clipped background video, dedicated 4-stage `Operation` panel (`Проверка`, `Загрузка`, `Распаковка`, `Установка`) with throughput (`MB/s` EMA) and ETA, and hairline inline-action subpages (`--shoot-page operation` supported).
- **UX polish**: live 1.5 s polling of `AzurPromiliaJP.exe` and `AZUPRO_JP_Gamelauncher.exe` with an inline warning banner, navigation lock during active jobs, automatic feed refresh when changing the game folder, and clipboard copy feedback (`Скопировано в буфер обмена`).

## Compatibility

- Published `manifest-35381908-v2.json` preserves clean schema-2 keys (`version, game_version, resource_revision, mode, url, sha256, size, fallback, files`) with no explicit `patch.repair` array; `0.1.15` and `0.2.0` synthesize repair URLs against `repair-35381908/` locally via `AddImplicitRepair`.
- Carried-forward manifests (`manifest.json`, `manifest-3330236*.json`, `manifest-3386147-v2.json`, `manifest-3421686-v2.json`) remain compatible so users on `0.1.15` and older self-update cleanly to `0.2.0`.

## Test result

- `build\blueward_tests.exe`: **3624 checks, 0 failed**.
- `build\blueward_legacy_tests.exe`: **51 checks, 0 failed**.
- `ctest --test-dir build --output-on-failure`: **2/2 passed**.
- Offscreen Direct2D screenshots verified (`main.png`, `files.png`, `settings.png`, `operation.png`).

## Artifact

| File | Size | SHA-256 |
| --- | ---: | --- |
| `dist\BLUEWARD.exe` | 5,632,512 | `5B8C6D8FFE6C58E5AF96762A495FAFE46558AD06A115CB148EA70DC51D7329CB` |

The PE timestamp is not reproducible; the published hash matches this artifact and `launcher-v0.2.0`.
