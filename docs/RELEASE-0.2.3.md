[English](RELEASE-0.2.3.md) · [Русский](RELEASE-0.2.3.ru.md)

# BLUEWARD 0.2.3

0.2.3 adds an in-launcher CDN delta updater for resource revisions, retains verified vanilla originals in a bounded local cache across restores and updates, fixes `feed-index.json` probing when a patch is already available, and fixes `E_BACKUP_CREATE` when upgrading over a translation from an earlier revision.

> Status: published as `launcher-v0.2.3` on 2026-12-25 and Latest.

## What changed

- `src/core/game_updater.h`, `src/core/game_updater.cpp`: signed `POST` to `https://version.azurpromilia.jp/version/client/v1_0/patch` (`client_sign = SHA-256(body + secret)`, empty `account` and `mac`), YooAsset manifest header and base-38 tail pack table parsing across `default_package`, `raw_base_package`, `raw_nostreaming_package` and `raw_streaming_package`, optional gzip manifest decoding, MD5 verification, CRC32/size pack verification, and atomic commit where each package's manifest is written only after all of its bundles succeed. If `static_package` changes revision or `pkgUrl` is set, the launcher stops and directs the user to update the client via Yostar.
- `src/core/gzip.h`, `src/core/gzip.cpp`: shared streaming RFC 1952 single-member gzip decoder backed by `miniz`, reused by both CDN repair and the game updater.
- `src/core/http.h`, `src/core/http.cpp`, `src/core/manifest.h`, `src/core/manifest.cpp`: added `HttpClient::Post` / `WinHttpClient::Post` (TLS 1.2+, cookies off, redirects disabled) and strict allowlists `IsAllowedOfficialApiUrl` and `IsAllowedGameCdnUrl`.
- `src/core/backup.h`, `src/core/backup.cpp`: keyed `originals\index.json` entries by `(revision, target)` (schema 1 compatible); added `PruneOriginalsCache` (default: 2 revisions, 2 GiB cap, never touches `originals\prev\`), `GetOriginalsCacheStats`, and `ClearOriginalsCache` (refuses to delete originals of the active installed revision).
- `src/core/installer.cpp`: `ApplyInstall` adopts verified vanilla originals from earlier revisions in `originals\index.json` or `install.json` instead of copying translated bytes from disk (fixing `E_BACKUP_CREATE` when upgrading from an older revision without restoring first), and calls `PruneOriginalsCache` after install and restore.
- `src/core/feed.cpp`: calls `ProbeFeedIndex` before returning `FeedStatus::Available` so `gameOutdated` and `latestAvailableRevision` are populated even when a translation is installed for an older revision.
- `src/ui/pages.h`, `src/ui/pages.cpp`, `src/app/app.h`, `src/app/app.cpp`, `src/app/window.cpp`: added the primary `update_game` action when a newer revision is detected and a Settings cache row with `clear_cache`.
- Version `0.2.3`.

## Compatibility

- `0.2.2` self-updates to `0.2.3` from the launcher window.
- `0.2.0` and `0.2.1` still hit `E_SELFUPDATE_START` and require one manual download of `BLUEWARD.exe` `0.2.3`.
- Works with translation patch `36073714` (`2026.12.25-1`, 64 files, 214 images).

## Limitations

- The CDN game updater covers resource delta updates only. Major client binary updates (new `AzurPromiliaJP.exe`, `GameAssembly.dll`, or changed `static_package` revision) still require the official Yostar launcher.
- End-to-end CDN delta game updating was verified against synthetic loopback servers (`tests/test_game_updater.cpp`); it has not yet been run against a future live upstream revision.

## Verification

- `blueward_tests.exe`: 4,294 checks, 0 failed.
- `blueward_legacy_tests.exe`: 51 checks, 0 failed.
- `ctest --test-dir build --output-on-failure`: 2/2 passed (`core`, `legacy`).

## Artifact

| File | Size | SHA-256 |
| --- | ---: | --- |
| `BLUEWARD.exe` | 5,783,040 | `54c17cb01694a2c9cddcd015cee9c1480d4eee28d761941a562f3e78bc8d2f4a` |
