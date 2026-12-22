[English](README.md) · [Русский](README.ru.md)

# BLUEWARD

BLUEWARD is a Win32 + Direct2D launcher and patcher for the Japanese PC client of **Azur Promilia 1.0.2**. It replaces 5 to 600 resource files inside the game (5 to 16 in the schema 1 compatibility document, 64 in the current 35620693 release) with a Russian translation archive published in this repository's releases, puts the original files back on demand, and can return to the translation version it replaced. A second button translates the official Yostar launcher itself. It is an unofficial fan tool, not affiliated with Yostar or Manjuu. It uses no account, sends no telemetry, and does not interact with the anti-cheat.

Product version `0.2.2`; target game `1.0.2`. The resource revision is detected from the installed game, not compiled in: the launcher reads builtin and delta manifests and uses the highest revision it finds.

For JP 1.0.2 the launcher checks local copies first. It can restore missing and damaged resources from the official game CDN and Yostar's package CDN. It decodes gzip manifests and verifies each original against the expected size and SHA-256 before replacing the file. Close the game and exit Yostar, including its tray icon, before repair. Older releases can still provide explicit repair URLs.

## How it works

The launcher is one x64 GUI executable, `BLUEWARD.exe`, built as C++20/Win32 with the static MSVC runtime. The shell is Direct3D 11 + Direct2D 1.1 + DirectWrite. Official release builds embed an H.264 MP4 (`RT_RCDATA` 101, 4,128,422 bytes) played through Media Foundation, with no audio stream selected. The clip is official promotional media and is **not stored in this repository**; a source-only build omits it and keeps the gradient background. The video pauses when the window is minimized or loses foreground and resumes when active.

The update feed is a schema-1 manifest at the canonical release URL. It names the launcher executable, one patch ZIP, and 5 to 16 payloads in schema 1 or up to 600 in schema 2 with two identities each: the file that must already be at the target (`before_size`, `before_sha256`) and the file that replaces it (`size`, `sha256`). Nothing is written to the game until both identities and the local resource revision have been checked. If the latest manifest's `patch.resource_revision` differs from the local revision, the launcher fetches `manifest-<localRevision>-v2.json` first and then `manifest-<localRevision>.json` beside it before concluding that no patch exists. When neither per-revision file exists, 0.2.0 also probes `feed-index.json` next to `manifest.json` (`latest_revision`) to distinguish an outdated client (`localRevision < latest_revision`, prompting an official Yostar update via `Открыть Yostar`) from a newer client revision awaiting a patch. A 404 or 410 on either per-revision file falls through to the next one, and two misses are the normal no-patch state; only transport, TLS and 5xx failures are network errors. The launcher block is parsed and offered independently, so a compatibility manifest may keep an older patch while shipping a newer client.

