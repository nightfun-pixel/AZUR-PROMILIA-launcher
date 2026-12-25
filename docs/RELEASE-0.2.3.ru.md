[English](RELEASE-0.2.3.md) · [Русский](RELEASE-0.2.3.ru.md)

# BLUEWARD 0.2.3

В 0.2.3 добавлено обновление дельта-ресурсов игры напрямую через CDN без запуска Yostar, локальный кэш проверенных оригиналов с автоочисткой, проверка `feed-index.json` при уже доступном патче и исправление ошибки `E_BACKUP_CREATE` при обновлении поверх перевода прошлой ревизии.

> Статус: опубликован как `launcher-v0.2.3` 25.12.2026 и отмечен как Latest.

## Что изменилось

- `src/core/game_updater.h`, `src/core/game_updater.cpp`: подписанный `POST` на `https://version.azurpromilia.jp/version/client/v1_0/patch` (`client_sign = SHA-256(body + secret)`, пустые `account` и `mac`), разбор заголовка и хвостовой таблицы base-38 бандлов YooAsset для `default_package`, `raw_base_package`, `raw_nostreaming_package` и `raw_streaming_package`, распаковка gzip-манифестов, проверка MD5 и CRC32/размера, атомарная запись (манифест пакета пишется только после всех его бандлов). Если сменилась ревизия `static_package` или пришёл `pkgUrl`, лаунчер просит обновиться через Yostar.
- `src/core/gzip.h`, `src/core/gzip.cpp`: общий потоковый декодер RFC 1952 gzip на базе `miniz` для ремонта с CDN и обновления игры.
- `src/core/http.h`, `src/core/http.cpp`, `src/core/manifest.h`, `src/core/manifest.cpp`: добавлены `HttpClient::Post` / `WinHttpClient::Post` (TLS 1.2+, без cookies и редиректов) и строгие списки `IsAllowedOfficialApiUrl` и `IsAllowedGameCdnUrl`.
- `src/core/backup.h`, `src/core/backup.cpp`: записи `originals\index.json` теперь индексируются по `(revision, target)` (schema 1 сохранена); добавлены `PruneOriginalsCache` (по умолчанию 2 ревизии, лимит 2 GiB, папка `originals\prev\` не затрагивается), `GetOriginalsCacheStats` и `ClearOriginalsCache` (активная ревизия не удаляется).
- `src/core/installer.cpp`: `ApplyInstall` подхватывает проверенный оригинал из прошлых ревизий в `originals\index.json` или `install.json` вместо копирования переведённых байтов с диска (устраняет `E_BACKUP_CREATE` при обновлении поверх старого перевода без предварительного отката), а также вызывает `PruneOriginalsCache` после установки и отката.
- `src/core/feed.cpp`: `ProbeFeedIndex` вызывается и при `FeedStatus::Available`, чтобы `gameOutdated` и `latestAvailableRevision` заполнялись даже при установленном переводе старой ревизии.
- `src/ui/pages.h`, `src/ui/pages.cpp`, `src/app/app.h`, `src/app/app.cpp`, `src/app/window.cpp`: добавлена основная кнопка `update_game` при устаревшей ревизии и строка кэша оригиналов с кнопкой `clear_cache` в настройках.
- Версия `0.2.3`.

## Совместимость

- `0.2.2` обновляется до `0.2.3` сам из окна лаунчера.
- `0.2.0` и `0.2.1` по-прежнему падают на `E_SELFUPDATE_START`: нужно один раз скачать `BLUEWARD.exe` `0.2.3` вручную.
- Совместим с патчем перевода `36073714` (`2026.12.25-1`, 64 файла, 214 изображений).

## Ограничения

- Обновление через CDN работает только для дельта-ресурсов. Крупные обновления бинарного клиента (новый `AzurPromiliaJP.exe`, `GameAssembly.dll` или смена ревизии `static_package`) по-прежнему требуют официального лаунчера Yostar.
- Полный цикл обновления дельта-ресурсов проверен на синтетических loopback-серверах (`tests/test_game_updater.cpp`); на будущей живой ревизии CDN он ещё не запускался.

## Проверки

- `blueward_tests.exe`: 4 294 проверки, 0 ошибок.
- `blueward_legacy_tests.exe`: 51 проверка, 0 ошибок.
- `ctest --test-dir build --output-on-failure`: 2/2 пройдены (`core`, `legacy`).

## Артефакт

| Файл | Размер | SHA-256 |
| --- | ---: | --- |
| `BLUEWARD.exe` | 5,783,040 | `54c17cb01694a2c9cddcd015cee9c1480d4eee28d761941a562f3e78bc8d2f4a` |
