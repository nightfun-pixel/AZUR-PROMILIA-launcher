// Synthetic offline tests for repairing missing or corrupted schema-2 delta BundleFiles from the
// approved official JP CDN. No socket is opened: a fake HttpClient records every URL and serves
// bytes from memory. The existing GitHub repair path stays available as a fallback.

#include "check.h"
#include "helpers.h"
#include "synthetic.h"

#include <functional>
#include <atomic>
#include <string>
#include <vector>

#include "core/backup.h"
#include "core/fileio.h"
#include "core/http.h"
#include "core/installer.h"
#include "core/manifest.h"
#include "core/messages.h"
#include "core/text.h"

namespace {

class FakeHttp final : public blueward::HttpClient {
public:
    using Handler = std::function<void(const std::string& url, int& status, std::string& body)>;

    explicit FakeHttp(Handler handler = {}) : handler_(std::move(handler)) {}

    blueward::HttpResult Get(const std::string& url, const std::vector<blueward::HttpHeader>&,
                             const blueward::HeadersHandler& onHeaders,
                             const blueward::BodyHandler& onBody) override {
        requests.push_back(url);
        int status = 404;
        std::string body;
        if (handler_) handler_(url, status, body);
        blueward::HttpResult result;
        result.status = status;
        result.hasContentLength = true;
        result.contentLength = body.size();
        if (onHeaders && !onHeaders(result)) {
            result.error = "stopped by the caller";
            return result;
        }
        if (status == 200 && onBody && !body.empty()) {
            if (!onBody(body.data(), body.size())) {
                result.error = "stopped by the caller";
                return result;
            }
        }
        result.bodyBytes = body.size();
        result.completed = true;
        return result;
    }

    std::vector<std::string> requests;

private:
    Handler handler_;
};

std::string CdnUrl(const std::string& basename) {
    return std::string(blueward::kCdnRepairBaseUrl) + basename;
}

std::string GameCdnUrl(const std::string& relative) {
    return "https://launcher-pkg-azupro-jp.yo-star.com/AZUPRO_JP-1.0.2-game/" + relative;
}

std::string WithRepair(const std::string& document, const std::string& array) {
    const std::string anchor = "    \"files\": [";
    const std::size_t at = document.find(anchor);
    if (at == std::string::npos) return {};
    std::string out = document;
    out.insert(at, "    \"repair\": [" + array + "],\n");
    return out;
}

std::string RepairJson(const std::string& source, const std::string& url, const blueward::PatchFile& file) {
    return "{\"source\":\"" + source + "\",\"url\":\"" + url + "\",\"sha256\":\"" + file.beforeSha256 +
           "\",\"size\":" + std::to_string(file.beforeSize) + "}";
}

struct Fixture {
    testgame::Synthetic patch;
    blueward::InstallPlan plan;
    std::wstring root, state, backups;
    std::string error;

    bool Build(const std::wstring& name, const std::wstring& revision = L"3273853") {
        root = testutil::Path(name);
        error.clear();
        if (!testgame::BuildDelta(root, revision, patch, error)) return false;
        state = root + L"\\state";
        backups = root + L"\\backups";
        blueward::MakeDirs(state);
        blueward::MakeDirs(backups);
        return Rebuild();
    }

    bool Rebuild() {
        error.clear();
        blueward::InstallPlan fresh;
        if (!blueward::BuildPlan(patch.manifest, patch.gameDir, fresh, error)) return false;
        plan = std::move(fresh);
        return true;
    }

    const std::string& Target(std::size_t index) const { return patch.manifest.patch.files[index].target; }
    std::wstring Slot(std::size_t index) const {
        std::wstring slot;
        std::string why;
        blueward::OriginalsPath(state, patch.manifest.patch.resourceRevision, Target(index), slot, why);
        return slot;
    }
    bool Damage(std::size_t index, const std::string& bytes) { return testgame::Damage(patch.gameDir, index, bytes); }
    std::string Foreign(std::size_t index) const {
        std::string bytes = patch.before[index];
        bytes[bytes.size() / 2] = static_cast<char>(bytes[bytes.size() / 2] ^ 0x5A);
        return bytes;
    }
};

bool IndexHas(const std::wstring& state, const std::string& target) {
    std::vector<blueward::OriginalEntry> entries;
    blueward::ReadOriginalsIndex(state, entries);
    for (const blueward::OriginalEntry& entry : entries)
        if (_stricmp(entry.target.c_str(), target.c_str()) == 0) return true;
    return false;
}

bool HasAnyFile(const std::wstring& dir) {
    WIN32_FIND_DATAW data{};
    HANDLE find = FindFirstFileW((dir + L"\\*").c_str(), &data);
    if (find == INVALID_HANDLE_VALUE) return false;
    bool found = false;
    do {
        const std::wstring name = data.cFileName;
        if (name == L"." || name == L"..") continue;
        const std::wstring path = dir + L"\\" + name;
        if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            if (HasAnyFile(path)) found = true;
        } else {
            found = true;
        }
        if (found) break;
    } while (FindNextFileW(find, &data));
    FindClose(find);
    return found;
}

blueward::RunningProbe NotRunning() {
    return [] { return false; };
}

}  // namespace

