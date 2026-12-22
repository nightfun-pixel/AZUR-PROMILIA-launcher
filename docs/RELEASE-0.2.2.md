[English](RELEASE-0.2.2.md) · [Русский](RELEASE-0.2.2.ru.md)

# BLUEWARD 0.2.2

0.2.2 fixes self-update. Since 0.1.0 `App::Init` ran `exePath_ = ExePath();`, which inside `App` resolves to the `App::ExePath()` accessor and assigns the member to itself. The launcher therefore never knew its own path (the log line `BLUEWARD <version> запущен:` ended empty). `ApplyUpdateFiles` took its "running image is missing" branch, wrote the new build to the drive root as `<drive>:\BLUEWARD-<version>.exe`, and `CreateProcessW` then failed with Windows error 123 because the working directory was an empty string. The UI showed `E_SELFUPDATE_START`.

> Status: published as `launcher-v0.2.2` on 2026-12-22 and Latest.

## What changed

- `src/app/app.cpp`: `exePath_ = blueward::ExePath();`, namespace-qualified, with a comment on why.
- `tests/test_source_scan.cpp`: fails if `app.cpp` contains the unqualified assignment again.
- Version `0.2.2`; the only functional change from 0.2.1.

## Compatibility

Self-update is fixed only for builds that contain this change. 0.2.0 and 0.2.1 still hit `E_SELFUPDATE_START`: download 0.2.2 once by hand. The failed attempt leaves a complete, hash-checked copy at `<drive>:\BLUEWARD-<version>.exe`; running it is equivalent. Patch installation and repair are unchanged from 0.2.1. The current translation patch `35620693` has been checked in the game.

## Artifact

| File | Size | SHA-256 |
| --- | ---: | --- |
| `BLUEWARD.exe` | 5,663,232 | `ad561c45199324fd4629aed28da76b18b2ae0802ce6004096a21f273821b2411` |