A delta release adds a schema-2 `manifest-<rev>-v2.json`: its patch block names a delta archive built with `zstd --patch-from` and a `fallback` full archive, and each payload may carry a `delta` block. Only 0.1.10 and newer request it; the schema-1 documents are unchanged, so 0.1.9 keeps working. See [Delta updates](#delta-updates).

The publication convention is one Latest release with:

| Asset | Meaning |
| --- | --- |
| `manifest.json` | the current default manifest; its patch block is the newest patch that existing clients can parse |
| `manifest-<rev>.json` | the schema-1 patch manifest for exactly resource revision `<rev>`; uploaded to the same Latest release |
| `manifest-<rev>-v2.json` | the schema-2 delta manifest for `<rev>`, when a delta release exists; requested first by 0.1.10+ |
| `feed-index.json` | optional index naming the newest `latest_revision`; read on `NoPatch` by 0.2.0+ to flag outdated clients |
| `BLUEWARD.exe` | the current launcher |
| `patch-<rev>` tag | the patch archives for `<rev>`: `patch-<rev>.zip` and, for a delta release, `patch-<rev>-delta.zip` |

A revision that has neither `manifest-<rev>-v2.json` nor `manifest-<rev>.json` is a normal no-patch state: the launcher says `Патч для ревизии <rev> ещё не выпущен`, disables install, and writes nothing.

All user-visible strings are Russian and come from `src/core/messages.h`; error codes are stable and deterministic.

## Build

Toolchain used and verified: MSVC 19.44 (Visual Studio 2022 Build Tools), CMake 4.4, Ninja 1.13, Windows SDK 10.0.26100.

```bat
.\build.cmd
```

`build.cmd` runs `vswhere`, `vcvars64.bat`, configures CMake/Ninja in `Release` with the static CRT, builds `--clean-first`, runs `build\blueward_tests.exe`, and copies the result to `dist\BLUEWARD.exe`. A bare `cmake --build` outside a `vcvars64` shell fails to find the Windows headers; use the script. The background clip is not in the source tree: `build.cmd` detects its absence and builds the gradient-only variant. To reproduce the official artifact, place the clip at `res/bg/bg-720.mp4` (SHA-256 `3C57F682…C7015B`, 4,128,422 bytes) before building.

The build is warning-free with `/W4 /permissive- /utf-8`. The executable has no `VCRUNTIME140.dll`, `MSVCP140.dll` or `d3dcompiler_*.dll` dependency. Local 0.2.0 build with the clip: 5,632,512 bytes; a source-only build without the clip is smaller and has a different hash. The release build is clean and its PE timestamp is not reproducible, so the published hash is the one recorded in the release note.

## Run

```text
dist\BLUEWARD.exe
```

On first start the launcher reads `%LOCALAPPDATA%\BLUEWARD\config.json`, auto-detects the game under the standard Yostar folders, and shows the game folder, client version and resource revision. If detection fails, the folder picker accepts the game root or its parent.

`--shoot <path>` renders the window for three seconds, writes a PNG, and exits. It is a development check; it does not install anything. `--launcher-patch` and `--launcher-restore` apply or undo the official-launcher translation without opening the window and record the result in `launcher.log`; they are development checks for the same core calls the button makes.

Every action writes its phase into a status panel between the card rows and the buttons: checking files, downloading with a percentage, verifying, extracting, installing, restoring, or checking the BLUEWARD update. While a job runs, the action grid is replaced by one `Отмена`, enabled only where cancellation is honoured (install and self-update). A failure keeps the complete wrapped error in that panel; `Показать полностью` opens the full text, `Скопировать ошибку` and Ctrl+C copy the code, text and log path, and `Повторить` re-runs the exact action that failed. A successful install reports the version and time, and `Играть` returns as the primary action. Enter activates the focused button; Esc cancels an install or self-update where safe. The minimum window is 760x660 DIP, which keeps the panel clear of the grid at 100 %, 125 % and 150 % DPI.

### Configuration

`%LOCALAPPDATA%\BLUEWARD\config.json`, schema 1, written atomically. Unknown keys are preserved. A damaged file is renamed to `config.bad-<timestamp>.json` and defaults are used.

| Key | Meaning | Default |
| --- | --- | --- |
| `schema` | must be `1` | `1` |
| `game_path` | game root | auto-detected |
| `language` | UI language | `"ru"` |
| `telegram_url` | `https://t.me/<name>` or `https://telegram.me/<name>`, 1–64 `[A-Za-z0-9_]` | `"REPLACE_ME"` (link disabled) |
| `feed_url` | latest manifest URL: empty for GitHub latest, or a loopback test feed ending in `/manifest.json` | `""` |
| `video` | play the embedded background | `true` |
| `check_updates` | check the feed at startup | `true` |
| `window` | `x`, `y`, `w`, `h`, `maximized` | 900×660 |

### Log

`%LOCALAPPDATA%\BLUEWARD\logs\launcher.log`, UTF-8, one line per event, UTC ISO-8601 with milliseconds. Rotation happens before a write that would exceed 4,194,304 bytes: `launcher.log` → `launcher.1.log`, two files maximum. Query strings and `%USERPROFILE%` are removed/shortened. A write failure disables file logging for the session without failing the job.

## Patch targets

The targets are read only from `patch.files[]` in the fetched manifest: `target`, `before_size`, `before_sha256`, `size`, and `sha256`. There is no compiled target table or baseline; a new resource revision needs a new manifest, not a new launcher. The parser accepts 5 to 16 entries in schema 1 and 5 to 64 in schema 2. A source must match `[A-Za-z0-9][A-Za-z0-9._-]{0,63}` and be unique (case-insensitively); targets must be unique, use safe relative paths under `AzurPromiliaJP_Data/`, and keep unique basenames; sizes and hashes must be in range. Resolution tries each exact target path first. Only if it is absent, the launcher searches Res root A (`AzurPromiliaJP_Data\.res`) then Res root B (`AzurPromiliaJP_Data\StreamingAssets\.res`) for a regular file with the same basename; exactly one match across both roots is required. Reparse points, `.apbak` files, depth beyond 8, more than 200,000 entries and more than 15 seconds abort the resolution. The journal records whether the exact path or which root was used.

## Delta updates

A schema-2 manifest (`manifest-<rev>-v2.json`) is exactly:

| Level | Keys |
| --- | --- |
| document | `schema` = `2`, `launcher`, `patch` |
| `launcher` | `version`, `url`, `sha256`, `size` |
| `patch` | `version`, `game_version`, `resource_revision`, `mode` = `"delta"`, `url`, `sha256`, `size`, `fallback`, `files` |
| `fallback` | `url`, `sha256`, `size` |
| `files[]` | `source`, `target`, `before_sha256`, `before_size`, `sha256`, `size`, optional `delta` |
| `delta` | `codec` = `"zstd-patch"`, `frame` = `1`, `sha256`, `size` |

`patch.url` is `releases/download/patch-<rev>/patch-<rev>-delta.zip`; `fallback.url` is the full `patch-<rev>.zip` from the same tag. The archive holds one root-level entry per `source`: a zstd frame built with `zstd --patch-from=<vanilla file>` when the entry has a `delta` block, or the complete payload when it does not. `delta.sha256`/`delta.size` identify the extracted frame, `sha256`/`size` identify the patched target. `schema` 1 keeps exactly seven patch keys and six file keys, so 0.1.9 never sees a key it rejects.

Flow: Gate B checks every target against `before_*` before anything is downloaded. The archive is then downloaded, verified by size and SHA-256, and each entry is extracted and checked (CRC, then `delta.sha256`/`delta.size`). At commit time the base on disk is read and re-hashed, the frame is decoded into `<target>.blueward-new` with the base as its dictionary, and the result must match `size`/`sha256` before the existing `ReplaceFileW` transaction, journal and rollback take over. The decoder is the vendored single-file zstd 1.5.7, decoder-only; a frame that asks for more than a 256 MiB window is refused (zstd sizes the `--patch-from` window from the target, so the 130 MiB `vstring.bytes` frame needs 256 MiB). Output is streamed, never held whole in memory.

A managed re-install holds the previous translation's output at the target, not the vanilla file a delta was built against. The launcher detects that through `install.json` at the gate and selects `patch.fallback` before the download, so the same five to sixteen files are installed whole. If the base changes after the archive was chosen, the job stops with `E_DELTA_BASE` and writes nothing. Delta errors are typed: `E_DELTA_CODEC` (unknown codec or frame version in the manifest), `E_DELTA_SIZE`, `E_DELTA_HASH`, `E_DELTA_BASE`, `E_DELTA_APPLY` (decoder or frame failure) and `E_DELTA_OUTPUT` (result size or SHA-256).

## Version gate

The local revision is the highest numeric revision found in either place:

| Source | Path |
| --- | --- |
| builtin marker | `AzurPromiliaJP_Data\StreamingAssets\.res\<pkg>\0release_<pkg>_<rev>.version` |
| manifest | `<root>\<pkg>\0release_<pkg>_<rev>.bytes`, where `<root>` is `AzurPromiliaJP_Data\StreamingAssets\.res` or `AzurPromiliaJP_Data\.res` |

Both trees are scanned, every package in them, and the highest valid revision wins regardless of which package or tree carries it. A package may hold several manifests (the game keeps the superseded one for a while) and may exist in one tree only. Every candidate must agree with its file name and with the package and revision strings in the YooAsset header inside the `.bytes`; the manifest body is not parsed. A `.hash` sibling is verified when present and tolerated when missing, since the header already repeats both numbers. A candidate that fails is skipped with a log line, unless the revision its name claims could outrank the winner: then the result is invalid rather than silently older. A builtin `3075915` plus a delta `3283940` therefore reports `3283940` from the delta, and a revision reported by both roots goes to the builtin file. `AzurPromiliaJP_Data\.res` is optional. The game folder is still valid when it contains `AzurPromiliaJP.exe` and `AzurPromiliaJP_Data\StreamingAssets\.res`.

When the delta tree carries no manifest at all, the client has never finished downloading resources: the launcher says so and asks for one game launch, instead of claiming that no patch exists for the builtin revision. If the local revision has no manifest, the launcher otherwise shows `Патч для ревизии <rev> ещё не выпущен`, disables install, and writes nothing; self-update remains available because the launcher block is independent of the patch block. If a manifest exists, Gate B classifies every resolved target in manifest order. A target at this patch's exact `size`/`sha256` is `after`: it is skipped, no backup is made and no byte is written. A target at `before_*` is `before`: it is written. A target matching the installed translation with a usable original in the state folder takes the managed update path. A target matching the installed or `previous` translation without a usable original stops the job with `Сначала верните оригинал: <basename> изменён другим переводом. Затем установите перевод заново.`; bytes matching no identity stop it with `Файл <basename> изменён неизвестным образом. Сначала верните оригинал, затем установите перевод заново.` A missing target keeps the revision line and `Не найден файл: <basename>.`. All targets `after` → `Перевод уже установлен` with no write, even when `install.json` is absent; a mix writes only the `before` targets, and the `after` ones are recorded in the journal as `already_installed` so a rollback leaves them alone. Unknown hashes are never overwritten.

## Install transaction

1. Refuse if `AzurPromiliaJP.exe` or `AZUPRO_JP_Gamelauncher.exe` runs.
2. Download the selected archive — `patch.url`, or `patch.fallback` when the base is not the vanilla file — to `%LOCALAPPDATA%\BLUEWARD\downloads\patch-<revision>-<sha12>.part`, resuming with `Range`; verify size and SHA-256; rename to `.zip`.
3. Open the ZIP (1–16 entries, store/deflate only, no ZIP64, encryption, directories or symlinks, ASCII root names) and extract only the allowlisted source names into `%LOCALAPPDATA%\BLUEWARD\staging\<revision>-<version>-<sha12>\`. An extra validated entry is ignored.
4. Verify each payload's size, SHA-256 and CRC; a delta entry is verified against `delta.size`/`delta.sha256` instead of the target identity.
5. Re-check the process gate and Gate B against the current files.
6. If the disk holds a different translation version that still matches `install.json`, copy its files to `%LOCALAPPDATA%\BLUEWARD\originals\prev\<version>\<basename>` and keep the identity as `previous`. Then copy each target once to `%LOCALAPPDATA%\BLUEWARD\originals\<revision>\<basename>.apbak` and record it in `originals\index.json`; an existing original is reused only when it matches `before_*`. The vanilla set is never duplicated into the snapshot. Nothing is written inside the game folder.
7. Write `%LOCALAPPDATA%\BLUEWARD\backups\<YYYYMMDD-HHMMSS>\journal.json` before the first commit; each entry carries `backup_rel`.
8. Replace each target through `<target>.blueward-new`, flush, hash, `ReplaceFileW` (or `MoveFileExW` fallback), verify the target, restore attributes. A delta entry decodes the frame into `<target>.blueward-new` from the re-hashed base instead of copying a staged payload.
9. On success write schema-2 `%LOCALAPPDATA%\BLUEWARD\install.json` with `originals_root`, one `backup_rel` per entry and the `previous` block, mark the journal `committed`, delete the journal, staging and archive, keep every original, and rotate the snapshot folders.

Any failure after the first commit rolls back every changed target in reverse order from its original, verifies `before_sha256`, restores attributes, removes the originals created by that attempt, prunes their index entries and deletes the journal. If rollback cannot restore a file, the journal is kept with status `rollback_failed` and the UI offers `Завершить откат`.

A second install of the same patch is a no-op with `Перевод уже установлен`.

Gate B classifies every target before the first write. A target that already carries this patch's `size`/`sha256` is skipped: no error, no backup, no write. When every target is in that state, the result is `Перевод уже установлен` even if `install.json` is missing or its originals were cleared. A mix of patched and pristine targets repairs only the pristine ones. A target that matches the installed translation (with its vanilla original still in the state folder) takes the managed update path; a target that matches a translation recorded in `install.json` but has no usable original, or bytes that match no identity at all, stops the job with a sentence naming the file and asking for `Вернуть оригинал`. Unknown hashes are never overwritten.

## Restore

`Вернуть оригинал` reads `install.json`; it refuses another game root, a running game, or a corrupt state. For each entry it first compares the target with `before_sha256`; a match needs no write. Otherwise it tries `originals\<revision>\<basename>.apbak` first, then a legacy sibling `<target>.apbak`, verifying size and SHA-256 before the atomic copy. A valid sibling is copied into the state folder and recorded as `migrated-sibling`. Originals are kept. All entries restored → `install.json` is deleted and the result is `Оригинальные файлы восстановлены.`. Partial failure → failed entries stay in `install.json`, result `E_RESTORE_PARTIAL` (or `E_RESTORE_NO_ORIGINAL` when only lost originals remain), and a retry handles exactly those entries. A second restore with no state is an informational `E_RESTORE_NONE` no-op.

On the first start, legacy sibling `.apbak` files named by `install.json` are copied into the state folder and indexed; the sibling is never deleted, and the game folder is not written.

## Previous version

Installing a different patch version over an existing translation keeps the version it replaces. Before the journal and before the first game write, its files are copied to `%LOCALAPPDATA%\BLUEWARD\originals\prev\<patch_version>\<basename>` and verified against the identity `install.json` already recorded; the vanilla `originals\<revision>\<basename>.apbak` set is not touched or duplicated. The snapshot is kept only when the whole tree matches the recorded install; otherwise the older snapshot, if any, is carried forward and the install still runs.

`install.json` then carries:

| Key | Meaning |
| --- | --- |
| `version` | patch version that was on disk before this install |
| `revision` | its resource revision |
| `snapshot_dir` | `prev\<version>`, relative to `originals\` |
| `files[]` | `target`, `size`, `sha256` and `attributes` of every snapshot file |

`Вернуть предыдущую версию` appears in the idle card only while that block exists, its revision and target list still match the installed state, and every snapshot file is present at its recorded size; an error card keeps `Повторить`, which re-runs the failed action instead. The action re-hashes every snapshot file and every current target before the first write, copies the version being left into its own snapshot, journals the swap exactly like an install (same `<target>.blueward-new`, `ReplaceFileW`, attribute restore and reverse-order rollback), and reports a typed code without writing when a file does not match (`E_PREVIOUS_SNAPSHOT`, `E_PREVIOUS_TARGET`) or the game is running (`E_GAME_RUNNING`). On success it records the restored version and the left version as the new `previous`, so the action can be undone; restoring vanilla still goes through `Вернуть оригинал` and the untouched originals set.

At most two snapshot folders stay on disk, in patch install order: the version just replaced and the version replaced before it. Each is a full copy of the payload set, so for the current five payloads one snapshot costs about 234 MB and two cost about 468 MB on the state drive, plus the 234 MB vanilla set; a successful rollback leaves one snapshot, because the restored version's own folder is deleted and the left version becomes `previous`.

## Official launcher

The main page has a `Лаунчер Yostar` row and one button: `Перевести лаунчер` when the launcher is in Japanese, `Вернуть лаунчер` when BLUEWARD's own patch is installed. The official launcher is found next to the game, under `%ProgramFiles%\YostarGames`, or under `YostarGames`, `Games\YostarGames` or the drive root on every fixed drive; the folder must contain `AZUPRO_JP_Gamelauncher.exe` and `resources\app.asar`.

Patching is in-process and needs no Node.js. `src/core/asar.cpp` parses the archive header, lists every entry, extracts the files that change, and writes a new archive with recomputed offsets; replaced entries lose their `integrity` block, which this launcher does not validate. The translation itself is a pack embedded as `RT_RCDATA` 110-112 and generated from the launcher-ru sources by `launcher-ru/tools/build-pack.js`:

| Part | What is rewritten |
| --- | --- |
| `ja` message block | 104 vue-i18n messages, each source string compared with the pack first |
| Locale | `const locale = "ja";` in the renderer and main bundles |
| Tray | show/exit labels and the tooltip |
| Pages | `<title>アズールプロミリア</title>` → `<title>Azur Promilia</title>` |
| Main screen | site-button CSS overlay and both start-button PNGs |
| News | server tab labels and published headlines through an appended lookup |

A single mismatching message stops the job with `E_LAUNCHER_VERSION` before anything is written, so a launcher build the pack does not describe is never half-translated. Unknown news headlines pass through unchanged, so a new announcement stays Japanese until the pack is rebuilt.

The untouched archive is copied to `%LOCALAPPDATA%\BLUEWARD\launcher\originals\app.asar` before the first write and described by `launcher\state.json`. `Вернуть лаунчер` verifies that copy's SHA-256 and swaps it in atomically. A launcher translated earlier by the Node patcher is adopted from `<resources>\app.asar.bak`, which that patcher keeps as the original.

The official launcher requires administrator rights. BLUEWARD does not elevate and refuses to write while `AZUPRO_JP_Gamelauncher.exe` runs; close it from the tray first.

## Self-update

Self-update is in-process; there is no helper executable. The new `BLUEWARD.exe` is downloaded from the canonical latest URL, verified against `launcher.size`/`launcher.sha256`, and its `RT_MANIFEST` is read as data to compare `requestedExecutionLevel` with the current elevation. The file is copied to `BLUEWARD.exe.new`, verified, the running image is renamed to `BLUEWARD.exe.old`, `.new` is moved into place, the single-instance mutex is released, the new image starts with the original command line, and the old process exits. A failure after the rename restores `.old`, deletes `.new`, reacquires the mutex and keeps the launcher running with a stable `E_SELFUPDATE_*` code. The next start deletes `.old` and `.new` with three 200 ms retries. 0.1.1 and older cannot follow GitHub's `release-assets.githubusercontent.com` redirect, so their self-update fails; those users must download 0.1.15 manually once. From 0.1.2 onward self-update works through that host.

## Network

Initial requests are only the canonical `https://github.com/nightfun-pixel/ap-launcher/...` release URLs: the latest manifest, `manifest-<revision>-v2.json`, `manifest-<revision>.json`, `BLUEWARD.exe`, and the tagged `patch-<revision>.zip` or `patch-<revision>-delta.zip`. Redirects are followed at most five times and only to `github.com`, `objects.githubusercontent.com` or `release-assets.githubusercontent.com`, HTTPS, port 443, no userinfo, no fragment; a signed query is allowed only on a redirect target. Hosts are matched exactly, so `release-assets.githubusercontent.com.evil` is refused. A loop is detected by the visited URL set. TLS certificate and host-name validation stay enabled; TLS 1.2 or newer is required. The client sends `GET`, `User-Agent: BLUEWARD/0.1.15 (Windows NT 10.0; Win64; x64)`, `Accept-Encoding: identity`, no cookies, no authorization, no referer. The manifest cap is 262,144 bytes; the archive cap is 2,147,483,648 bytes; the ZIP reader accepts 1 to 64 entries; one payload cap is 1,073,741,824 bytes. Network errors and 5xx are retried up to three times with 1/2/4 s backoff; 404 and 410 are not retried. The implementation never calls the GitHub API host.

## Tests

```powershell
build.cmd
& "C:\Program Files\CMake\bin\ctest.exe" --test-dir build --output-on-failure
```

Current result: **3624 checks, 0 failed** (`core`) plus **51 checks, 0 failed** (`legacy`). The suite runs headless, uses only `%TEMP%\blueward-tests-<pid>-<n>`, a loopback HTTP server and a synthetic `AZUPRO_JP` tree; it never opens or writes the real installed game. It covers:

| Area | Checks |
| --- | --- |
| JSON, SHA-256, manifest schema/limits/URLs/hashes/sizes, exact gate messages | `tests/test_json.cpp`, `test_sha256.cpp`, `test_manifest.cpp` |
| Optional `patch.repair` in schema 1/2, four exact keys per entry, source identity and before hash/size, `.r`/`.bytes`/`.assets` URLs, `E_MANIFEST_REPAIR` | `tests/test_manifest_consistency.cpp` |
| HTTP allowlist, redirect refusal, loopback 200/302/404/truncated body | `tests/test_http.cpp` |
| Resumable `.part`, 206/200/416, hash mismatch deletion, cancel, retry | `tests/test_download.cpp` |
| Delta round trip against a committed zstd frame, base/hash/size failures, truncated and padded frames, 256 MiB window limit | `tests/test_delta.cpp` |
| ZIP store/deflate, 5/6/7/4/0 entries, traversal, Unicode, directory, symlink, encryption, CRC, ZIP64, truncation, duplicates | `tests/test_zip.cpp` |
| Target resolution, fallback, ambiguity, revision gate, before gate, already-installed and mixed repair, managed reinstall, install/rollback/restore, partial restore, delta install and fallback | `tests/test_installer.cpp` |
| Unknown-file repair: `E_VERSION_BEFORE_REPAIRABLE`, pristine `.apbak` identity, download/size/hash/write codes, cancel, locked target, repair-then-install | `tests/test_repair.cpp` |
| Previous-version snapshot over a managed install, restore round-trip and undo, rotation with three versions, short and same-size corrupted snapshots, running refusal, mid-swap rollback | `tests/test_installer.cpp` |
| Game detection, normalized paths, version detection, builtin/delta revision detection, process probes | `tests/test_gamepath.cpp` |
| Latest/fallback manifest selection, v2-first delta selection, 404 latest and 404 fallback no-patch states, 5xx error, independent launcher update | `tests/test_feed.cpp` |
| Config defaults/round-trip/corrupt rename, Telegram validation, log rotation/format/sanitisation | `tests/test_config.cpp`, `test_log.cpp` |
| Self-update versioning, file handoff, rollback, cleanup, manifest level read, missing/deleted current exe fallback to `BLUEWARD-<version>.exe` | `tests/test_self_update.cpp` |
| Single instance, page models, exact UI states, geometry | `tests/test_single_instance.cpp`, `test_pages.cpp` |
| asar read/write round-trip and offset updates | `tests/test_launcher_patch.cpp` |
| Official launcher: patch, re-patch no-op, restore, sibling adoption, wrong version, foreign archive, missing news anchors, running probe | `tests/test_launcher_patch.cpp` |
| Source scan: no GitHub API host, no compiled revision | `tests/test_source_scan.cpp` |

The headless suite implements the mechanical subset; `docs/GAPS.md` lists the manual and instrumentation-only cases that are not automated, including the real-game acceptance run.

## Assets and licensing

| Asset | Source | Terms |
| --- | --- | --- |
| `res/blueward.ico` | Original BLUEWARD mark | project asset |
| Background clip | Official Azur Promilia JP site hero clip, re-encoded; **not stored in this repository** | © Manjuu Co., Ltd. / Yostar, Inc.; release build only, do not redistribute without permission |
| UI font | system Segoe UI | no font file shipped |
| `third_party/miniz` | miniz 2.2.0 | MIT; license in `third_party/miniz/LICENSE` |
| `third_party/zstd` | zstd 1.5.7 single-file decoder (`zstddeclib.c`) | BSD-3; license in `third_party/zstd/LICENSE` |

The background clip is official promotional media, not a fan asset. It is **not distributed in this source tree**; official release binaries embed it, and source builds fall back to the gradient. See `docs/ATTRIBUTION.md`.

## Known gaps

- The local tree has builtin `3075915` and delta `3273853`; the launcher reports `3273853`, and `manifest-3273853.json` is published. Install and restore have still only been exercised on a synthetic tree; the real-game acceptance run is outstanding.
- The delta path is verified by a committed zstd frame against a 33 KB base and by synthetic delta installs. A real multi-megabyte delta archive (71 MB measured) has not been downloaded or applied to the live game yet, and the 256 MiB window limit has only been exercised with a hand-built frame header.
- The live window was built and resource-inspected, but the manual video/DPI/keyboard tests (T-006, T-008, T-009, T-018) have not been run on a desktop.
- TLS loopback with self-signed/expired/wrong-host certificates (T-047) and capture-proxy instrumentation (T-052, T-058, T-125) are not automated; WinHTTP keeps validation on by default.
- Elevation comparison is implemented and the `asInvoker` path is tested; a `requireAdministrator` fixture (T-120) and real UAC runs (T-023, T-119) are manual.
- Disk-space, per-game mutex contention, `ReplaceFileW` failure injection, ACL preservation, crash-kill recovery and UI responsiveness are not fully automated.
- The previous-version action is offered on presence and size only; a same-size snapshot corruption is caught by the transaction before the first write, so the click reports it instead of the button hiding. Snapshot creation, rotation and the rollback path have run on synthetic versions only: the live 3273853 tree has no multi-version history yet.
- The executable is unsigned; SmartScreen will warn on first run.
- The published 0.1.1 launcher cannot follow GitHub's release-assets redirect and cannot self-update; 0.1.15 must be downloaded manually once. The 0.1.2+ allowlist accepts only the documented `release-assets.githubusercontent.com` host, not a wildcard.
- Unknown-file repair is tested against a loopback server and synthetic trees; a live `repair-<revision>` release and a real 100+ MiB pristine payload download are still manual. Missing-current-exe self-update is tested with injected callbacks, not by deleting the running image of a real desktop session.
- The official-launcher button is verified against the real 1.8.1 archive in a temporary folder and a copied launcher, not against a live install in this release. A launcher build other than 1.8.1 fails closed until the pack is rebuilt.
- News translations are a dictionary of the published headlines; `news.json` and the embedded pack are updated by hand.

See `docs/GAPS.md` for the test-by-test list.


