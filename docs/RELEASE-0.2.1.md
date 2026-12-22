[English](RELEASE-0.2.1.md) · [Русский](RELEASE-0.2.1.ru.md)

# BLUEWARD 0.2.1

0.2.1 restores missing and damaged game files from the official CDNs instead of from a `repair-<revision>` release in this repository, and carries the 35620693 translation (`patch-35620693`).

> Status: published as `launcher-v0.2.1` on 2026-12-22 and Latest until `launcher-v0.2.2`. **Self-update from 0.2.0 fails with `E_SELFUPDATE_START` (Windows 123); fixed in 0.2.2.** See `RELEASE-0.2.2.md`.

## What changed

- `src/core/installer.cpp`: repair downloads each original from the game CDN (56 files) or the Yostar package CDN (8 files), decodes a gzip manifest, and checks size and SHA-256 before the file replaces the target. A truncated download, a corrupt gzip stream and an oversize body each stop the repair before the write.
- `src/core/manifest.cpp`, `src/core/feed.cpp`: a schema 2 document that names launcher 0.2.1 or newer gets no implicit `repair-<revision>` GitHub URLs; older launcher blocks keep them.
- `src/core/http.cpp`, `src/core/manifest.cpp`: `IsAllowedCdnRepairUrl` admits only HTTPS URLs on `pjs-static.azurpromilia.jp` and `launcher-pkg-azupro-jp.yo-star.com` with fixed path grammars; no query, fragment, userinfo or alternate port.
- `tests/test_cdn_repair.cpp`: new, covers the CDN routes, the gzip manifest and the three failure modes above.

## Compatibility

64 payloads in schema 2; installed by 0.1.11 and newer. 0.1.9 and 0.1.10 keep the r14 patch and update themselves to a newer launcher first.

## Test result

- `build\blueward_tests.exe`: 4137 checks, 0 failed.
- `build\blueward_legacy_tests.exe`: 51 checks, 0 failed.
- Installation and rollback were run on a copy of the client. In-game rendering of 35620693 was not checked.

## Artifact

| File | Size | SHA-256 |
| --- | ---: | --- |
| `BLUEWARD.exe` | 5,662,720 | `0c0996feee1223052e91f255b78731f8e38c2adb073c83977fa6d2d2676b5c6c` |
