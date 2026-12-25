#include "core/feed.h"

#include <cstdlib>
#include <utility>

#include "core/json.h"

namespace blueward {

namespace {

bool Digits(std::string_view value) {
    if (value.empty() || value.size() > 12) return false;
    for (const char c : value)
        if (c < '0' || c > '9') return false;
    return true;
}

// 0.1.13 rejects a schema-2 document that carries the `repair` key, so the published v2 stays
// clean and the repair pack is addressed implicitly: every payload's pristine copy lives in the
// `repair-<revision>` release under its source name, with the before identity already in
// patch.files[].  An explicit repair array (if a future document carries one) always wins.
void AddImplicitRepair(Manifest& manifest) {
    if (manifest.schema != 2 || !manifest.patch.repair.empty()) return;
    // New feeds rely on the launcher's verified CDN routes. Only legacy packs live on GitHub.
    if (CompareVersions(manifest.launcher.version, "0.2.1") >= 0) return;
    const std::string prefix = "https://github.com/nightfun-pixel/ap-launcher/releases/download/repair-" +
                               manifest.patch.resourceRevision + "/";
    for (const PatchFile& file : manifest.patch.files) {
        RepairEntry entry;
        entry.source = file.source;
        entry.url = prefix + file.source;
        entry.sha256 = file.beforeSha256;
        entry.size = file.beforeSize;
        manifest.patch.repair.push_back(std::move(entry));
    }
}

bool FetchJson(HttpClient& http, const std::string& url, std::string& body, int& status, std::string& error) {
    body.clear();
    status = 0;
    error.clear();
    std::string stopped;
    const HttpResult result = http.Get(
        url, {{"Accept", "application/json"}},
        [&](const HttpResult& headers) {
            status = headers.status;
            if (headers.hasContentLength && headers.contentLength > kManifestLimit) {
                stopped = "the response is larger than the manifest limit";
                return false;
            }
            return true;
        },
        [&](const void* data, std::size_t size) {
            if (body.size() + size > kManifestLimit) {
                stopped = "the response is larger than the manifest limit";
                return false;
            }
            body.append(static_cast<const char*>(data), size);
            return true;
        });
    if (!stopped.empty()) {
        error = stopped;
        return false;
    }
    if (!result.completed) {
        error = result.error.empty() ? "the request failed" : result.error;
        return false;
    }
    if (result.status != 200) {
        error = "the server answered HTTP " + std::to_string(result.status);
        return false;
    }
    return true;
}

std::string FeedIndexUrlForLatest(std::string_view latestUrl) {
    const std::string_view suffix = "/manifest.json";
    if (latestUrl.size() <= suffix.size() ||
        latestUrl.compare(latestUrl.size() - suffix.size(), suffix.size(), suffix) != 0) {
        return {};
    }
    return std::string(latestUrl.substr(0, latestUrl.size() - suffix.size())) + "/feed-index.json";
}

void ProbeFeedIndex(HttpClient& http, std::string_view latestUrl, std::string_view localRevision, FeedCheck& out) {
    if (!Digits(localRevision)) return;
    const std::string indexUrl = FeedIndexUrlForLatest(latestUrl);
    if (indexUrl.empty()) return;
    std::string body, err;
    int status = 0;
    if (!FetchJson(http, indexUrl, body, status, err)) return;
    Json doc;
    if (!ParseJson(body, doc, err) || !doc.isObject()) return;
    const Json* schema = doc.Find("schema");
    const Json* latest = doc.Find("latest_revision");
    if (!schema || !schema->isInteger() || schema->asInt() != 1) return;
    if (!latest || !latest->isString() || !Digits(latest->asString())) return;
    out.latestAvailableRevision = latest->asString();
    const std::uint64_t localNum = std::strtoull(std::string(localRevision).c_str(), nullptr, 10);
    const std::uint64_t latestNum = std::strtoull(out.latestAvailableRevision.c_str(), nullptr, 10);
    out.gameOutdated = localNum < latestNum;
}

}  // namespace

FeedStatus FetchFeed(HttpClient& http, std::string_view localRevision, FeedCheck& out, std::string& error,
                     std::string_view latestUrl) {
    out = {};
    out.localRevision = std::string(localRevision);
    error.clear();

    std::string body;
    int status = 0;
    bool latestMissing = false;
    if (!FetchJson(http, std::string(latestUrl), body, status, error)) {
        if (status == 404 || status == 410) {
            // A release without the default manifest still serves manifest-<revision>.json; this is
            // a missing file, not a transport failure.
            error.clear();
            latestMissing = true;
        } else {
            out.errorCode = "E_NET";
            out.status = FeedStatus::Error;
            return out.status;
        }
    }

    Manifest latest;
    std::string parseError;
    if (!latestMissing) {
        if (!ParseManifest(body, latest, parseError, &out.errorCode)) {
            error = "manifest rejected: " + parseError;
            out.status = FeedStatus::Error;
            return out.status;
        }
        out.launcherKnown = true;
        out.launcher = latest.launcher;
    }

    if (!Digits(localRevision)) {
        out.status = FeedStatus::NoPatch;
        return out.status;
    }
    const bool latestUsable = !latestMissing && latest.patch.resourceRevision == localRevision;

    const std::string v2Url = ManifestUrlV2ForRevision(localRevision, latestUrl);
    const std::string fallbackUrl = ManifestUrlForRevision(localRevision, latestUrl);
    if (v2Url.empty() || fallbackUrl.empty()) {
        out.errorCode = "E_MANIFEST_SCHEMA";
        error = "the latest manifest URL does not end in /manifest.json";
        out.status = FeedStatus::Error;
        return out.status;
    }
    // The delta document is asked for first even when the latest schema-1 manifest already names
    // this revision: the wide set keeps the revision and lives only there (`patch-<rev>-r<N>`).
    // A missing file (404/410) falls back to that latest document and then to the schema-1
    // sibling; a malformed delta document is an error, not a silent downgrade.
    for (const std::string& url : {v2Url, fallbackUrl}) {
        body.clear();
        status = 0;
        if (!FetchJson(http, url, body, status, error)) {
            if (status == 404 || status == 410) {
                error.clear();
                if (latestUsable) {
                    out.patchManifest = std::move(latest);
                    ProbeFeedIndex(http, latestUrl, localRevision, out);
                    out.status = FeedStatus::Available;
                    return out.status;
                }
                continue;
            }
            out.errorCode = "E_NET";
            out.status = FeedStatus::Error;
            return out.status;
        }

        Manifest patch;
        if (!ParseManifest(body, patch, parseError, &out.errorCode)) {
            error = "manifest rejected: " + parseError;
            out.status = FeedStatus::Error;
            return out.status;
        }
        if (!out.launcherKnown) {
            out.launcherKnown = true;
            out.launcher = patch.launcher;
        } else if (CompareVersions(patch.launcher.version, out.launcher.version) > 0) {
            out.launcher = patch.launcher;
        }
        if (patch.patch.resourceRevision != localRevision) {
            out.errorCode = "E_MANIFEST_REVISION";
            error = "the per-revision manifest names revision " + patch.patch.resourceRevision + ", not " + std::string(localRevision);
            out.status = FeedStatus::Error;
            return out.status;
        }
        if (patch.schema == 2) AddImplicitRepair(patch);
        out.patchManifest = std::move(patch);
        ProbeFeedIndex(http, latestUrl, localRevision, out);
        out.status = FeedStatus::Available;
        return out.status;
    }
    ProbeFeedIndex(http, latestUrl, localRevision, out);
    out.status = FeedStatus::NoPatch;
    return out.status;
}

}  // namespace blueward