void RunCdnRepairTests() {
    const std::string validUrl = CdnUrl("heqmts9lcjdvbupu0x2wpg.r");
    const std::string manifestBytesUrl = CdnUrl("0release_default_package_35620693.bytes");
    const std::string manifestHashUrl = CdnUrl("0release_default_package_35620693.hash");
    const std::string streamingTarget =
        "AzurPromiliaJP_Data/StreamingAssets/.res/static_package/6pq4a7hlp7zidu91dvvww.r";
    const std::string streamingUrl = GameCdnUrl(streamingTarget);
    const std::string resourcesUrl = GameCdnUrl("AzurPromiliaJP_Data/resources.assets");
    {
        // Strict URL allowlists for both official JP CDN hosts: exact HTTPS hosts, exact prefixes,
        // validated basenames/targets; no userinfo, port, query, fragment or traversal.
        std::string why;
        const std::string allowed[] = {validUrl, manifestBytesUrl, manifestHashUrl, streamingUrl, resourcesUrl};
        for (const std::string& url : allowed) {
            CHECK_MSG(blueward::IsAllowedCdnRepairUrl(url, why), url);
            CHECK_MSG(blueward::IsAllowedDownloadUrl(url, why), url);
            CHECK_MSG(blueward::IsAllowedRepairUrl(url, why), url);
            CHECK_MSG(blueward::IsAllowedUrl(url, why), url);
            CHECK_MSG(blueward::IsAllowedRedirectUrl(url, why), url);
        }
        const char* bad[] = {
            "http://pjs-static.azurpromilia.jp/project-3/jp/windows/heqmts9lcjdvbupu0x2wpg.r",
            "https://pjs-static.azurpromilia.jp.evil/project-3/jp/windows/heqmts9lcjdvbupu0x2wpg.r",
            "https://pjs-static-back.azurpromilia.jp/project-3/jp/windows/heqmts9lcjdvbupu0x2wpg.r",
            "https://user:pass@pjs-static.azurpromilia.jp/project-3/jp/windows/heqmts9lcjdvbupu0x2wpg.r",
            "https://pjs-static.azurpromilia.jp:444/project-3/jp/windows/heqmts9lcjdvbupu0x2wpg.r",
            "https://pjs-static.azurpromilia.jp/project-3/jp/windows/heqmts9lcjdvbupu0x2wpg.r?x=1",
            "https://pjs-static.azurpromilia.jp/project-3/jp/windows/heqmts9lcjdvbupu0x2wpg.r#frag",
            "https://pjs-static.azurpromilia.jp/project-3/jp/windows/../heqmts9lcjdvbupu0x2wpg.r",
            "https://pjs-static.azurpromilia.jp/project-3/jp/windows/sub/heqmts9lcjdvbupu0x2wpg.r",
            "https://pjs-static.azurpromilia.jp/project-3/jp/other/heqmts9lcjdvbupu0x2wpg.r",
            "https://pjs-static.azurpromilia.jp/project-3/jp/windows/ABC.r",
            "https://pjs-static.azurpromilia.jp/project-3/jp/windows/bad-name.r",
            "https://pjs-static.azurpromilia.jp/project-3/jp/windows/a.r.bak",
            "https://pjs-static.azurpromilia.jp/project-3/jp/windows/a.part",
            "https://pjs-static.azurpromilia.jp/project-3/jp/windows/a%2er",
            "https://pjs-static.azurpromilia.jp/project-3/jp/windows/a/.r",
            "https://pjs-static.azurpromilia.jp/project-3/jp/windows/0release_default_package_.bytes",
            "https://pjs-static.azurpromilia.jp/project-3/jp/windows/0release_default_package_abc.bytes",
            "https://pjs-static.azurpromilia.jp/project-3/jp/windows/0release_default_package_35620693.txt",
            "https://pjs-static.azurpromilia.jp/project-3/jp/windows/0release_default_package_35620693.bytes/x",
            "https://pjs-static.azurpromilia.jp/project-3/jp/windows/0release_default_package_35620693.bytes?x=1",
            "https://pjs-static.azurpromilia.jp/project-3/jp/windows/0Release_default_package_35620693.bytes",
            "http://launcher-pkg-azupro-jp.yo-star.com/AZUPRO_JP-1.0.2-game/AzurPromiliaJP_Data/resources.assets",
            "https://launcher-pkg-azupro-jp.yo-star.com.evil/AZUPRO_JP-1.0.2-game/AzurPromiliaJP_Data/resources.assets",
            "https://launcher-pkg-azupro-jp.yo-star.com.evil.com/AZUPRO_JP-1.0.2-game/AzurPromiliaJP_Data/resources.assets",
            "https://launcher-pkg-back.yo-star.com/AZUPRO_JP-1.0.2-game/AzurPromiliaJP_Data/resources.assets",
            "https://user:pass@launcher-pkg-azupro-jp.yo-star.com/AZUPRO_JP-1.0.2-game/AzurPromiliaJP_Data/resources.assets",
            "https://launcher-pkg-azupro-jp.yo-star.com:444/AZUPRO_JP-1.0.2-game/AzurPromiliaJP_Data/resources.assets",
            "https://launcher-pkg-azupro-jp.yo-star.com./AZUPRO_JP-1.0.2-game/AzurPromiliaJP_Data/resources.assets",
            "https://launcher-pkg-azupro-jp.yo-star.com/AZUPRO_JP-1.0.2-game/AzurPromiliaJP_Data/resources.assets?x=1",
            "https://launcher-pkg-azupro-jp.yo-star.com/AZUPRO_JP-1.0.2-game/AzurPromiliaJP_Data/resources.assets#frag",
            "https://launcher-pkg-azupro-jp.yo-star.com/AZUPRO_JP-1.0.1-game/AzurPromiliaJP_Data/resources.assets",
            "https://launcher-pkg-azupro-jp.yo-star.com/AZUPRO_JP-1.0.2-game/AzurPromiliaJP_Data/resources.assets.bak",
            "https://launcher-pkg-azupro-jp.yo-star.com/AZUPRO_JP-1.0.2-game/AzurPromiliaJP_Data/resources.assets/x",
            "https://launcher-pkg-azupro-jp.yo-star.com/AZUPRO_JP-1.0.2-game/resources.assets",
            "https://launcher-pkg-azupro-jp.yo-star.com/AZUPRO_JP-1.0.2-game/AzurPromiliaJP_Data/Resources.assets",
            "https://launcher-pkg-azupro-jp.yo-star.com/AZUPRO_JP-1.0.2-game/AzurPromiliaJP_Data/resources%2eassets",
            "https://launcher-pkg-azupro-jp.yo-star.com/AZUPRO_JP-1.0.2-game/AzurPromiliaJP_Data/StreamingAssets/.res/default_package/../x.r",
            "https://launcher-pkg-azupro-jp.yo-star.com/AZUPRO_JP-1.0.2-game/AzurPromiliaJP_Data/StreamingAssets/.res/default_package/bad-name.r",
            "https://launcher-pkg-azupro-jp.yo-star.com/AZUPRO_JP-1.0.2-game/AzurPromiliaJP_Data/StreamingAssets/.res/default_package/x.R",
            "https://launcher-pkg-azupro-jp.yo-star.com/AZUPRO_JP-1.0.2-game/AzurPromiliaJP_Data/StreamingAssets/.res/default_package/x.bytes",
            "https://launcher-pkg-azupro-jp.yo-star.com/AZUPRO_JP-1.0.2-game/AzurPromiliaJP_Data/StreamingAssets/.res/default_package/sub/x.r",
            "https://launcher-pkg-azupro-jp.yo-star.com/AZUPRO_JP-1.0.2-game/AzurPromiliaJP_Data/StreamingAssets/.res/Default_package/x.r",
            "https://launcher-pkg-azupro-jp.yo-star.com/AZUPRO_JP-1.0.2-game/AzurPromiliaJP_Data/.res/default_package/ManifestFiles/0release_default_package_35620693.bytes",
            "https://launcher-pkg-azupro-jp.yo-star.com/AZUPRO_JP-1.0.2-game/AzurPromiliaJP_Data/.res/default_package/BundleFiles/heqmts9lcjdvbupu0x2wpg.r",
        };
        for (const char* url : bad) {
            CHECK_MSG(!blueward::IsAllowedCdnRepairUrl(url, why), url);
            CHECK_MSG(!blueward::IsAllowedRepairUrl(url, why), url);
            CHECK_MSG(!blueward::IsAllowedDownloadUrl(url, why), url);
        }
        CHECK(!blueward::IsAllowedRedirectUrl("https://pjs-static.azurpromilia.jp/evil/heqmts9lcjdvbupu0x2wpg.r", why));
        CHECK(!blueward::IsAllowedRedirectUrl("https://pjs-static-back.azurpromilia.jp/project-3/jp/windows/heqmts9lcjdvbupu0x2wpg.r", why));
        CHECK(!blueward::IsAllowedRedirectUrl(GameCdnUrl("AzurPromiliaJP_Data/resources.assets.bak"), why));

        // BundleFiles targets keep the pjs-static basename URL.
        CHECK(blueward::CdnRepairUrlForTarget("AzurPromiliaJP_Data/.res/default_package/BundleFiles/heqmts9lcjdvbupu0x2wpg.r") ==
              validUrl);
        CHECK(blueward::CdnRepairUrlForTarget("AzurPromiliaJP_Data/.res/raw_base_package/BundleFiles/abc123.r") ==
              CdnUrl("abc123.r"));
        CHECK(blueward::CdnRepairUrlForTarget(
                  "AzurPromiliaJP_Data/.res/raw_base_package/BundleFiles/futodiwdymk1u5kszj6w.r") ==
              CdnUrl("futodiwdymk1u5kszj6w.r"));
        CHECK(blueward::CdnRepairUrlForTarget(
                  "AzurPromiliaJP_Data/.res/raw_streaming_package/BundleFiles/sftfl1t09wdbld0ftsz5eq.r") ==
              CdnUrl("sftfl1t09wdbld0ftsz5eq.r"));
        CHECK(blueward::CdnRepairUrlForTarget("AzurPromiliaJP_Data/.res/default_package/BundleFiles/bad-name.r").empty());
        CHECK(blueward::CdnRepairUrlForTarget("AzurPromiliaJP_Data/.res/default_package/BundleFiles/../x.r").empty());
        CHECK(blueward::CdnRepairUrlForTarget("AzurPromiliaJP_Data/.res/default_package/BundleFiles/x.R").empty());

        // The seven 35620693 StreamingAssets targets use the 1.0.2 game CDN with the full target path.
        const char* streamingTargets[] = {
            "AzurPromiliaJP_Data/StreamingAssets/.res/static_package/6pq4a7hlp7zidu91dvvww.r",
            "AzurPromiliaJP_Data/StreamingAssets/.res/default_package/hqqoy0ojvzpggukcf5m85w.r",
            "AzurPromiliaJP_Data/StreamingAssets/.res/default_package/xlpsyuxnoz1cjmawi1wcxa.r",
            "AzurPromiliaJP_Data/StreamingAssets/.res/default_package/awcxxitzquckttvmx0c5q.r",
            "AzurPromiliaJP_Data/StreamingAssets/.res/default_package/xyqjdcxirj4zgne0y168pw.r",
            "AzurPromiliaJP_Data/StreamingAssets/.res/default_package/gczjhnfj9z7e1aaeuqi7w.r",
            "AzurPromiliaJP_Data/StreamingAssets/.res/raw_base_package/d9jsxkzoc1iwlhbq0yow.r",
        };
        for (const char* target : streamingTargets) {
            const std::string expected = GameCdnUrl(target);
            CHECK_MSG(blueward::CdnRepairUrlForTarget(target) == expected, target);
            CHECK_MSG(blueward::IsAllowedCdnRepairUrl(expected, why), expected);
            CHECK_MSG(blueward::IsAllowedRepairUrl(expected, why), expected);
        }
        CHECK(blueward::CdnRepairUrlForTarget("AzurPromiliaJP_Data/resources.assets") == resourcesUrl);
        CHECK(blueward::IsAllowedCdnRepairUrl(resourcesUrl, why));
        CHECK(blueward::IsAllowedRepairUrl(resourcesUrl, why));

        const std::string manifestBytesTarget =
            "AzurPromiliaJP_Data/.res/default_package/ManifestFiles/0release_default_package_35620693.bytes";
        const std::string manifestHashTarget =
            "AzurPromiliaJP_Data/.res/default_package/ManifestFiles/0release_default_package_35620693.hash";
        CHECK(blueward::CdnRepairUrlForTarget(manifestBytesTarget) == manifestBytesUrl);
        CHECK(blueward::CdnRepairUrlForTarget(manifestHashTarget) == manifestHashUrl);
        CHECK(blueward::IsAllowedCdnRepairUrl(manifestBytesUrl, why));
        CHECK(blueward::IsAllowedCdnRepairUrl(manifestHashUrl, why));
        CHECK(blueward::IsAllowedRepairUrl(manifestBytesUrl, why));
        CHECK(blueward::IsAllowedRepairUrl(manifestHashUrl, why));

        const char* badTargets[] = {
            "AzurPromiliaJP_Data/StreamingAssets/.res/static_package/6pq4a7hlp7zidu91dvvww.R",
            "AzurPromiliaJP_Data/StreamingAssets/.res/static_package/6pq4a7hlp7zidu91dvvww.r.bak",
            "AzurPromiliaJP_Data/StreamingAssets/.res/../x.r",
            "AzurPromiliaJP_Data/StreamingAssets/.res/default_package/../x.r",
            "AzurPromiliaJP_Data/StreamingAssets/.res/default_package/sub/x.r",
            "AzurPromiliaJP_Data/StreamingAssets/.res//x.r",
            "AzurPromiliaJP_Data/StreamingAssets/.res/Default_package/x.r",
            "AzurPromiliaJP_Data/StreamingAssets/.res/default-package/x.r",
            "AzurPromiliaJP_Data/StreamingAssets/.res/default_package/bad-name.r",
            "AzurPromiliaJP_Data/StreamingAssets/.res/default_package/",
            "AzurPromiliaJP_Data/StreamingAssets/.res/default_package/x.bytes",
            "AzurPromiliaJP_Data/StreamingAssets/.res/default_package/x.r?x=1",
            "StreamingAssets/.res/default_package/x.r",
            "AzurPromiliaJP_Data/resources.assets.bak",
            "AzurPromiliaJP_Data/resources.assets/",
            "AzurPromiliaJP_Data/resources.assets/x",
            "AzurPromiliaJP_Data/Resources.assets",
            "AzurPromiliaJP_Data/resources.assets?x=1",
            "resources.assets",
            "AzurPromiliaJP_Data/.res/default_package/ManifestFiles/0release_default_package_.bytes",
            "AzurPromiliaJP_Data/.res/default_package/ManifestFiles/0release_default_package_3562069a.bytes",
            "AzurPromiliaJP_Data/.res/default_package/ManifestFiles/0release_default_package_35620693.txt",
            "AzurPromiliaJP_Data/.res/default_package/ManifestFiles/0release_default_package_35620693.bytes/x",
            "AzurPromiliaJP_Data/.res/default_package/ManifestFiles/sub/0release_default_package_35620693.bytes",
            "AzurPromiliaJP_Data/.res/raw_base_package/ManifestFiles/0release_default_package_35620693.bytes",
            "AzurPromiliaJP_Data/.res/default_package/ManifestFiles/0Release_default_package_35620693.bytes",
            "AzurPromiliaJP_Data/.res/default_package/ManifestFiles/0release_default_package_-1.bytes",
            "AzurPromiliaJP_Data/.res/default_package/ManifestFiles/0release_default_package_35620693.bytes?x=1",
        };
        for (const char* target : badTargets) {
            CHECK_MSG(blueward::CdnRepairUrlForTarget(target).empty(), target);
        }
    }
    {
        // BuildPlan derives CDN repair entries for all schema-2 targets whose installed revision
        // matches the manifest: delta BundleFiles use pjs-static; built-in StreamingAssets use the
        // 1.0.2 game CDN.
        Fixture fixture;
        CHECK_MSG(fixture.Build(L"cdn-plan"), fixture.error);
        CHECK(fixture.plan.schema == 2);
        CHECK(fixture.plan.cdnRepair.size() == 5);
        for (std::size_t i = 0; i < 5; ++i) {
            const blueward::RepairEntry* entry = blueward::FindRepair(fixture.plan, fixture.plan.files[i].source);
            CHECK(entry != nullptr);
            if (entry) {
                CHECK(entry->url == blueward::CdnRepairUrlForTarget(fixture.Target(i)));
                CHECK(!entry->url.empty());
                if (i < 3) {
                    CHECK(entry->url.rfind(blueward::kCdnRepairBaseUrl, 0) == 0);
                } else {
                    CHECK(entry->url.rfind("https://launcher-pkg-azupro-jp.yo-star.com/AZUPRO_JP-1.0.2-game/", 0) == 0);
                }
                CHECK(entry->sha256 == fixture.plan.files[i].beforeSha256);
                CHECK(entry->size == fixture.plan.files[i].beforeSize);
            }
        }

        // A mismatched installed revision disables CDN repair entirely.
        Fixture mismatch;
        CHECK_MSG(mismatch.Build(L"cdn-plan-mismatch"), mismatch.error);
        mismatch.patch.manifest.patch.resourceRevision = "9999999";
        CHECK_MSG(mismatch.Rebuild(), mismatch.error);
        CHECK(mismatch.plan.cdnRepair.empty());
        CHECK(blueward::FindRepair(mismatch.plan, mismatch.plan.files[0].source) == nullptr);
        CHECK(mismatch.Damage(0, mismatch.Foreign(0)));
        const blueward::GateSummary blocked = blueward::CheckBeforeDetailed(mismatch.plan, mismatch.state);
        CHECK(blocked.result == blueward::GateResult::NeedsRestore);
        CHECK(blocked.code == "E_VERSION_BEFORE");
        CHECK(blocked.nonRepairableCount == 1);
        CHECK(blocked.remoteRepairableCount == 0);
    }
    {
        // The parser accepts an explicit schema-2 CDN repair URL only when it is exactly the
        // payload's own derived target URL; schema 1 and mismatched or arbitrary URLs are refused.
        Fixture fixture;
        CHECK_MSG(fixture.Build(L"cdn-manifest"), fixture.error);
        const std::string document = testgame::SerializeManifest(fixture.patch.manifest);
        const blueward::PatchFile& file = fixture.patch.manifest.patch.files[0];
        const std::string goodUrl = blueward::CdnRepairUrlForTarget(file.target);
        CHECK(!goodUrl.empty());
        blueward::Manifest parsed;
        std::string error, code;
        CHECK_MSG(blueward::ParseManifest(WithRepair(document, RepairJson(file.source, goodUrl, file)), parsed, error, &code), error);
        CHECK(parsed.patch.repair.size() == 1);
        if (!parsed.patch.repair.empty()) CHECK(parsed.patch.repair[0].url == goodUrl);

        const std::string otherUrl = blueward::CdnRepairUrlForTarget(fixture.patch.manifest.patch.files[1].target);
        code.clear();
        error.clear();
        CHECK(!blueward::ParseManifest(WithRepair(document, RepairJson(file.source, otherUrl, file)), parsed, error, &code));
        CHECK(code == "E_MANIFEST_REPAIR");

        const blueward::PatchFile& streaming = fixture.patch.manifest.patch.files[3];
        const std::string streamingUrl = blueward::CdnRepairUrlForTarget(streaming.target);
        CHECK(streamingUrl.rfind("https://launcher-pkg-azupro-jp.yo-star.com/AZUPRO_JP-1.0.2-game/", 0) == 0);
        code.clear();
        error.clear();
        CHECK_MSG(blueward::ParseManifest(WithRepair(document, RepairJson(streaming.source, streamingUrl, streaming)),
                                          parsed, error, &code),
                  error);

        const std::string oldPjsStreaming =
            "https://pjs-static.azurpromilia.jp/project-3/jp/windows/6pq4a7hlp7zidu91dvvww.r";
        code.clear();
        error.clear();
        CHECK(!blueward::ParseManifest(
            WithRepair(document, RepairJson(streaming.source, oldPjsStreaming, streaming)), parsed, error, &code));
        CHECK(code == "E_MANIFEST_REPAIR");

        const std::string arbitraryStreaming =
            GameCdnUrl("AzurPromiliaJP_Data/StreamingAssets/.res/default_package/not-a-target.r");
        code.clear();
        error.clear();
        CHECK(!blueward::ParseManifest(
            WithRepair(document, RepairJson(streaming.source, arbitraryStreaming, streaming)), parsed, error, &code));
        CHECK(code == "E_MANIFEST_REPAIR");

        // A schema-2 repair entry for a default ManifestFiles target accepts only its pjs-static
        // basename URL.
        blueward::Manifest manifestCopy = fixture.patch.manifest;
        manifestCopy.patch.files[0].target =
            "AzurPromiliaJP_Data/.res/default_package/ManifestFiles/0release_default_package_35620693.bytes";
        const std::string manifestDoc = testgame::SerializeManifest(manifestCopy);
        const std::string manifestFileUrl = blueward::CdnRepairUrlForTarget(manifestCopy.patch.files[0].target);
        CHECK(!manifestFileUrl.empty());
        code.clear();
        error.clear();
        CHECK_MSG(blueward::ParseManifest(
                      WithRepair(manifestDoc, RepairJson(file.source, manifestFileUrl, file)), parsed, error, &code),
                  error);
        const std::string arbitraryManifestUrl = CdnUrl("0release_default_package_99999999.bytes");
        code.clear();
        error.clear();
        CHECK(!blueward::ParseManifest(
            WithRepair(manifestDoc, RepairJson(file.source, arbitraryManifestUrl, file)), parsed, error, &code));
        CHECK(code == "E_MANIFEST_REPAIR");

        Fixture schema1;
        schema1.root = testutil::Path(L"cdn-manifest-schema1");
        CHECK(testgame::Build(schema1.root, L"3273853", schema1.patch, schema1.error));
        const std::string doc1 = testgame::SerializeManifest(schema1.patch.manifest);
        const blueward::PatchFile& file1 = schema1.patch.manifest.patch.files[0];
        const std::string url1 = blueward::CdnRepairUrlForTarget(file1.target);
        CHECK(!url1.empty());
        code.clear();
        error.clear();
        CHECK(!blueward::ParseManifest(WithRepair(doc1, RepairJson(file1.source, url1, file1)), parsed, error, &code));
        CHECK(code == "E_MANIFEST_REPAIR");
    }
    {
        // A missing delta BundleFile becomes a repairable target, downloads from the derived CDN
        // URL, verifies before_sha256/size, writes the backup and creates the target atomically.
        // An unrelated fixed-name .part and an active game TempFiles .part are left untouched.
        Fixture fixture;
        CHECK_MSG(fixture.Build(L"cdn-missing"), fixture.error);
        const std::size_t index = 1;
        const std::string source = fixture.patch.manifest.patch.files[index].source;
        const std::string expectedUrl = blueward::CdnRepairUrlForTarget(fixture.Target(index));
        CHECK(blueward::RemoveFile(fixture.patch.TargetPath(index)));

        const std::wstring activeOldPart = fixture.state + L"\\repair-" + blueward::Widen(source) + L".part";
        const std::wstring gamePart =
            fixture.patch.gameDir + L"\\AzurPromiliaJP_Data\\.res\\raw_base_package\\TempFiles\\active.r.part";
        CHECK(testutil::Write(activeOldPart, "old-active"));
        CHECK(testutil::Write(gamePart, "game-download"));

        FakeHttp http([&](const std::string& url, int& status, std::string& body) {
            if (url == expectedUrl) {
                status = 200;
                body = fixture.patch.before[index];
            } else {
                status = 404;
            }
        });
        const blueward::GateSummary summary = blueward::CheckBeforeDetailed(fixture.plan, fixture.state);
        CHECK(summary.result == blueward::GateResult::NeedsRestore);
        CHECK(summary.code == "E_VERSION_BEFORE_REPAIRABLE");
        CHECK(summary.missingCount == 1);
        CHECK(summary.unfixableMissingCount == 0);
        CHECK(summary.remoteRepairableCount >= 1);
        CHECK(summary.remoteRepairIndices.size() == 1 && summary.remoteRepairIndices[0] == index);
        CHECK(summary.states.size() > index && summary.states[index] == blueward::TargetState::Unknown);
        CHECK(summary.detail.find(blueward::BaseName(fixture.patch.TargetPath(index))) != std::wstring::npos);
        CHECK(summary.detail.find(L"Скачать оригинал") != std::wstring::npos);
        std::wstring simpleDetail;
        std::string simpleCode;
        CHECK(blueward::CheckBefore(fixture.plan, fixture.state, simpleDetail, &simpleCode) ==
              blueward::GateResult::NeedsRestore);
        CHECK(simpleCode == "E_VERSION_BEFORE_REPAIRABLE");

        std::atomic<bool> cancel{false};
        blueward::BatchRepairReport report;
        std::wstring message;
        std::string code;
        CHECK_MSG(blueward::RepairBatch(fixture.plan, summary, fixture.state, fixture.backups, http, {}, cancel, report, message,
                                        &code, NotRunning()),
                  blueward::Narrow(message));
        CHECK(code.empty());
        CHECK(report.remoteRepaired == 1);
        CHECK(report.unfixable == 0);
        CHECK(http.requests.size() == 1 && http.requests[0] == expectedUrl);
        CHECK(testutil::Read(fixture.patch.TargetPath(index)) == fixture.patch.before[index]);
        CHECK(testutil::Read(fixture.Slot(index)) == fixture.patch.before[index]);
        CHECK(IndexHas(fixture.state, fixture.Target(index)));
        CHECK(testutil::Read(activeOldPart) == "old-active");
        CHECK(testutil::Read(gamePart) == "game-download");
        CHECK(blueward::CheckBeforeDetailed(fixture.plan, fixture.state).result == blueward::GateResult::Ok);
        CHECK(blueward::CheckBefore(fixture.plan, fixture.state, simpleDetail, &simpleCode) == blueward::GateResult::Ok);
    }
    {
        // A corrupted target is repaired directly through RepairFile from the CDN.
        Fixture fixture;
        CHECK_MSG(fixture.Build(L"cdn-corrupt"), fixture.error);
        const std::size_t index = 2;
        const std::string expectedUrl = blueward::CdnRepairUrlForTarget(fixture.Target(index));
        CHECK(fixture.Damage(index, fixture.Foreign(index)));
        FakeHttp http([&](const std::string& url, int& status, std::string& body) {
            if (url == expectedUrl) {
                status = 200;
                body = fixture.patch.before[index];
            } else {
                status = 404;
            }
        });
        const blueward::GateSummary summary = blueward::CheckBeforeDetailed(fixture.plan, fixture.state);
        CHECK(summary.result == blueward::GateResult::NeedsRestore);
        CHECK(summary.code == "E_VERSION_BEFORE_REPAIRABLE");
        CHECK(summary.remoteRepairableCount == 1);
        std::atomic<bool> cancel{false};
        std::wstring message;
        std::string code;
        CHECK_MSG(blueward::RepairFile(fixture.plan, fixture.plan.files[index], fixture.state, fixture.backups, http, {}, cancel,
                                       message, &code, NotRunning()),
                  blueward::Narrow(message));
        CHECK(code.empty());
        CHECK(testutil::Read(fixture.patch.TargetPath(index)) == fixture.patch.before[index]);
        CHECK(testutil::Read(fixture.Slot(index)) == fixture.patch.before[index]);
        CHECK(http.requests.size() == 1 && http.requests[0] == expectedUrl);
    }
    {
        // A bad hash and a short body are distinct refusals; nothing is left in the target, slot or
        // state folder and no temporary .part survives.
        for (int mode = 0; mode < 2; ++mode) {
            Fixture fixture;
            CHECK_MSG(fixture.Build(mode == 0 ? L"cdn-hash" : L"cdn-size"), fixture.error);
            const std::size_t index = 0;
            CHECK(blueward::RemoveFile(fixture.patch.TargetPath(index)));
            const std::string expectedUrl = blueward::CdnRepairUrlForTarget(fixture.Target(index));
            FakeHttp http([&](const std::string& url, int& status, std::string& body) {
                if (url != expectedUrl) {
                    status = 404;
                    return;
                }
                status = 200;
                body = fixture.patch.before[index];
                if (mode == 0) {
                    body[body.size() / 2] = static_cast<char>(body[body.size() / 2] ^ 0x5A);
                } else {
                    body.resize(body.size() - 1);
                }
            });
            std::atomic<bool> cancel{false};
            std::wstring message;
            std::string code;
            CHECK(!blueward::RepairFile(fixture.plan, fixture.plan.files[index], fixture.state, fixture.backups, http, {}, cancel,
                                        message, &code, NotRunning()));
            CHECK_MSG(code == (mode == 0 ? "E_REPAIR_HASH" : "E_REPAIR_SIZE"), code);
            CHECK(!testutil::Exists(fixture.patch.TargetPath(index)));
            CHECK(!testutil::Exists(fixture.Slot(index)));
            CHECK(!IndexHas(fixture.state, fixture.Target(index)));
            CHECK(!HasAnyFile(fixture.state));
        }
    }
    {
        // Existing GitHub repair entry is preserved as fallback: CDN is tried first, a failed CDN
        // attempt falls back to GitHub, and a healthy CDN never touches GitHub.
        Fixture fallback;
        CHECK_MSG(fallback.Build(L"cdn-fallback"), fallback.error);
        const std::size_t index = 1;
        blueward::PatchFile& file = fallback.patch.manifest.patch.files[index];
        blueward::RepairEntry github;
        github.source = file.source;
        github.url = "https://github.com/nightfun-pixel/ap-launcher/releases/download/repair-3273853/" + file.source;
        github.sha256 = file.beforeSha256;
        github.size = file.beforeSize;
        fallback.patch.manifest.patch.repair.push_back(github);
        CHECK_MSG(fallback.Rebuild(), fallback.error);
        const std::string expectedCdn = blueward::CdnRepairUrlForTarget(fallback.Target(index));
        const blueward::RepairEntry* preferred = blueward::FindRepair(fallback.plan, file.source);
        CHECK(preferred != nullptr);
        if (preferred) CHECK(preferred->url == expectedCdn);
        CHECK(blueward::RemoveFile(fallback.patch.TargetPath(index)));
        FakeHttp http([&](const std::string& url, int& status, std::string& body) {
            if (url == expectedCdn) {
                status = 404;
            } else if (url == github.url) {
                status = 200;
                body = fallback.patch.before[index];
            } else {
                status = 404;
            }
        });
        std::atomic<bool> cancel{false};
        std::wstring message;
        std::string code;
        CHECK_MSG(blueward::RepairFile(fallback.plan, fallback.plan.files[index], fallback.state, fallback.backups, http, {},
                                       cancel, message, &code, NotRunning()),
                  blueward::Narrow(message));
        CHECK(code.empty());
        CHECK(http.requests.size() == 2);
        if (http.requests.size() == 2) {
            CHECK(http.requests[0] == expectedCdn);
            CHECK(http.requests[1] == github.url);
        }
        CHECK(testutil::Read(fallback.patch.TargetPath(index)) == fallback.patch.before[index]);

        Fixture preferCdn;
        CHECK_MSG(preferCdn.Build(L"cdn-preferred"), preferCdn.error);
        const std::size_t pIndex = 1;
        blueward::PatchFile& pFile = preferCdn.patch.manifest.patch.files[pIndex];
        blueward::RepairEntry pGithub;
        pGithub.source = pFile.source;
        pGithub.url = "https://github.com/nightfun-pixel/ap-launcher/releases/download/repair-3273853/" + pFile.source;
        pGithub.sha256 = pFile.beforeSha256;
        pGithub.size = pFile.beforeSize;
        preferCdn.patch.manifest.patch.repair.push_back(pGithub);
        CHECK_MSG(preferCdn.Rebuild(), preferCdn.error);
        CHECK(preferCdn.Damage(pIndex, preferCdn.Foreign(pIndex)));
        const std::string pCdn = blueward::CdnRepairUrlForTarget(preferCdn.Target(pIndex));
        FakeHttp pHttp([&](const std::string& url, int& status, std::string& body) {
            if (url == pCdn) {
                status = 200;
                body = preferCdn.patch.before[pIndex];
            } else {
                status = 500;
            }
        });
        CHECK_MSG(blueward::RepairFile(preferCdn.plan, preferCdn.plan.files[pIndex], preferCdn.state, preferCdn.backups, pHttp,
                                       {}, cancel, message, &code, NotRunning()),
                  blueward::Narrow(message));
        CHECK(code.empty());
        CHECK(pHttp.requests.size() == 1 && pHttp.requests[0] == pCdn);
        CHECK(testutil::Read(preferCdn.patch.TargetPath(pIndex)) == preferCdn.patch.before[pIndex]);
    }
    {
        // A running game refuses before any HTTP request or write.
        Fixture running;
        CHECK_MSG(running.Build(L"cdn-running"), running.error);
        CHECK(blueward::RemoveFile(running.patch.TargetPath(0)));
        FakeHttp http([&](const std::string&, int& status, std::string&) { status = 500; });
        std::atomic<bool> cancel{false};
        std::wstring message;
        std::string code;
        CHECK(!blueward::RepairFile(running.plan, running.plan.files[0], running.state, running.backups, http, {}, cancel,
                                    message, &code, [] { return true; }));
        CHECK(code == "E_GAME_RUNNING");
        CHECK(http.requests.empty());
        CHECK(!testutil::Exists(running.patch.TargetPath(0)));
        CHECK(!HasAnyFile(running.state));

        const blueward::GateSummary summary = blueward::CheckBeforeDetailed(running.plan, running.state);
        blueward::BatchRepairReport report;
        CHECK(!blueward::RepairBatch(running.plan, summary, running.state, running.backups, http, {}, cancel, report, message,
                                     &code, [] { return true; }));
        CHECK(code == "E_GAME_RUNNING");
        CHECK(http.requests.empty());
    }
    {
        // A missing built-in StreamingAssets payload is repairable from the 1.0.2 game CDN.
        Fixture builtin;
        CHECK_MSG(builtin.Build(L"cdn-builtin-missing"), builtin.error);
        const std::size_t builtinIndex = 3;
        const std::string expectedUrl = blueward::CdnRepairUrlForTarget(builtin.Target(builtinIndex));
        CHECK(expectedUrl.rfind("https://launcher-pkg-azupro-jp.yo-star.com/AZUPRO_JP-1.0.2-game/", 0) == 0);
        CHECK(blueward::RemoveFile(builtin.patch.TargetPath(builtinIndex)));
        CHECK(!testutil::Exists(builtin.patch.TargetPath(builtinIndex)));
        FakeHttp http([&](const std::string& url, int& status, std::string& body) {
            if (url == expectedUrl) {
                status = 200;
                body = builtin.patch.before[builtinIndex];
            } else {
                status = 404;
            }
        });
        const blueward::GateSummary builtinSummary = blueward::CheckBeforeDetailed(builtin.plan, builtin.state);
        CHECK(builtinSummary.result == blueward::GateResult::NeedsRestore);
        CHECK(builtinSummary.code == "E_VERSION_BEFORE_REPAIRABLE");
        CHECK(builtinSummary.missingCount == 1);
        CHECK(builtinSummary.unfixableMissingCount == 0);
        CHECK(builtinSummary.remoteRepairableCount == 1);
        CHECK(builtinSummary.remoteRepairIndices.size() == 1 && builtinSummary.remoteRepairIndices[0] == builtinIndex);
        std::atomic<bool> cancel{false};
        std::wstring message;
        std::string code;
        CHECK_MSG(blueward::RepairFile(builtin.plan, builtin.plan.files[builtinIndex], builtin.state, builtin.backups, http, {},
                                       cancel, message, &code, NotRunning()),
                  blueward::Narrow(message));
        CHECK(code.empty());
        CHECK(http.requests.size() == 1 && http.requests[0] == expectedUrl);
        CHECK(testutil::Read(builtin.patch.TargetPath(builtinIndex)) == builtin.patch.before[builtinIndex]);
        CHECK(blueward::CheckBeforeDetailed(builtin.plan, builtin.state).result == blueward::GateResult::Ok);
    }
}
