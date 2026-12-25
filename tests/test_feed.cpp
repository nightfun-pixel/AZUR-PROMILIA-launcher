#include "check.h"
#include "helpers.h"
#include "loopback.h"
#include "synthetic.h"

#include <string>

#include "core/feed.h"
#include "core/gamepath.h"
#include "core/installer.h"
#include "core/messages.h"
#include "core/self_update.h"
#include "ui/pages.h"

namespace {

blueward::Manifest CompatibleManifest(const blueward::Manifest& base, const std::string& launcherVersion) {
    blueward::Manifest manifest = base;
    manifest.launcher.version = launcherVersion;
    manifest.launcher.sha256 = std::string(64, 'd');
    manifest.launcher.size = 6000000;
    return manifest;
}

blueward::Manifest ForRevision(const blueward::Manifest& base, const std::string& revision) {
    blueward::Manifest manifest = base;
    manifest.patch.resourceRevision = revision;
    manifest.patch.url = "https://github.com/nightfun-pixel/ap-launcher/releases/download/patch-" + revision + "/patch-" + revision +
                         ".zip";
    return manifest;
}

const blueward::ui::UiButton* Find(const blueward::ui::UiModel& model, const std::wstring& id) {
    for (const blueward::ui::UiButton& button : model.buttons)
        if (button.id == id) return &button;
    return nullptr;
}

const blueward::ui::UiRow* FindRow(const blueward::ui::UiModel& model, const std::wstring& label) {
    for (const blueward::ui::UiRow& row : model.rows)
        if (row.label == label) return &row;
    return nullptr;
}

}  // namespace

