#include "check.h"
#include "helpers.h"
#include "loopback.h"
#include "synthetic.h"

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

#define MINIZ_NO_ZLIB_COMPATIBLE_NAMES
#include "miniz.h"

#include "core/backup.h"
#include "core/fileio.h"
#include "core/game_updater.h"
#include "core/gamepath.h"
#include "core/installer.h"
#include "core/json.h"
#include "core/manifest.h"
#include "core/sha256.h"
#include "core/text.h"

namespace {

std::uint32_t Crc32Of(const std::string& data) {
    return static_cast<std::uint32_t>(
        mz_crc32(MZ_CRC32_INIT, reinterpret_cast<const mz_uint8*>(data.data()), data.size()));
}

void AppendLe16(std::string& out, std::uint16_t v) {
    out.push_back(static_cast<char>(v & 0xFF));
    out.push_back(static_cast<char>((v >> 8) & 0xFF));
}

void AppendLe32(std::string& out, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<char>((v >> (i * 8)) & 0xFF));
}

void AppendLe64(std::string& out, std::uint64_t v) {
    for (int i = 0; i < 8; ++i) out.push_back(static_cast<char>((v >> (i * 8)) & 0xFF));
}

void AppendLStr(std::string& out, const std::string& s) {
    AppendLe16(out, static_cast<std::uint16_t>(s.size()));
    out.append(s);
}

std::uint64_t EncodeB38(const std::string& s) {
    static constexpr const char kAlphabet[38] = {
        '\0', '0', '1', '2', '3', '4', '5', '6', '7', '8', '9',
        'a',  'b', 'c', 'd', 'e', 'f', 'g', 'h', 'i', 'j', 'k',
        'l',  'm', 'n', 'o', 'p', 'q', 'r', 's', 't', 'u', 'v',
        'w',  'x', 'y', 'z', '.',
    };
    std::uint64_t value = 0;
    for (char c : s) {
        std::uint64_t digit = 0;
        for (std::uint64_t i = 0; i < 38; ++i) {
            if (kAlphabet[i] == c) {
                digit = i;
                break;
            }
        }
        value = value * 38u + digit;
    }
    return value;
}

std::string MakeYooManifest(const std::string& pipeline, const std::string& package, const std::string& revision,
                            const std::vector<blueward::YooAssetPackRecord>& packs) {
    std::string out("OOY\0", 4);
    AppendLStr(out, "2.3.1");
    out.append(11, '\0');  // 3 bools + OutputNameStyle + BuildBundleType
    AppendLStr(out, pipeline);
    AppendLStr(out, package);
    AppendLStr(out, revision);
    AppendLStr(out, "");
    // Zero counts + padding so the header stays well-formed
    AppendLe32(out, 0);
    AppendLe32(out, 0);
    AppendLe32(out, 0);
    out.append(16, '\0');
    for (const blueward::YooAssetPackRecord& rec : packs) {
        // Split filename into two chunks that each fit cleanly in uint64 base-38 (max 12 chars each).
        const std::size_t split = rec.filename.size() > 12 ? 12 : rec.filename.size();
        const std::uint64_t u0 = EncodeB38(rec.filename.substr(0, split));
        const std::uint64_t u1 = split < rec.filename.size() ? EncodeB38(rec.filename.substr(split)) : 0;
        AppendLe64(out, u0);
        AppendLe64(out, u1);
        out.append(16, '\0');
        AppendLe64(out, rec.size);
        AppendLe32(out, rec.bundleCount);
        AppendLe32(out, rec.crc32);
    }
    return out;
}

std::string GzipWrap(const std::string& raw) {
    std::size_t compLen = 0;
    void* comp = tdefl_compress_mem_to_heap(raw.data(), raw.size(), &compLen, TDEFL_DEFAULT_MAX_PROBES);
    if (!comp) return {};
    std::string out;
    // RFC 1952 header: ID1 ID2 CM FLG MTIME(4) XFL OS
    out.append("\x1f\x8b\x08\x00\x00\x00\x00\x00\x00\x03", 10);
    out.append(static_cast<const char*>(comp), compLen);
    mz_free(comp);
    AppendLe32(out, Crc32Of(raw));
    AppendLe32(out, static_cast<std::uint32_t>(raw.size()));
    return out;
}

