#include "check.h"
#include "helpers.h"
#include "synthetic.h"

#include <algorithm>
#include <string>

#include "core/fileio.h"
#include "core/gamepath.h"

void RunGamePathTests() {
    testgame::Synthetic patch;
    std::string error;
    const std::wstring root = testutil::Path(L"gamepath");
    CHECK(testgame::Build(root, L"3219598", patch, error));
    {
        // T-026: all three markers are required.
        CHECK(blueward::IsGameDir(patch.gameDir));
        CHECK(!blueward::IsGameDir(root));
        CHECK(blueward::ReadGameVersion(patch.gameDir) == L"1.0.2");
    }
    {
        // T-025: GR, parent, and the Data folder normalise; grandparent is not searched.
        CHECK(blueward::NormalizeGameDir(patch.gameDir) == patch.gameDir);
        CHECK(blueward::NormalizeGameDir(patch.gameDir + L"\\") == patch.gameDir);
        CHECK(blueward::NormalizeGameDir(root) == patch.gameDir);
        CHECK(blueward::NormalizeGameDir(patch.gameDir + L"\\AzurPromiliaJP_Data") == patch.gameDir);
        CHECK(blueward::NormalizeGameDir(patch.gameDir + L"\\AzurPromiliaJP.exe") == patch.gameDir);
        CHECK(blueward::NormalizeGameDir(testutil::Path(L"nope")).empty());
        CHECK(blueward::NormalizeGameDir(blueward::ParentDir(root)).empty());
    }
    {
        // T-027: UNC, device and relative paths are refused.
        CHECK(blueward::NormalizeGameDir(L"\\\\server\\share\\AZUPRO_JP").empty());
        CHECK(blueward::NormalizeGameDir(L"\\\\?\\" + patch.gameDir).empty());
        CHECK(blueward::NormalizeGameDir(L"\\\\.\\" + patch.gameDir).empty());
        CHECK(blueward::NormalizeGameDir(L"relative\\AZUPRO_JP").empty());
    }
    {
        // T-026: a broken tree is rejected.
        const std::wstring broken = testutil::Path(L"broken-game");
        blueward::MakeDirs(broken);
        CHECK(testutil::Write(broken + L"\\AzurPromiliaJP.exe", "MZ"));
        CHECK(!blueward::IsGameDir(broken));
        CHECK(blueward::NormalizeGameDir(broken).empty());
    }
    {
        // T-030: B is primary, A cross-checks, static is never used.
        std::map<std::wstring, std::wstring> versions;
        CHECK(blueward::ReadResVersions(testgame::ResRootOf(patch.gameDir), versions));
        CHECK(versions.size() >= 3);
        CHECK(versions[L"default_package"] == L"3219598");
        CHECK(versions[L"static_package"] == L"3075915");
        CHECK(blueward::LocalResourceRevision(patch.gameDir) == L"3219598");

        const std::wstring rootA = patch.gameDir + L"\\AzurPromiliaJP_Data\\.res\\default_package";
        blueward::MakeDirs(rootA);
        CHECK(testutil::Write(rootA + L"\\0release_default_package_1111111.version", "1111111"));
        // Root A version files are not the delta: only ManifestFiles\*.bytes count there.
        CHECK(blueward::LocalResourceRevision(patch.gameDir) == L"3219598");
        CHECK(blueward::RemoveFile(rootA + L"\\0release_default_package_1111111.version"));

        // A second marker for one package makes that package's revision ambiguous. An older claim
        // is skipped because it cannot change the winner; a newer one refuses the whole tree,
        // because the client may already be at it.
        const std::wstring second =
            testgame::BuiltinVersionPath(patch.gameDir, L"default_package", L"2222222");
        CHECK(testutil::Write(second, "2222222"));
        CHECK(blueward::LocalResourceRevision(patch.gameDir) == L"3219598");
        const std::wstring newer =
            testgame::BuiltinVersionPath(patch.gameDir, L"default_package", L"9999999");
        CHECK(testutil::Write(newer, "9999999"));
        CHECK(blueward::LocalResourceRevision(patch.gameDir).empty());
        CHECK(blueward::RemoveFile(newer));
        CHECK(blueward::RemoveFile(second));
        CHECK(blueward::LocalResourceRevision(patch.gameDir) == L"3219598");
    }
    {
        // T-029: client version falls back to the first 64 KiB of manifest.json.
        const std::wstring fallback = testutil::Path(L"version-fallback");
        CHECK(testgame::Build(fallback, L"3219598", patch, error));
        CHECK(blueward::RemoveFile(patch.gameDir + L"\\game-launcher-config.json"));
        CHECK(blueward::ReadGameVersion(patch.gameDir) == L"1.0.2");
        CHECK(blueward::RemoveFile(patch.gameDir + L"\\manifest.json"));
        CHECK(blueward::ReadGameVersion(patch.gameDir).empty());
    }
    {
        // T-024: bounded auto-detection, first valid root wins.
        const std::wstring detected = root + L"\\AZUPRO_JP";
        const std::vector<std::wstring> roots = {testutil::Path(L"nothing-here"), root};
        CHECK(blueward::AutoDetectGameDir(roots) == detected);
        const std::vector<std::wstring> none = {testutil::Path(L"nothing-here")};
        CHECK(blueward::AutoDetectGameDir(none).empty());
        CHECK(!blueward::CommonGameRoots(testutil::ExeDir()).empty());
    }
    {
        // T-022/T-090/T-091: process probes.
        CHECK(blueward::GameProcessesRunning([](const std::wstring& name) { return name == blueward::kGameExe; }));
        CHECK(blueward::GameProcessesRunning([](const std::wstring& name) { return name == blueward::kGameLauncherExe; }));
        CHECK(!blueward::GameProcessesRunning([](const std::wstring&) { return false; }));
        CHECK(blueward::IsProcessRunning(L"blueward_tests.exe"));
        CHECK(!blueward::IsProcessRunning(L"does-not-exist-blueward.exe"));
    }
    {
        const std::wstring game = testutil::Path(L"mismatch-game");
        testgame::Synthetic old;
        CHECK(testgame::Build(game, L"3075915", old, error));
        CHECK(blueward::LocalResourceRevision(old.gameDir) == L"3075915");
    }
    {
        // Builtin only: the version files carry the revision, the source is builtin.
        const std::wstring game = testutil::Path(L"revision-builtin");
        testgame::Synthetic tree;
        CHECK(testgame::Build(game, L"3075915", tree, error));
        const blueward::RevisionInfo info = blueward::DetectLocalRevision(tree.gameDir);
        CHECK(info.valid);
        CHECK(info.revision == L"3075915");
        CHECK(info.source == blueward::RevisionSource::Builtin);
        CHECK(info.packages.size() >= 3);
    }
    {
        // Both roots: the 3273853 delta outranks the 3075915 builtin files.
        const std::wstring game = testutil::Path(L"revision-both");
        testgame::Synthetic tree;
        CHECK(testgame::Build(game, L"3075915", tree, error));
        for (const wchar_t* package : {L"default_package", L"raw_base_package", L"raw_streaming_package"}) {
            CHECK(testgame::WriteDeltaManifest(tree.gameDir, package, L"3273853"));
        }
        const blueward::RevisionInfo info = blueward::DetectLocalRevision(tree.gameDir);
        CHECK(info.valid);
        CHECK(info.revision == L"3273853");
        CHECK(info.source == blueward::RevisionSource::Delta);
        CHECK(blueward::LocalResourceRevision(tree.gameDir) == L"3273853");
        bool hasDefault = false;
        for (const std::wstring& package : info.packages) hasDefault = hasDefault || package == L"default_package";
        CHECK(hasDefault);
    }
    {
        // Delta only: no .version file anywhere, the ManifestFiles bytes still identify the revision.
        const std::wstring game = testutil::Path(L"revision-delta");
        testgame::Synthetic tree;
        CHECK(testgame::Build(game, L"3075915", tree, error));
        for (const wchar_t* package : {L"default_package", L"raw_base_package", L"raw_streaming_package", L"static_package"}) {
            const std::wstring revision = std::wstring(package) == L"static_package" ? L"3075915" : L"3075915";
            CHECK(blueward::RemoveFile(testgame::BuiltinVersionPath(tree.gameDir, package, revision)));
            CHECK(testgame::WriteDeltaManifest(tree.gameDir, package, L"3273853"));
        }
        const blueward::RevisionInfo info = blueward::DetectLocalRevision(tree.gameDir);
        CHECK(info.valid);
        CHECK(info.revision == L"3273853");
        CHECK(info.source == blueward::RevisionSource::Delta);
        CHECK(blueward::LocalResourceRevision(tree.gameDir) == L"3273853");
    }
    {
        // Absent and malformed are invalid, not silently zero.
        const std::wstring absentGame = testutil::Path(L"revision-absent");
        testgame::Synthetic absent;
        CHECK(testgame::Build(absentGame, L"3075915", absent, error));
        for (const wchar_t* package : {L"default_package", L"raw_base_package", L"raw_streaming_package", L"static_package"})
            CHECK(blueward::RemoveFile(testgame::BuiltinVersionPath(absent.gameDir, package, L"3075915")));
        const blueward::RevisionInfo none = blueward::DetectLocalRevision(absent.gameDir);
        CHECK(!none.valid);
        CHECK(none.revision.empty());
        CHECK(none.source == blueward::RevisionSource::None);
        CHECK(blueward::LocalResourceRevision(absent.gameDir).empty());

        const std::wstring badGame = testutil::Path(L"revision-malformed");
        testgame::Synthetic bad;
        CHECK(testgame::Build(badGame, L"3075915", bad, error));
        CHECK(testutil::Write(testgame::BuiltinVersionPath(bad.gameDir, L"default_package", L"3075915"), "9999999"));
        const blueward::RevisionInfo malformed = blueward::DetectLocalRevision(bad.gameDir);
        CHECK(!malformed.valid);
        CHECK(blueward::LocalResourceRevision(bad.gameDir).empty());
    }
    {
        // The delta folder is optional; the game root stays valid without AzurPromiliaJP_Data\.res.
        const std::wstring game = testutil::Path(L"revision-no-delta-root");
        testgame::Synthetic tree;
        CHECK(testgame::Build(game, L"3075915", tree, error));
        CHECK(blueward::DeleteTree(tree.gameDir + L"\\AzurPromiliaJP_Data\\.res"));
        CHECK(!blueward::DirExists(tree.gameDir + L"\\AzurPromiliaJP_Data\\.res"));
        CHECK(blueward::IsGameDir(tree.gameDir));
        CHECK(blueward::DetectLocalRevision(tree.gameDir).revision == L"3075915");
    }

    // Revision detection with several manifests per package. Each case builds a %TEMP% tree; the
    // numbering follows game-inspect/revision-3283940/REPORT.md section 4.5.
    auto build = [&](const wchar_t* leaf, testgame::Synthetic& tree) {
        return testgame::Build(testutil::Path(leaf), L"3075915", tree, error);
    };
    {
        // R-01: builtin only, all five packages, no delta root.
        testgame::Synthetic tree;
        CHECK(build(L"rev-01-builtin", tree));
        CHECK(testgame::WriteBuiltinPackage(tree.gameDir, L"raw_nostreaming_package", L"3075915"));
        const blueward::RevisionInfo info = blueward::DetectLocalRevision(tree.gameDir);
        CHECK(info.valid);
        CHECK(info.revision == L"3075915");
        CHECK(info.source == blueward::RevisionSource::Builtin);
        CHECK(info.packages.size() == 5);
    }
    {
        // R-02: the live 3283940 shape. Builtin 3075915 for all five packages, four package
        // manifests at 3283940, static_package with no delta folder content.
        testgame::Synthetic tree;
        CHECK(build(L"rev-02-live", tree));
        CHECK(testgame::WriteBuiltinPackage(tree.gameDir, L"raw_nostreaming_package", L"3075915"));
        CHECK(testgame::WriteDeltaSet(tree.gameDir, L"3283940"));
        const blueward::RevisionInfo info = blueward::DetectLocalRevision(tree.gameDir);
        CHECK(info.valid);
        CHECK(info.revision == L"3283940");
        CHECK(info.source == blueward::RevisionSource::Delta);
        CHECK(info.packages.size() == 5);
    }
    {
        // R-03: the regression. raw_base_package keeps its superseded 3273853 pair beside the
        // 3283940 one; the package holds two valid manifests and the higher revision wins.
        testgame::Synthetic tree;
        CHECK(build(L"rev-03-stale", tree));
        CHECK(testgame::WriteDeltaSet(tree.gameDir, L"3283940"));
        CHECK(testgame::WriteDeltaManifest(tree.gameDir, L"raw_base_package", L"3273853"));
        const blueward::RevisionInfo info = blueward::DetectLocalRevision(tree.gameDir);
        CHECK(info.valid);
        CHECK(info.revision == L"3283940");
        CHECK(info.source == blueward::RevisionSource::Delta);
        CHECK(blueward::LocalResourceRevision(tree.gameDir) == L"3283940");
    }
    {
        // R-04: three manifests in one package exercise the raised scan cap.
        testgame::Synthetic tree;
        CHECK(build(L"rev-04-three", tree));
        CHECK(testgame::WriteDeltaSet(tree.gameDir, L"3283940"));
        CHECK(testgame::WriteDeltaManifest(tree.gameDir, L"raw_base_package", L"3273853"));
        CHECK(testgame::WriteDeltaManifest(tree.gameDir, L"raw_base_package", L"3290000"));
        CHECK(blueward::LocalResourceRevision(tree.gameDir) == L"3290000");
    }
    {
        // R-05: one manifest per package at 3273853 still outranks the builtin 3075915 files.
        testgame::Synthetic tree;
        CHECK(build(L"rev-05-delta", tree));
        CHECK(testgame::WriteDeltaSet(tree.gameDir, L"3273853"));
        const blueward::RevisionInfo info = blueward::DetectLocalRevision(tree.gameDir);
        CHECK(info.valid);
        CHECK(info.revision == L"3273853");
        CHECK(info.source == blueward::RevisionSource::Delta);
    }
    {
        // R-06: a builtin file at the same revision as every delta package wins the tie.
        testgame::Synthetic tree;
        CHECK(build(L"rev-06-tie", tree));
        CHECK(testgame::WriteDeltaSet(tree.gameDir, L"3283940"));
        CHECK(blueward::RemoveFile(testgame::BuiltinVersionPath(tree.gameDir, L"default_package", L"3075915")));
        CHECK(testgame::WriteBuiltinPackage(tree.gameDir, L"default_package", L"3283940"));
        const blueward::RevisionInfo info = blueward::DetectLocalRevision(tree.gameDir);
        CHECK(info.valid);
        CHECK(info.revision == L"3283940");
        CHECK(info.source == blueward::RevisionSource::Builtin);
    }
    {
        // R-07: one package still on the previous revision does not drag the result down.
        testgame::Synthetic tree;
        CHECK(build(L"rev-07-mixed", tree));
        CHECK(testgame::WriteDeltaSet(tree.gameDir, L"3283940"));
        CHECK(testgame::WriteDeltaManifest(tree.gameDir, L"raw_streaming_package", L"3273853"));
        const blueward::RevisionInfo info = blueward::DetectLocalRevision(tree.gameDir);
        CHECK(info.valid);
        CHECK(info.revision == L"3283940");
        CHECK(info.source == blueward::RevisionSource::Delta);
        // Duplicate revision across packages: the same 3283940 is one revision per package and
        // every package is listed once.
        std::size_t defaultCount = 0;
        for (const std::wstring& package : info.packages) defaultCount += package == L"default_package" ? 1 : 0;
        CHECK(defaultCount == 1);
        CHECK(std::is_sorted(info.packages.begin(), info.packages.end()));
    }
    {
        // R-08/R-09/R-16: a file name that is not 0release_<pkg>_<digits>.bytes claims no revision,
        // so it is skipped: it cannot outrank the winner.
        testgame::Synthetic tree;
        CHECK(build(L"rev-08-name", tree));
        CHECK(testgame::WriteDeltaManifestRaw(tree.gameDir, L"raw_base_package", L"",
                                              testgame::DeltaManifestBytes("raw_base_package", "")));
        CHECK(blueward::LocalResourceRevision(tree.gameDir) == L"3075915");

        testgame::Synthetic alpha;
        CHECK(build(L"rev-09-name", alpha));
        CHECK(testgame::WriteDeltaManifestRaw(alpha.gameDir, L"raw_base_package", L"32839x0",
                                              testgame::DeltaManifestBytes("raw_base_package", "32839x0")));
        CHECK(blueward::LocalResourceRevision(alpha.gameDir) == L"3075915");

        testgame::Synthetic thirteen;
        CHECK(build(L"rev-16-digits", thirteen));
        CHECK(testgame::WriteDeltaManifest(thirteen.gameDir, L"raw_base_package", L"3283940000000"));
        CHECK(blueward::LocalResourceRevision(thirteen.gameDir) == L"3075915");
    }
    {
        // R-10: the manifest of another package inside this package's ManifestFiles.
        testgame::Synthetic tree;
        CHECK(build(L"rev-10-package", tree));
        const std::wstring dir = blueward::ParentDir(testgame::DeltaManifestPath(tree.gameDir, L"raw_base_package", L"3283940"));
        CHECK(testgame::WriteTestFile(dir + L"\\0release_default_package_3283940.bytes",
                                      testgame::DeltaManifestBytes("default_package", "3283940")));
        CHECK(!blueward::DetectLocalRevision(tree.gameDir).valid);
    }
    {
        // R-11: a valid name and header with no .hash sibling is accepted with a warning. The header
        // already repeats the package and the revision, and both match the file name.
        testgame::Synthetic tree;
        CHECK(build(L"rev-11-nohash", tree));
        CHECK(testgame::WriteTestFile(testgame::DeltaManifestPath(tree.gameDir, L"raw_base_package", L"3283940"),
                                      testgame::DeltaManifestBytes("raw_base_package", "3283940")));
        const blueward::RevisionInfo info = blueward::DetectLocalRevision(tree.gameDir);
        CHECK(info.valid);
        CHECK(info.revision == L"3283940");
        CHECK(info.resourcesDownloaded);
    }
    {
        // R-12: a .hash that is not 32 hex characters, or does not describe the .bytes.
        const std::string bytes = testgame::DeltaManifestBytes("raw_base_package", "3283940");
        std::string digest;
        CHECK(blueward::Md5String(bytes, digest));
        CHECK(digest.size() == 32);

        testgame::Synthetic shortHash;
        CHECK(build(L"rev-12-short", shortHash));
        CHECK(testgame::WriteDeltaManifestRaw(shortHash.gameDir, L"raw_base_package", L"3283940", bytes, digest.substr(0, 31)));
        CHECK(!blueward::DetectLocalRevision(shortHash.gameDir).valid);

        testgame::Synthetic longHash;
        CHECK(build(L"rev-12-long", longHash));
        CHECK(testgame::WriteDeltaManifestRaw(longHash.gameDir, L"raw_base_package", L"3283940", bytes, digest + "0"));
        CHECK(!blueward::DetectLocalRevision(longHash.gameDir).valid);

        testgame::Synthetic nonHex;
        CHECK(build(L"rev-12-nonhex", nonHex));
        CHECK(testgame::WriteDeltaManifestRaw(nonHex.gameDir, L"raw_base_package", L"3283940", bytes, std::string(32, 'z')));
        CHECK(!blueward::DetectLocalRevision(nonHex.gameDir).valid);
    }
    {
        // R-12b: the .hash of another revision, i.e. a swapped or stale sibling.
        testgame::Synthetic tree;
        CHECK(build(L"rev-12-swapped", tree));
        std::string staleHash;
        CHECK(blueward::Md5String(testgame::DeltaManifestBytes("raw_base_package", "3273853"), staleHash));
        CHECK(testgame::WriteDeltaManifestRaw(tree.gameDir, L"raw_base_package", L"3283940",
                                              testgame::DeltaManifestBytes("raw_base_package", "3283940"), staleHash));
        CHECK(!blueward::DetectLocalRevision(tree.gameDir).valid);
    }
    {
        // R-13: a .bytes shorter than the header, or with a wrong magic.
        testgame::Synthetic shortBody;
        CHECK(build(L"rev-13-short", shortBody));
        CHECK(testgame::WriteDeltaManifestRaw(shortBody.gameDir, L"raw_base_package", L"3283940", "OOY"));
        CHECK(!blueward::DetectLocalRevision(shortBody.gameDir).valid);

        testgame::Synthetic magic;
        CHECK(build(L"rev-13-magic", magic));
        std::string body = testgame::DeltaManifestBytes("raw_base_package", "3283940");
        body[2] = 'X';
        CHECK(testgame::WriteDeltaManifestRaw(magic.gameDir, L"raw_base_package", L"3283940", body));
        CHECK(!blueward::DetectLocalRevision(magic.gameDir).valid);
    }
    {
        // R-14/R-15: the header names another revision or another package than the file name does.
        testgame::Synthetic revision;
        CHECK(build(L"rev-14-header", revision));
        CHECK(testgame::WriteDeltaManifestRaw(revision.gameDir, L"raw_base_package", L"3283940",
                                              testgame::DeltaManifestBytes("raw_base_package", "3283941")));
        CHECK(!blueward::DetectLocalRevision(revision.gameDir).valid);

        testgame::Synthetic package;
        CHECK(build(L"rev-15-header", package));
        CHECK(testgame::WriteDeltaManifestRaw(package.gameDir, L"raw_base_package", L"3283940",
                                              testgame::DeltaManifestBytes("default_package", "3283940")));
        CHECK(!blueward::DetectLocalRevision(package.gameDir).valid);
    }
    {
        // R-17: the delta root exists but no package carries a manifest.
        testgame::Synthetic tree;
        CHECK(build(L"rev-17-empty-delta", tree));
        for (const wchar_t* package : {L"default_package", L"raw_nostreaming_package", L"raw_streaming_package"})
            CHECK(blueward::MakeDirs(testgame::DeltaRootOf(tree.gameDir) + L"\\" + package + L"\\ManifestFiles"));
        const blueward::RevisionInfo info = blueward::DetectLocalRevision(tree.gameDir);
        CHECK(info.valid);
        CHECK(info.revision == L"3075915");
        CHECK(info.source == blueward::RevisionSource::Builtin);
    }
    {
        // R-18: no game executable, then no builtin res root. IsGameDir refuses both.
        testgame::Synthetic tree;
        CHECK(build(L"rev-18-noexe", tree));
        CHECK(blueward::RemoveFile(tree.gameDir + L"\\AzurPromiliaJP.exe"));
        CHECK(!blueward::IsGameDir(tree.gameDir));
        CHECK(!blueward::DetectLocalRevision(tree.gameDir).valid);

        testgame::Synthetic res;
        CHECK(build(L"rev-18-nores", res));
        CHECK(blueward::DeleteTree(res.gameDir + L"\\AzurPromiliaJP_Data\\StreamingAssets"));
        CHECK(!blueward::IsGameDir(res.gameDir));
        CHECK(!blueward::DetectLocalRevision(res.gameDir).valid);
    }
    {
        // R-19: a directory with the scan cap worth of manifests is refused, not truncated.
        testgame::Synthetic tree;
        CHECK(build(L"rev-19-cap", tree));
        for (int i = 1; i <= 64; ++i) {
            const std::wstring revision = std::to_wstring(1000000 + i);
            CHECK(testgame::WriteTestFile(testgame::DeltaManifestPath(tree.gameDir, L"raw_base_package", revision),
                                          testgame::DeltaManifestBytes("raw_base_package", blueward::Narrow(revision))));
        }
        CHECK(!blueward::DetectLocalRevision(tree.gameDir).valid);
    }
    {
        // R-20: the header file version is checked for shape, not pinned, so a YooAsset bump does
        // not make every manifest unrecognised.
        testgame::Synthetic tree;
        CHECK(build(L"rev-20-version", tree));
        CHECK(testgame::WriteDeltaManifestRaw(tree.gameDir, L"raw_base_package", L"3283940",
                                              testgame::DeltaManifestBytes("raw_base_package", "3283940", "2.4.0")));
        CHECK(blueward::LocalResourceRevision(tree.gameDir) == L"3283940");
    }

    // The clean-install report of 2026-12-02: a fresh 1.0.2 install carries the builtin 3075915
    // markers and, once resources are downloaded, four 3299062 manifests; static_package never
    // ships a delta. The game shows 3075915.3299062.3299062.3299062.3299062.
    const wchar_t* kDeltaPackages[] = {L"default_package", L"raw_base_package", L"raw_nostreaming_package",
                                       L"raw_streaming_package"};
    {
        // CI-a: all five builtin markers at 3075915 plus four delta manifests at 3299062.
        testgame::Synthetic tree;
        CHECK(build(L"ci-01-full", tree));
        CHECK(testgame::WriteBuiltinPackage(tree.gameDir, L"raw_nostreaming_package", L"3075915"));
        CHECK(testgame::WriteDeltaSet(tree.gameDir, L"3299062"));
        const blueward::RevisionInfo info = blueward::DetectLocalRevision(tree.gameDir);
        CHECK(info.valid);
        CHECK(info.revision == L"3299062");
        CHECK(info.source == blueward::RevisionSource::Delta);
        CHECK(info.resourcesDownloaded);
        CHECK(info.packages.size() == 5);
    }
    {
        // CI-b: builtin markers only, i.e. a client that has never downloaded resources.
        testgame::Synthetic tree;
        CHECK(build(L"ci-02-builtin", tree));
        CHECK(testgame::WriteBuiltinPackage(tree.gameDir, L"raw_nostreaming_package", L"3075915"));
        const blueward::RevisionInfo info = blueward::DetectLocalRevision(tree.gameDir);
        CHECK(info.valid);
        CHECK(info.revision == L"3075915");
        CHECK(info.source == blueward::RevisionSource::Builtin);
        CHECK(!info.resourcesDownloaded);
        CHECK(info.packages.size() == 5);
    }
    {
        // CI-c: the same manifests without .hash sidecars; the header and the file name still agree.
        testgame::Synthetic tree;
        CHECK(build(L"ci-03-nohash", tree));
        CHECK(testgame::WriteBuiltinPackage(tree.gameDir, L"raw_nostreaming_package", L"3075915"));
        for (const wchar_t* package : kDeltaPackages) {
            const std::wstring name(package);
            CHECK(testgame::WriteTestFile(testgame::DeltaManifestPath(tree.gameDir, name, L"3299062"),
                                          testgame::DeltaManifestBytes(blueward::Narrow(name), "3299062")));
        }
        const blueward::RevisionInfo info = blueward::DetectLocalRevision(tree.gameDir);
        CHECK(info.valid);
        CHECK(info.revision == L"3299062");
        CHECK(info.resourcesDownloaded);
    }
    {
        // CI-d: the manifests sit in StreamingAssets\.res\<pkg>\ManifestFiles instead of .res. Both
        // trees are scanned, so the revision is found either way.
        testgame::Synthetic tree;
        CHECK(build(L"ci-04-builtin-manifests", tree));
        CHECK(testgame::WriteBuiltinPackage(tree.gameDir, L"raw_nostreaming_package", L"3075915"));
        for (const wchar_t* package : kDeltaPackages) {
            const std::wstring name(package);
            const std::string body = testgame::DeltaManifestBytes(blueward::Narrow(name), "3299062");
            const std::wstring dir = testgame::ResRootOf(tree.gameDir) + L"\\" + name + L"\\ManifestFiles";
            std::string digest;
            CHECK(blueward::Md5String(body, digest));
            CHECK(testgame::WriteTestFile(dir + L"\\0release_" + name + L"_3299062.bytes", body));
            CHECK(testgame::WriteTestFile(dir + L"\\0release_" + name + L"_3299062.hash", digest));
        }
        const blueward::RevisionInfo info = blueward::DetectLocalRevision(tree.gameDir);
        CHECK(info.valid);
        CHECK(info.revision == L"3299062");
        CHECK(info.source == blueward::RevisionSource::Builtin);
    }
    {
        // CI-e: only static_package keeps a builtin marker; the four other packages exist only as
        // delta manifests. A package with one tree and not the other is not an error.
        testgame::Synthetic tree;
        CHECK(build(L"ci-05-one-tree", tree));
        for (const wchar_t* package : {L"default_package", L"raw_base_package", L"raw_streaming_package"})
            CHECK(blueward::DeleteTree(testgame::ResRootOf(tree.gameDir) + L"\\" + package));
        CHECK(testgame::WriteDeltaSet(tree.gameDir, L"3299062"));
        const blueward::RevisionInfo info = blueward::DetectLocalRevision(tree.gameDir);
        CHECK(info.valid);
        CHECK(info.revision == L"3299062");
        CHECK(info.resourcesDownloaded);
    }
    {
        // 0.2.0: mixed delta revisions across packages (e.g. default=3538223, raw_base=35381908)
        // track per-package revisions while selecting the highest revision.
        testgame::Synthetic tree;
        CHECK(build(L"ci-06-mixed-revs", tree));
        CHECK(testgame::WriteDeltaSet(tree.gameDir, L"35381908"));
        CHECK(testgame::WriteDeltaManifestRaw(tree.gameDir, L"default_package", L"3538223",
                                              testgame::DeltaManifestBytes("default_package", "3538223")));
        const std::wstring oldManifest = testgame::DeltaManifestPath(tree.gameDir, L"default_package", L"35381908");
        CHECK(blueward::RemoveFile(oldManifest));
        CHECK(blueward::RemoveFile(oldManifest.substr(0, oldManifest.size() - 6) + L".hash"));
        const blueward::RevisionInfo info = blueward::DetectLocalRevision(tree.gameDir);
        CHECK(info.valid);
        CHECK(info.revision == L"35381908");
        auto itDef = info.packageRevisions.find(L"default_package");
        auto itRaw = info.packageRevisions.find(L"raw_base_package");
        CHECK(itDef != info.packageRevisions.end() && itDef->second == L"3538223");
        CHECK(itRaw != info.packageRevisions.end() && itRaw->second == L"35381908");
    }
}
