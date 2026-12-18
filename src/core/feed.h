#pragma once
// The revision-aware update feed. The latest manifest always carries the launcher block; the
// launcher asks for manifest-<localRevision>-v2.json first (schema 2, delta) and then falls back
// to the latest manifest when it names this revision, and to manifest-<localRevision>.json
// (schema 1) otherwise.  The v2 document is asked for even when the latest already names the
// revision, because the wide set keeps the revision and lives only in schema 2.  A missing
// per-revision manifest (404/410) is a normal no-patch state, not a network failure; transport,
// TLS and 5xx errors remain E_NET.

#include <string>
#include <string_view>

#include "core/http.h"
#include "core/manifest.h"

namespace blueward {

enum class FeedStatus { Available, NoPatch, Error };

struct FeedCheck {
    FeedStatus status = FeedStatus::Error;
    std::string localRevision;
    bool launcherKnown = false;
    LauncherInfo launcher;
    Manifest patchManifest;  // valid only when status == Available
    bool gameOutdated = false;
    std::string latestAvailableRevision;
    std::string errorCode;
};

// `latestUrl` is kFeedUrl in production and a loopback URL in tests. On NoPatch, `error` stays
// empty; the launcher block comes from the latest manifest when present and from the per-revision
// manifest otherwise.
FeedStatus FetchFeed(HttpClient& http, std::string_view localRevision, FeedCheck& out, std::string& error,
                     std::string_view latestUrl = kFeedUrl);

}  // namespace blueward