void WriteManifestOnDisk(const std::wstring& dir, const std::string& pkg, const std::string& rev,
                         const std::string& body) {
    std::string md5;
    blueward::Md5String(body, md5);
    std::string err;
    blueward::MakeDirs(dir);
    blueward::WriteFileAtomic(dir + L"\\0release_" + blueward::Widen(pkg) + L"_" + blueward::Widen(rev) + L".bytes",
                              body, err);
    blueward::WriteFileAtomic(dir + L"\\0release_" + blueward::Widen(pkg) + L"_" + blueward::Widen(rev) + L".hash",
                              md5, err);
}

}  // namespace

void RunGameUpdaterTests() {
    {
        // 1. Signed POST client_sign verification + empty account/mac on loopback server.
        std::string capturedMethod, capturedBody, capturedSign;
        loopback::Server server([&](const loopback::Request& req) {
            capturedMethod = req.method;
            capturedBody = req.body;
            capturedSign = req.Header("client_sign");
            loopback::Reply reply;
            reply.body = R"({"code":0,"data":{"version":"1.0.0.16","pkgUrl":"","hotSlots":{"releaseHot":"3075915.35381908.35381908.35381908.35381908"},"cdn":"https://pjs-static.azurpromilia.jp/project-3/","cdnBak":["https://pjs-static-back.azurpromilia.jp/project-3/"]}})";
            return reply;
        });

        blueward::WinHttpClient http;
        blueward::UpstreamPatchInfo upstream;
        std::string error;
        const bool ok = blueward::QueryUpstreamPatch(http, "1.0.2", upstream, error,
                                                     server.Url("/version/client/v1_0/patch"),
                                                     "3075915.35107087.35107087.35107087.35107087");
        CHECK_MSG(ok, error);
        CHECK(capturedMethod == "POST");
        std::string expectedSign;
        blueward::Sha256String(capturedBody + blueward::kOfficialLaunchSecret, expectedSign);
        CHECK(capturedSign == expectedSign);

        blueward::Json reqDoc;
        CHECK(blueward::ParseJson(capturedBody, reqDoc, error) && reqDoc.isObject());
        const blueward::Json* acc = reqDoc.Find("account");
        const blueward::Json* mac = reqDoc.Find("mac");
        const blueward::Json* ver = reqDoc.Find("version");
        CHECK(acc && acc->isString() && acc->asString().empty());
        CHECK(mac && mac->isString() && mac->asString().empty());
        CHECK(ver && ver->isString() && ver->asString() == "1.0.0.16");  // appConfig version, not launcher 1.0.2
        CHECK(upstream.latestRevision == "35381908");
        CHECK(upstream.packageRevisions["static_package"] == "3075915");
        CHECK(upstream.packageRevisions["default_package"] == "35381908");
        CHECK(upstream.cdnBase == "https://pjs-static.azurpromilia.jp/project-3/jp/windows/");
        CHECK(upstream.cdnBackups.size() == 1);
    }

    {
        // 2. ParseYooAssetTailPacks: base-38 decode for both pipelines + corrupt rejection.
        const blueward::YooAssetPackRecord p1{"abc123.r", 4096, 2, 0x12345678u};
        const blueward::YooAssetPackRecord p2{"heqmts9lcjdvbupu0x2wpg.r", 8192, 5, 0xCAFEBABEu};
        const std::string sbp = MakeYooManifest("ScriptableBuildPipeline", "default_package", "35381908", {p1, p2});
        const std::string raw = MakeYooManifest("RawFileBuildPipeline", "raw_base_package", "35381908", {p2});

        std::string pkg, rev, err;
        CHECK_MSG(blueward::ParseYooAssetManifestHeader(sbp, pkg, rev, err), err);
        CHECK(pkg == "default_package" && rev == "35381908");

        std::vector<blueward::YooAssetPackRecord> out;
        CHECK_MSG(blueward::ParseYooAssetTailPacks(sbp, out, err), err);
        CHECK(out.size() == 2);
        if (out.size() == 2) {
            CHECK(out[0].filename == p1.filename && out[0].size == p1.size && out[0].crc32 == p1.crc32);
            CHECK(out[1].filename == p2.filename && out[1].size == p2.size && out[1].crc32 == p2.crc32);
        }
        CHECK_MSG(blueward::ParseYooAssetTailPacks(raw, out, err), err);
        CHECK(out.size() == 1 && out[0].filename == p2.filename);

        CHECK(!blueward::ParseYooAssetManifestHeader("BAD!", pkg, rev, err));
        CHECK(!blueward::ParseYooAssetTailPacks("BAD!", out, err));
        CHECK(!blueward::ParseYooAssetTailPacks(MakeYooManifest("ScriptableBuildPipeline", "default_package", "35381908", {}), out, err));
    }

    {
        // 3. majorClientUpdateRequired when static_package revision differs (not manifest.json 1.0.2 vs 1.0.0.16).
        const std::wstring root = testutil::Path(L"updater-major");
        const std::wstring gameDir = root + L"\\game";
        const std::wstring stateDir = root + L"\\state";
        const std::wstring stageDir = root + L"\\stage";
        blueward::MakeDirs(gameDir + L"\\AzurPromiliaJP_Data\\StreamingAssets\\.res\\static_package");
        testutil::Write(gameDir + L"\\AzurPromiliaJP.exe", "exe");
        testutil::Write(gameDir + L"\\manifest.json", R"({"name":"AZUPRO_JP","version":"1.0.2"})");
        testutil::Write(gameDir + L"\\AzurPromiliaJP_Data\\StreamingAssets\\.res\\static_package\\0release_static_package_3075915.version", "3075915");

        blueward::UpstreamPatchInfo upstream;
        upstream.version = "1.0.0.16";
        upstream.latestRevision = "35381908";
        upstream.packageRevisions["static_package"] = "3999999";  // bumped static_package!
        upstream.packageRevisions["default_package"] = "35381908";
        upstream.cdnBase = "http://127.0.0.1:9/project-3/";

        blueward::WinHttpClient http;
        blueward::GameUpdatePlan plan;
        std::atomic<bool> cancel{false};
        std::string err;
        CHECK_MSG(blueward::PlanGameUpdate(http, gameDir, stateDir, stageDir, upstream, plan, cancel, nullptr, err), err);
        CHECK(plan.majorClientUpdateRequired);
    }

    {
        // 4. Gzip-wrapped manifest MD5 match & mismatch rejection.
        const std::wstring root = testutil::Path(L"updater-gzip");
        const std::wstring gameDir = root + L"\\game";
        const std::wstring stateDir = root + L"\\state";
        const std::wstring stageDir = root + L"\\stage";
        blueward::MakeDirs(gameDir + L"\\AzurPromiliaJP_Data\\StreamingAssets\\.res\\static_package");
        testutil::Write(gameDir + L"\\AzurPromiliaJP.exe", "exe");
        testutil::Write(gameDir + L"\\AzurPromiliaJP_Data\\StreamingAssets\\.res\\static_package\\0release_static_package_3075915.version", "3075915");

        const std::string packBody = "pack-data-gzip-test";
        const std::string manRaw = MakeYooManifest("ScriptableBuildPipeline", "default_package", "35381908",
                                                   {{"gzpack1.r", packBody.size(), 1, Crc32Of(packBody)}});
        const std::string manGz = GzipWrap(manRaw);
        CHECK(!manGz.empty() && static_cast<unsigned char>(manGz[0]) == 0x1f && static_cast<unsigned char>(manGz[1]) == 0x8b);
        std::string goodMd5;
        blueward::Md5String(manRaw, goodMd5);
        bool serveBadMd5 = false;

        loopback::Server cdn([&](const loopback::Request& req) {
            loopback::Reply r;
            if (req.Path() == "/project-3/jp/windows/0release_default_package_35381908.bytes") {
                r.body = manGz;
                r.contentType = "application/octet-stream";
            } else if (req.Path() == "/project-3/jp/windows/0release_default_package_35381908.hash") {
                r.body = serveBadMd5 ? std::string(32, '0') : goodMd5;
                r.contentType = "text/plain";
            } else {
                r.status = 404;
            }
            return r;
        });

        blueward::UpstreamPatchInfo upstream;
        upstream.latestRevision = "35381908";
        upstream.packageRevisions["static_package"] = "3075915";
        upstream.packageRevisions["default_package"] = "35381908";
        upstream.cdnBase = cdn.Url("/project-3/");

        blueward::WinHttpClient http;
        blueward::GameUpdatePlan plan;
        std::atomic<bool> cancel{false};
        std::string err;
        CHECK_MSG(blueward::PlanGameUpdate(http, gameDir, stateDir, stageDir, upstream, plan, cancel, nullptr, err), err);
        CHECK(!plan.majorClientUpdateRequired);
        CHECK(plan.files.size() == 1);

        serveBadMd5 = true;
        CHECK(!blueward::PlanGameUpdate(http, gameDir, stateDir, stageDir, upstream, plan, cancel, nullptr, err));
        CHECK(err.find("MD5") != std::string::npos);
    }

    {
        // 5. Full synthetic CDN delta + E2E: old translation installed -> ApplyGameUpdate restores
        // originals (keeping .apbak cache) -> built-in skipped -> clean skipped -> cached .apbak reused
        // with 0 CDN requests -> changed pack downloaded & verified -> manifest committed LAST ->
        // DetectLocalRevision sees new rev -> new translation installs.
        testgame::Synthetic oldFix;
        std::string err;
        CHECK_MSG(testgame::Build(testutil::Path(L"updater-e2e"), L"35107087", oldFix, err), err);
        const std::wstring stateDir = oldFix.root + L"\\state";
        const std::wstring backupsDir = oldFix.root + L"\\backups";
        const std::wstring stagingDir = oldFix.root + L"\\staging";
        const std::wstring gameDir = oldFix.gameDir;

        // Install old translation for 35107087 so install.json and .apbak originals exist.
        blueward::InstallPlan oldPlan;
        CHECK_MSG(blueward::BuildPlan(oldFix.manifest, gameDir, oldPlan, err), err);
        blueward::InstallOptions iopts;
        iopts.gameRunning = [] { return false; };
        blueward::InstallReport irep;
        std::wstring msg;
        CHECK_MSG(blueward::ApplyInstall(oldPlan, oldFix.zipPath, stagingDir + L"\\old", stateDir, backupsDir, iopts, irep, msg),
                  blueward::Narrow(msg));
        CHECK(blueward::HasInstallState(stateDir));

        // Prepare target 35381908 packs:
        // - builtinPack matches StreamingAssets\.res\default_package\hqqoy0ojvzpggukcf5m85w.r -> skipped
        // - cleanPack matches .res\default_package\BundleFiles\cleanpack1.r -> skipped
        // - cachedPack matches oldFix.before[2] (.res\default_package\BundleFiles\h3y7ujukwn9qbhoqhzkkg.r) -> reused from .apbak cache!
        // - changedPack is brand new -> downloaded from CDN!
        const std::string builtinBody = oldFix.before[4];
        const std::string cleanBody = "already-clean-bundle-content-xyz";
        const std::string cachedBody = oldFix.before[2];
        const std::string changedBody = "brand-new-35381908-bundle-payload-" + std::string(1024, 'N');
        const std::wstring cleanPath = gameDir + L"\\AzurPromiliaJP_Data\\.res\\default_package\\BundleFiles\\cleanpack1.r";
        CHECK(testutil::Write(cleanPath, cleanBody));

        // Remove cachedPack target? No, keep it patched by oldFix; after ApplyGameUpdate calls RestoreInstall
        // it would already match, so let's ALSO include cachedPack under a NEW filename to prove cache reuse with 0 CDN requests!
        const std::string cachedNewName = "cachedreuse1.r";
        const std::string cachedOldBody = oldFix.before[0];  // saved in originals\35107087\heqmts9lcjdvbupu0x2wpg.r.apbak
        const std::vector<blueward::YooAssetPackRecord> packs = {
            {"hqqoy0ojvzpggukcf5m85w.r", builtinBody.size(), 1, Crc32Of(builtinBody)},
            {"cleanpack1.r", cleanBody.size(), 1, Crc32Of(cleanBody)},
            {cachedNewName, cachedOldBody.size(), 1, Crc32Of(cachedOldBody)},
            {"newbundle353.r", changedBody.size(), 1, Crc32Of(changedBody)},
        };
        const std::string newMan = MakeYooManifest("ScriptableBuildPipeline", "default_package", "35381908", packs);
        std::string newManMd5;
        blueward::Md5String(newMan, newManMd5);

        std::vector<std::string> requestedPaths;
        loopback::Server cdn([&](const loopback::Request& req) {
            requestedPaths.push_back(req.Path());
            if (req.Path() == "/project-3/jp/windows/0release_default_package_35381908.bytes") {
                loopback::Reply r;
                r.body = newMan;
                r.contentType = "application/octet-stream";
                return r;
            }
            if (req.Path() == "/project-3/jp/windows/0release_default_package_35381908.hash") {
                loopback::Reply r;
                r.body = newManMd5;
                r.contentType = "text/plain";
                return r;
            }
            if (req.Path() == "/project-3/jp/windows/newbundle353.r") {
                return loopback::ServeBytes(req, changedBody);
            }
            loopback::Reply r;
            r.status = 404;
            return r;
        });

        blueward::UpstreamPatchInfo upstream;
        upstream.latestRevision = "35381908";
        upstream.packageRevisions["static_package"] = "3075915";
        upstream.packageRevisions["default_package"] = "35381908";
        upstream.cdnBase = cdn.Url("/project-3/");

        blueward::WinHttpClient http;
        blueward::GameUpdatePlan plan;
        std::atomic<bool> cancel{false};
        CHECK_MSG(blueward::PlanGameUpdate(http, gameDir, stateDir, stagingDir + L"\\upd", upstream, plan, cancel, nullptr, err), err);
        CHECK(!plan.majorClientUpdateRequired);
        CHECK(plan.skippedBuiltinCount == 1);
        CHECK(plan.skippedCleanCount == 1);
        CHECK(plan.reusedCacheCount == 1);
        CHECK(plan.reusedCacheBytes == cachedOldBody.size());
        CHECK(plan.downloadBytes == changedBody.size());

        blueward::GameUpdateOptions uopts;
        uopts.gameRunning = [] { return false; };
        uopts.cancel = &cancel;
        blueward::GameUpdateReport urep;
        std::string ucode;
        CHECK_MSG(blueward::ApplyGameUpdate(http, plan, stateDir, backupsDir, stagingDir + L"\\upd", uopts, urep, msg, &ucode),
                  blueward::Narrow(msg));
        CHECK(urep.cachedFiles == 1);
        CHECK(urep.downloadedFiles == 1);
        CHECK(urep.committedManifests == 1);

        // Zero network requests for builtin, clean, or cached .apbak pack!
        for (const std::string& p : requestedPaths) {
            CHECK(p.find("hqqoy0ojvzpggukcf5m85w.r") == std::string::npos);
            CHECK(p.find("cleanpack1.r") == std::string::npos);
            CHECK(p.find(cachedNewName) == std::string::npos);
        }
        // Restored old translation state cleared while .apbak cache survived!
        CHECK(!blueward::HasInstallState(stateDir));
        CHECK(testutil::Read(gameDir + L"\\AzurPromiliaJP_Data\\.res\\default_package\\BundleFiles\\cachedreuse1.r") == cachedOldBody);
        CHECK(testutil::Read(gameDir + L"\\AzurPromiliaJP_Data\\.res\\default_package\\BundleFiles\\newbundle353.r") == changedBody);
        CHECK(testutil::Read(oldFix.TargetPath(2)) == cachedBody);  // restored to vanilla before update

        // DetectLocalRevision sees the newly committed 35381908 manifest!
        const blueward::RevisionInfo afterRev = blueward::DetectLocalRevision(gameDir);
        CHECK(afterRev.valid && afterRev.revision == L"35381908");

        // Now install a new translation for 35381908 over the updated tree!
        testgame::Synthetic newFix;
        CHECK_MSG(testgame::Build(testutil::Path(L"updater-e2e-new"), L"35381908", newFix, err), err);
        // Align newFix targets with existing gameDir files.
        blueward::Manifest newManObj = newFix.manifest;
        for (std::size_t i = 0; i < newManObj.patch.files.size(); ++i) {
            const std::wstring target = testgame::TargetPath(gameDir, i);
            const std::string cur = testutil::Read(target);
            newManObj.patch.files[i].beforeSize = cur.size();
            blueward::Sha256String(cur, newManObj.patch.files[i].beforeSha256);
        }
        blueward::InstallPlan newPlan;
        CHECK_MSG(blueward::BuildPlan(newManObj, gameDir, newPlan, err), err);
        blueward::InstallReport newRep;
        CHECK_MSG(blueward::ApplyInstall(newPlan, newFix.zipPath, stagingDir + L"\\new", stateDir, backupsDir, iopts, newRep, msg),
                  blueward::Narrow(msg));
        CHECK(blueward::HasInstallState(stateDir));
        std::string instVer, instRev;
        CHECK(blueward::InstalledVersion(stateDir, instVer, nullptr, &instRev) && instRev == "35381908");

        // Cache pruning & ClearOriginalsCache: preserves active revision (35381908) and prev\.
        const std::wstring prevSentinel = blueward::PreviousRoot(stateDir) + L"\\old-ver\\keep.txt";
        CHECK(testutil::Write(prevSentinel, "keep"));
        blueward::OriginalEntry extraOld;
        extraOld.target = "AzurPromiliaJP_Data/.res/x/a.r";
        extraOld.stored = "3100000\\a.r.apbak";
        extraOld.revision = "3100000";
        extraOld.beforeSize = 4;
        extraOld.beforeSha256 = std::string(64, 'c');
        extraOld.storedAt = "2026-01-01T00:00:00Z";
        CHECK(testutil::Write(stateDir + L"\\originals\\3100000\\a.r.apbak", "1234"));
        CHECK(blueward::UpsertOriginal(stateDir, extraOld, err));

        CHECK(blueward::PruneOriginalsCache(stateDir, "35381908", 2, 2ull << 30));
        CHECK(!testutil::Exists(stateDir + L"\\originals\\3100000\\a.r.apbak"));
        CHECK(testutil::Exists(prevSentinel));

        const blueward::OriginalsCacheStats statsBefore = blueward::GetOriginalsCacheStats(stateDir);
        CHECK(statsBefore.fileCount > 0 && statsBefore.revisionCount == 2);

        CHECK(blueward::ClearOriginalsCache(stateDir, L"35381908", err));
        const blueward::OriginalsCacheStats statsAfter = blueward::GetOriginalsCacheStats(stateDir);
        CHECK(statsAfter.revisionCount == 1);  // active 35381908 preserved!
        CHECK(testutil::Exists(prevSentinel));
    }
}
