// The old-launcher compatibility test.  This executable links the real BLUEWARD 0.1.9 parser and
// feed (tests/old/, copied from tag launcher-v0.1.9) and the documents a release publishes
// (tests/manifest_documents.h).  It answers one question: when r16 carries 29 payloads, does a
// launcher that people already have still see the update to 0.1.11?
//
// It is a separate executable because the old parser defines blueward::ParseManifest and
// blueward::FetchFeed exactly like the current one; two copies of a symbol cannot share a link.

#include "check.h"
#include "loopback.h"
#include "manifest_documents.h"

#include <cstdio>
#include <string>
#include <vector>

#include "core/http.h"
#include "old/feed_v019.h"

int g_checks = 0;
int g_failures = 0;
std::wstring g_tempRoot;

namespace {

// 0.1.9 and 0.1.10 self_update.cpp: `ShouldUpdate` is CompareVersions(latest.version, current) > 0.
bool ShouldUpdate019(const std::string& current, const blueward::LauncherInfo& latest) {
    return blueward::CompareVersions(latest.version, current) > 0;
}

std::size_t CountV2(const std::vector<loopback::Request>& requests) {
    std::size_t count = 0;
    for (const loopback::Request& request : requests)
        if (request.Path().find("-v2.json") != std::string::npos) ++count;
    return count;
}

std::string Describe(const std::vector<loopback::Request>& requests) {
    std::string text;
    for (const loopback::Request& request : requests) {
        if (!text.empty()) text += ", ";
        text += request.Path();
    }
    return text;
}

bool AnyExe(const std::vector<loopback::Request>& requests) {
    for (const loopback::Request& request : requests)
        if (request.Path().find("BLUEWARD.exe") != std::string::npos) return true;
    return false;
}

void RunParserTests() {
    {
        // The r14 document, fifteen payloads: the one every installed launcher must keep reading.
        const std::string text = manifestdoc::Build({.revision = "3299062",
                                                     .launcherVersion = "0.1.11",
                                                     .files = 15,
                                                     .schema = 1});
        blueward::Manifest manifest;
        std::string error;
        std::string code;
        CHECK_MSG(blueward::ParseManifest(text, manifest, error, &code), error);
        CHECK(code.empty());
        CHECK(manifest.patch.files.size() == 15);
        CHECK(manifest.launcher.version == "0.1.11");
        CHECK(ShouldUpdate019("0.1.10", manifest.launcher));
    }
    {
        // The window: 5 and 16 parse, 17 does not.  0.1.9 and 0.1.10 share this rule.
        for (const std::size_t count : {std::size_t{5}, std::size_t{16}}) {
            const std::string text = manifestdoc::Build(
                {.revision = "3299062", .launcherVersion = "0.1.11", .files = count, .schema = 1});
            blueward::Manifest manifest;
            std::string error;
            CHECK_MSG(blueward::ParseManifest(text, manifest, error), error);
            CHECK(manifest.patch.files.size() == count);
        }
        const std::string seventeen = manifestdoc::Build(
            {.revision = "3299062", .launcherVersion = "0.1.11", .files = 17, .schema = 1});
        blueward::Manifest manifest;
        std::string error;
        std::string code;
        CHECK(!blueward::ParseManifest(seventeen, manifest, error, &code));
        CHECK(code == "E_MANIFEST_SCHEMA");
    }
    {
        // The whole point: a 29-file schema 1 document is refused by the installed launcher.
        const std::string text = manifestdoc::Build(
            {.revision = "3299100", .launcherVersion = "0.1.11", .files = 29, .schema = 1});
        blueward::Manifest manifest;
        std::string error;
        std::string code;
        CHECK(!blueward::ParseManifest(text, manifest, error, &code));
        CHECK(code == "E_MANIFEST_SCHEMA");
        CHECK(!error.empty());
        CHECK(manifest.patch.files.empty());

        // The same 29 payloads as schema 2 are refused too, before the file count is even read:
        // 0.1.9 knows only schema 1, so it never installs the wide document.
        const std::string wide = manifestdoc::Build(
            {.revision = "3299100", .launcherVersion = "0.1.11", .files = 29, .schema = 2});
        blueward::Manifest wideManifest;
        error.clear();
        code.clear();
        CHECK(!blueward::ParseManifest(wide, wideManifest, error, &code));
        CHECK(code == "E_MANIFEST_SCHEMA");
    }
    {
        // The wide set's own tag.  0.1.9 reads schema 1 only, so a suffixed tag there is a URL
        // error — exactly the guarantee that keeps the old feed on patch-<rev>.
        const std::string suffixed = manifestdoc::Build(
            {.revision = "3299062", .launcherVersion = "0.1.11", .files = 15, .schema = 1,
             .tagSuffix = "-r16"});
        blueward::Manifest manifest;
        std::string error;
        std::string code;
        CHECK(!blueward::ParseManifest(suffixed, manifest, error, &code));
        CHECK(code == "E_NET_URL");
    }
}

void RunFeedTests() {
    const std::string r14 = manifestdoc::Build(
        {.revision = "3299062", .launcherVersion = "0.1.11", .files = 15, .schema = 1});
    const std::string older = manifestdoc::Build(
        {.revision = "3298000", .launcherVersion = "0.1.11", .files = 15, .schema = 1});
    const std::string wide = manifestdoc::Build(
        {.revision = "3299100", .launcherVersion = "0.1.11", .files = 29, .schema = 2});
    {
        // A client on the r14 revision: the latest manifest names another revision, so 0.1.9 asks
        // for manifest-3299062.json.  Both documents are the 15-file r14 set, and the launcher
        // block names 0.1.11, so the update is offered.
        loopback::Server server([&](const loopback::Request& request) {
            loopback::Reply reply;
            const std::string path = request.Path();
            if (path == "/latest/download/manifest.json") reply.body = older;
            else if (path == "/latest/download/manifest-3299062.json") reply.body = r14;
            else if (path == "/latest/download/manifest-3299062-v2.json") reply.body = wide;
            else if (path == "/latest/download/BLUEWARD.exe") reply.body = "MZ fake launcher";
            else reply.status = 404;
            return reply;
        });
        blueward::WinHttpClient http;
        blueward::FeedCheck check;
        std::string error;
        const blueward::FeedStatus status =
            blueward::FetchFeed(http, "3299062", check, error,
                                server.Url("/latest/download/manifest.json"));
        const std::vector<loopback::Request> requests = server.Requests();
        CHECK(status == blueward::FeedStatus::Available);
        CHECK(error.empty());
        CHECK(check.launcherKnown);
        CHECK(check.launcher.version == "0.1.11");
        CHECK(check.patchManifest.patch.files.size() == 15);
        CHECK(ShouldUpdate019("0.1.9", check.launcher));
        CHECK(ShouldUpdate019("0.1.10", check.launcher));
        CHECK_MSG(requests.size() == 2, Describe(requests));
        if (requests.size() == 2) {
            CHECK(requests[0].Path() == "/latest/download/manifest.json");
            CHECK(requests[1].Path() == "/latest/download/manifest-3299062.json");
        }
        CHECK(CountV2(requests) == 0);
        CHECK(!AnyExe(requests));
    }
    {
        // A client whose revision the latest manifest already names: one request, no sibling.
        loopback::Server server([&](const loopback::Request& request) {
            loopback::Reply reply;
            const std::string path = request.Path();
            if (path == "/latest/download/manifest.json") reply.body = r14;
            else if (path == "/latest/download/manifest-3299062-v2.json") reply.body = wide;
            else reply.status = 404;
            return reply;
        });
        blueward::WinHttpClient http;
        blueward::FeedCheck check;
        std::string error;
        const blueward::FeedStatus status =
            blueward::FetchFeed(http, "3299062", check, error,
                                server.Url("/latest/download/manifest.json"));
        const std::vector<loopback::Request> requests = server.Requests();
        CHECK(status == blueward::FeedStatus::Available);
        CHECK(check.launcher.version == "0.1.11");
        CHECK(check.patchManifest.patch.files.size() == 15);
        CHECK_MSG(requests.size() == 1, Describe(requests));
        CHECK(CountV2(requests) == 0);
    }
    {
        // A client already on the r16 revision: no schema 1 sibling exists, so the patch is
        // "not released yet" — but the launcher block still arrives and the update button works.
        loopback::Server server([&](const loopback::Request& request) {
            loopback::Reply reply;
            const std::string path = request.Path();
            if (path == "/latest/download/manifest.json") reply.body = r14;
            else if (path == "/latest/download/manifest-3299100.json") reply.status = 404;
            else if (path == "/latest/download/manifest-3299100-v2.json") reply.body = wide;
            else reply.status = 404;
            return reply;
        });
        blueward::WinHttpClient http;
        blueward::FeedCheck check;
        std::string error;
        const blueward::FeedStatus status =
            blueward::FetchFeed(http, "3299100", check, error,
                                server.Url("/latest/download/manifest.json"));
        const std::vector<loopback::Request> requests = server.Requests();
        CHECK(status == blueward::FeedStatus::NoPatch);
        CHECK(error.empty());
        CHECK(check.launcherKnown);
        CHECK(check.launcher.version == "0.1.11");
        CHECK(check.patchManifest.patch.files.empty());
        CHECK(ShouldUpdate019("0.1.9", check.launcher));
        CHECK(ShouldUpdate019("0.1.10", check.launcher));
        CHECK_MSG(requests.size() == 2, Describe(requests));
        CHECK(CountV2(requests) == 0);
        CHECK(!AnyExe(requests));
    }
    {
        // The failure a new release must not create: a 29-file schema 1 latest document.
        // The launcher rejects the whole file, so the launcher block is lost with it.
        const std::string broken = manifestdoc::Build(
            {.revision = "3299100", .launcherVersion = "0.1.11", .files = 29, .schema = 1});
        loopback::Server server([&](const loopback::Request& request) {
            loopback::Reply reply;
            if (request.Path() == "/latest/download/manifest.json") reply.body = broken;
            else reply.status = 404;
            return reply;
        });
        blueward::WinHttpClient http;
        blueward::FeedCheck check;
        std::string error;
        const blueward::FeedStatus status =
            blueward::FetchFeed(http, "3299100", check, error,
                                server.Url("/latest/download/manifest.json"));
        CHECK(status == blueward::FeedStatus::Error);
        CHECK(check.errorCode == "E_MANIFEST_SCHEMA");
        CHECK(!check.launcherKnown);
        CHECK(!ShouldUpdate019("0.1.9", check.launcher));
        CHECK(server.Count() == 1);
    }
}

}  // namespace

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    printf("BLUEWARD old-launcher compatibility (0.1.9 parser and feed, copied from launcher-v0.1.9)\n");
    RunParserTests();
    RunFeedTests();
    printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