void RunFeedTests() {
    testgame::Synthetic fixture;
    std::string error;
    CHECK(testgame::Build(testutil::Path(L"feed"), L"3219598", fixture, error));
    const blueward::Manifest latest = CompatibleManifest(fixture.manifest, "0.1.1");
    const blueward::Manifest patch = ForRevision(latest, "3273853");
    const std::string latestBody = testgame::SerializeManifest(latest);
    const std::string patchBody = testgame::SerializeManifest(patch);

    {
        // Latest is 3219598, local is 3273853: the fallback manifest-3273853.json is requested.
        loopback::Server server([&](const loopback::Request& request) {
            loopback::Reply reply;
            if (request.Path() == "/latest/download/manifest.json") {
                reply.body = latestBody;
            } else if (request.Path() == "/latest/download/manifest-3273853.json") {
                reply.body = patchBody;
            } else {
                reply.status = 404;
            }
            return reply;
        });
        blueward::WinHttpClient http;
        blueward::FeedCheck check;
        error.clear();
        const blueward::FeedStatus status =
            blueward::FetchFeed(http, "3273853", check, error, server.Url("/latest/download/manifest.json"));
        CHECK(status == blueward::FeedStatus::Available);
        CHECK(error.empty());
        CHECK(check.status == blueward::FeedStatus::Available);
        CHECK(check.launcherKnown);
        CHECK(check.launcher.version == "0.1.1");
        CHECK(check.patchManifest.patch.resourceRevision == "3273853");
        CHECK(check.patchManifest.patch.files.size() == 5);
        CHECK(check.patchManifest.patch.repair.empty());
        const std::vector<loopback::Request> requests = server.Requests();
        CHECK(requests.size() == 4);
        if (requests.size() == 4) {
            CHECK(requests[0].Path() == "/latest/download/manifest.json");
            CHECK(requests[1].Path() == "/latest/download/manifest-3273853-v2.json");
            CHECK(requests[2].Path() == "/latest/download/manifest-3273853.json");
            CHECK(requests[3].Path() == "/latest/download/feed-index.json");
        }
    }
    {
        // A missing latest manifest still resolves through manifest-<localRevision>.json; the
        // schema-2 document is asked for first and its 404 falls through.
        loopback::Server server([&](const loopback::Request& request) {
            loopback::Reply reply;
            if (request.Path() == "/latest/download/manifest-3273853.json") {
                reply.body = patchBody;
            } else {
                reply.status = 404;
            }
            return reply;
        });
        blueward::WinHttpClient http;
        blueward::FeedCheck check;
        error.clear();
        const blueward::FeedStatus status =
            blueward::FetchFeed(http, "3273853", check, error, server.Url("/latest/download/manifest.json"));
        CHECK(status == blueward::FeedStatus::Available);
        CHECK(error.empty());
        CHECK(check.status == blueward::FeedStatus::Available);
        CHECK(check.launcherKnown);
        CHECK(check.launcher.version == "0.1.1");
        CHECK(check.patchManifest.patch.resourceRevision == "3273853");
        CHECK(check.patchManifest.patch.files.size() == 5);
        CHECK(check.patchManifest.patch.repair.empty());
        const std::vector<loopback::Request> requests = server.Requests();
        CHECK(requests.size() == 4);
        if (requests.size() == 4) {
            CHECK(requests[0].Path() == "/latest/download/manifest.json");
            CHECK(requests[1].Path() == "/latest/download/manifest-3273853-v2.json");
            CHECK(requests[2].Path() == "/latest/download/manifest-3273853.json");
            CHECK(requests[3].Path() == "/latest/download/feed-index.json");
        }
    }
    {
        // Both manifests missing: the normal no-patch state, not E_NET.
        loopback::Server server([](const loopback::Request& request) {
            loopback::Reply reply;
            reply.status = request.Path() == "/latest/download/manifest.json" ? 410 : 404;
            return reply;
        });
        blueward::WinHttpClient http;
        blueward::FeedCheck check;
        error.clear();
        const blueward::FeedStatus status =
            blueward::FetchFeed(http, "3273853", check, error, server.Url("/latest/download/manifest.json"));
        CHECK(status == blueward::FeedStatus::NoPatch);
        CHECK(error.empty());
        CHECK(check.status == blueward::FeedStatus::NoPatch);
        CHECK(!check.launcherKnown);
        CHECK(check.patchManifest.patch.files.empty());
        CHECK(server.Count() == 4);
        CHECK(!blueward::HasInstallState(testutil::Path(L"feed-state")));
        for (std::size_t i = 0; i < fixture.before.size(); ++i)
            CHECK(testutil::Read(testgame::TargetPath(fixture.gameDir, i)) == fixture.before[i]);
    }
    {
        // A schema-2 delta document is taken when it exists, without touching the schema-1 sibling.
        testgame::Synthetic deltaFixture;
        error.clear();
        CHECK_MSG(testgame::BuildDelta(testutil::Path(L"feed-delta"), L"3273853", deltaFixture, error), error);
        const std::string deltaBody = testgame::SerializeManifest(deltaFixture.manifest);
        loopback::Server server([&](const loopback::Request& request) {
            loopback::Reply reply;
            if (request.Path() == "/latest/download/manifest.json") reply.body = latestBody;
            else if (request.Path() == "/latest/download/manifest-3273853-v2.json") reply.body = deltaBody;
            else reply.status = 404;
            return reply;
        });
        blueward::WinHttpClient http;
        blueward::FeedCheck check;
        error.clear();
        const blueward::FeedStatus status =
            blueward::FetchFeed(http, "3273853", check, error, server.Url("/latest/download/manifest.json"));
        CHECK(status == blueward::FeedStatus::Available);
        CHECK(check.patchManifest.schema == 2);
        CHECK(check.patchManifest.patch.delta);
        CHECK(check.patchManifest.patch.hasFallback);
        CHECK(check.patchManifest.patch.files[0].hasDelta);
        CHECK(check.patchManifest.patch.resourceRevision == "3273853");
        CHECK(check.patchManifest.patch.repair.size() == check.patchManifest.patch.files.size());
        for (std::size_t i = 0; i < check.patchManifest.patch.repair.size(); ++i) {
            const blueward::PatchFile& file = check.patchManifest.patch.files[i];
            const blueward::RepairEntry& repair = check.patchManifest.patch.repair[i];
            CHECK(repair.source == file.source);
            CHECK(repair.sha256 == file.beforeSha256);
            CHECK(repair.size == file.beforeSize);
            CHECK(repair.url == "https://github.com/nightfun-pixel/ap-launcher/releases/download/repair-3273853/" +
                                     file.source);
            std::string why;
            CHECK(blueward::IsAllowedRepairUrl(repair.url, why));
        }
        CHECK(server.Count() == 3);
        const std::vector<loopback::Request> requests = server.Requests();
        if (requests.size() == 3) CHECK(requests[1].Path() == "/latest/download/manifest-3273853-v2.json");
        deltaFixture.manifest.launcher.version = "0.2.1";
        auto cdnBody = testgame::SerializeManifest(deltaFixture.manifest);
        loopback::Server cdnFeed([&](const loopback::Request& request) {
            loopback::Reply reply;
            reply.body = request.Path() == "/latest/download/manifest.json" ? latestBody : cdnBody;
            return reply;
        });
        CHECK(blueward::FetchFeed(http, "3273853", check, error, cdnFeed.Url("/latest/download/manifest.json")) ==
              blueward::FeedStatus::Available);
        CHECK(check.patchManifest.patch.repair.empty());
    }
    {
        // A malformed delta document is an error, not a silent downgrade to the schema-1 file.
        testgame::Synthetic deltaFixture;
        error.clear();
        CHECK_MSG(testgame::BuildDelta(testutil::Path(L"feed-delta-bad"), L"3273853", deltaFixture, error), error);
        std::string badBody = testgame::SerializeManifest(deltaFixture.manifest);
        const std::size_t at = badBody.find("\"zstd-patch\"");
        CHECK(at != std::string::npos);
        if (at != std::string::npos) badBody.replace(at, 12, "\"xdelta-patch\"");
        loopback::Server server([&](const loopback::Request& request) {
            loopback::Reply reply;
            if (request.Path() == "/latest/download/manifest.json") reply.body = latestBody;
            else if (request.Path() == "/latest/download/manifest-3273853-v2.json") reply.body = badBody;
            else reply.body = patchBody;
            return reply;
        });
        blueward::WinHttpClient http;
        blueward::FeedCheck check;
        error.clear();
        const blueward::FeedStatus status =
            blueward::FetchFeed(http, "3273853", check, error, server.Url("/latest/download/manifest.json"));
        CHECK(status == blueward::FeedStatus::Error);
        CHECK(check.errorCode == "E_DELTA_CODEC");
        CHECK(!error.empty());
        CHECK(server.Count() == 2);
        CHECK(check.patchManifest.patch.files.empty());
    }
    {
        // The fallback 404 is the no-patch state, not a network failure; the launcher update stays offered.
        loopback::Server server([&](const loopback::Request& request) {
            loopback::Reply reply;
            if (request.Path() == "/latest/download/manifest.json") {
                reply.body = latestBody;
            } else {
                reply.status = 404;
            }
            return reply;
        });
        blueward::WinHttpClient http;
        blueward::FeedCheck check;
        error.clear();
        const blueward::FeedStatus status =
            blueward::FetchFeed(http, "3273853", check, error, server.Url("/latest/download/manifest.json"));
        CHECK(status == blueward::FeedStatus::NoPatch);
        CHECK(error.empty());
        CHECK(check.status == blueward::FeedStatus::NoPatch);
        CHECK(check.launcherKnown);
        CHECK(check.launcher.version == "0.1.1");
        CHECK(check.patchManifest.patch.files.empty());
        CHECK(blueward::ShouldUpdate("0.1.0", check.launcher));

        // Nothing was written to the game while resolving the missing patch.
        for (std::size_t i = 0; i < fixture.before.size(); ++i)
            CHECK(testutil::Read(testgame::TargetPath(fixture.gameDir, i)) == fixture.before[i]);
        CHECK(!blueward::HasInstallState(testutil::Path(L"feed-state")));

        blueward::ui::AppView view;
        view.hasGame = true;
        view.gameVersion = L"1.0.2";
        view.resourceRevision = L"3273853";
        view.localState = blueward::LocalState::Ready;
        view.canInstall = false;
        view.feedChecked = true;
        view.patchAvailable = false;
        view.noPatch = true;
        view.launcherUpdate = blueward::ShouldUpdate("0.1.0", check.launcher);
        view.latestLauncher = L"0.1.1";
        const blueward::ui::UiModel model = blueward::ui::BuildMain(view);
        CHECK(model.status == blueward::msg::NoPatch(L"3273853"));
        CHECK(model.subtitle == L"Клиент 1.0.2 · Ревизия 3273853");
        const blueward::ui::UiButton* play = Find(model, L"play");
        CHECK(play != nullptr);
        CHECK(play && play->enabled && play->primary);
        CHECK(Find(model, L"install") == nullptr);
        const blueward::ui::UiButton* update = Find(model, L"update");
        CHECK(update != nullptr);
        CHECK(update && update->enabled);
        const blueward::ui::UiModel files = blueward::ui::BuildFiles(view);
        const blueward::ui::UiRow* state = FindRow(files, L"Пакет перевода");
        CHECK(state != nullptr);
        CHECK(state && state->value == L"Патч не выпущен для 3273853");
    }
    {
        // The latest manifest names the local revision: 0.1.11 still asks for the v2 document
        // first (a wide set shares the revision), and its 404 falls back to the latest itself.
        const blueward::Manifest matching = ForRevision(latest, "3273853");
        const std::string matchingBody = testgame::SerializeManifest(matching);
        loopback::Server server([&](const loopback::Request& request) {
            loopback::Reply reply;
            if (request.Path() == "/latest/download/manifest.json") reply.body = matchingBody;
            else reply.status = 404;
            return reply;
        });
        blueward::WinHttpClient http;
        blueward::FeedCheck check;
        error.clear();
        const blueward::FeedStatus status =
            blueward::FetchFeed(http, "3273853", check, error, server.Url("/latest/download/manifest.json"));
        CHECK(status == blueward::FeedStatus::Available);
        CHECK(check.patchManifest.patch.resourceRevision == "3273853");
        CHECK(check.patchManifest.patch.files.size() == 5);
        const std::vector<loopback::Request> requests = server.Requests();
        CHECK(requests.size() == 3);
        if (requests.size() == 3) {
            CHECK(requests[0].Path() == "/latest/download/manifest.json");
            CHECK(requests[1].Path() == "/latest/download/manifest-3273853-v2.json");
            CHECK(requests[2].Path() == "/latest/download/feed-index.json");
        }
    }
    {
        // The same revision, but a wide v2 document exists: 0.1.11 installs it instead of the
        // 15-file schema 1 document the latest manifest carries.
        testgame::Synthetic wideFixture;
        error.clear();
        CHECK_MSG(testgame::BuildDelta(testutil::Path(L"feed-wide"), L"3273853", wideFixture, error), error);
        const std::string wideBody = testgame::SerializeManifest(wideFixture.manifest);
        const blueward::Manifest matching = ForRevision(latest, "3273853");
        const std::string matchingBody = testgame::SerializeManifest(matching);
        loopback::Server server([&](const loopback::Request& request) {
            loopback::Reply reply;
            if (request.Path() == "/latest/download/manifest.json") reply.body = matchingBody;
            else if (request.Path() == "/latest/download/manifest-3273853-v2.json") reply.body = wideBody;
            else reply.status = 404;
            return reply;
        });
        blueward::WinHttpClient http;
        blueward::FeedCheck check;
        error.clear();
        const blueward::FeedStatus status =
            blueward::FetchFeed(http, "3273853", check, error, server.Url("/latest/download/manifest.json"));
        CHECK(status == blueward::FeedStatus::Available);
        CHECK(check.patchManifest.schema == 2);
        CHECK(check.patchManifest.patch.delta);
        CHECK(check.patchManifest.patch.resourceRevision == "3273853");
        CHECK(server.Count() == 3);
    }
    {
        // A server error is not mistaken for the no-patch state, and no fallback is attempted.
        loopback::Server server([](const loopback::Request&) {
            loopback::Reply reply;
            reply.status = 500;
            return reply;
        });
        blueward::WinHttpClient http;
        blueward::FeedCheck check;
        error.clear();
        const blueward::FeedStatus status =
            blueward::FetchFeed(http, "3273853", check, error, server.Url("/latest/download/manifest.json"));
        CHECK(status == blueward::FeedStatus::Error);
        CHECK(check.status == blueward::FeedStatus::Error);
        CHECK(check.errorCode == "E_NET");
        CHECK(!error.empty());
        CHECK(server.Count() == 1);
    }
    {
        // A server error is not mistaken for the no-patch state.
        loopback::Server server([](const loopback::Request&) {
            loopback::Reply reply;
            reply.status = 503;
            return reply;
        });
        blueward::WinHttpClient http;
        blueward::FeedCheck check;
        error.clear();
        const blueward::FeedStatus status =
            blueward::FetchFeed(http, "3273853", check, error, server.Url("/latest/download/manifest.json"));
        CHECK(status == blueward::FeedStatus::Error);
        CHECK(!error.empty());
    }
    {
        // feed-index.json detects an outdated client revision numerically (e.g. 3421686 < 35381908,
        // and 35107087 < 35381908), whereas a newer revision (36000000) is not flagged outdated.
        loopback::Server server([&](const loopback::Request& request) {
            loopback::Reply reply;
            if (request.Path() == "/latest/download/manifest.json") reply.body = latestBody;
            else if (request.Path() == "/latest/download/feed-index.json")
                reply.body = R"({"schema":1,"latest_revision":"35381908"})";
            else reply.status = 404;
            return reply;
        });
        blueward::WinHttpClient http;
        blueward::FeedCheck check;
        error.clear();
        const blueward::FeedStatus sOutdated7 =
            blueward::FetchFeed(http, "3421686", check, error, server.Url("/latest/download/manifest.json"));
        CHECK(sOutdated7 == blueward::FeedStatus::NoPatch);
        CHECK(check.gameOutdated);
        CHECK(check.latestAvailableRevision == "35381908");

        const blueward::FeedStatus sOutdated8 =
            blueward::FetchFeed(http, "35107087", check, error, server.Url("/latest/download/manifest.json"));
        CHECK(sOutdated8 == blueward::FeedStatus::NoPatch);
        CHECK(check.gameOutdated);
        CHECK(check.latestAvailableRevision == "35381908");

        const blueward::FeedStatus sNewer =
            blueward::FetchFeed(http, "36000000", check, error, server.Url("/latest/download/manifest.json"));
        CHECK(sNewer == blueward::FeedStatus::NoPatch);
        CHECK(!check.gameOutdated);
        CHECK(check.latestAvailableRevision == "35381908");

        // Even when a translation patch IS available for the current revision, feed-index.json
        // must still be probed so outdated clients are notified.
        loopback::Server availServer([&](const loopback::Request& request) {
            loopback::Reply reply;
            if (request.Path() == "/latest/download/manifest.json") reply.body = latestBody;
            else if (request.Path() == "/latest/download/manifest-3273853.json") reply.body = patchBody;
            else if (request.Path() == "/latest/download/feed-index.json")
                reply.body = R"({"schema":1,"latest_revision":"35381908"})";
            else reply.status = 404;
            return reply;
        });
        const blueward::FeedStatus sAvailOutdated =
            blueward::FetchFeed(http, "3273853", check, error, availServer.Url("/latest/download/manifest.json"));
        CHECK(sAvailOutdated == blueward::FeedStatus::Available);
        CHECK(check.gameOutdated);
        CHECK(check.latestAvailableRevision == "35381908");
    }
}
