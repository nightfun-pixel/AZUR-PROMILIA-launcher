#pragma once
// The update feed: one manifest that describes the current patch archive and the current launcher.
// Schema 1 is produced for a release; this file validates it strictly before any byte of
// the game is touched.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace blueward {

// The only GitHub URLs the launcher knows.
inline constexpr const char* kFeedUrl =
    "https://github.com/nightfun-pixel/ap-launcher/releases/latest/download/manifest.json";
inline constexpr const char* kLauncherExeUrl =
    "https://github.com/nightfun-pixel/ap-launcher/releases/latest/download/BLUEWARD.exe";

inline constexpr std::uint64_t kManifestLimit = 2u << 20;
inline constexpr std::uint64_t kLauncherSizeLimit = 67108864;
inline constexpr std::uint64_t kArchiveSizeLimit = 2147483648ull;
inline constexpr std::uint64_t kTotalPayloadSizeLimit = 8ull << 30;
inline constexpr std::uint64_t kPayloadSizeLimit = 1073741824ull;

struct LauncherInfo {
    std::string version;
    std::string url;
    std::string sha256;
    std::uint64_t size = 0;
};

// A zstd frame built with `zstd --patch-from=<base>`: the base is supplied at apply time, so the
// archive carries only this blob. `frame` is the patch format version, not a frame count.
struct PatchDelta {
    std::string codec;  // "zstd-patch"
    int frame = 0;      // 1
    std::string sha256;
    std::uint64_t size = 0;
};

struct PatchFile {
    std::string source;  // root-level name inside the zip
    std::string target;  // forward-slash path relative to the game root
    std::string beforeSha256;
    std::uint64_t beforeSize = 0;
    std::string sha256;
    std::uint64_t size = 0;
    bool hasDelta = false;
    PatchDelta delta;
};

// A pristine copy of one payload for the "download the original" repair action. The identity is
// the payload's before_sha256/before_size, so a repair writes the same bytes a vanilla client has.
struct RepairEntry {
    std::string source;  // payload source name, unique, same grammar as PatchFile::source
    std::string url;     // canonical GitHub release asset, or loopback in tests
    std::string sha256;  // lower-case hex of the pristine file
    std::uint64_t size = 0;
};

// The full archive a schema-2 manifest offers when the base on disk is not the one the deltas were
// built against (a managed re-install holds the previous translation's output there).
struct PatchFallback {
    std::string url;
    std::string sha256;
    std::uint64_t size = 0;
};

struct PatchInfo {
    std::string version;
    std::string gameVersion;
    std::string resourceRevision;
    std::string url;
    std::string sha256;
    std::uint64_t size = 0;
    bool delta = false;  // schema 2, mode "delta"
    bool hasFallback = false;
    PatchFallback fallback;
    std::vector<PatchFile> files;
    std::vector<RepairEntry> repair;  // optional in schema 1 and 2; empty when absent
};

struct Manifest {
    int schema = 0;
    LauncherInfo launcher;
    PatchInfo patch;
    std::string sha256;  // SHA-256 of the exact bytes parsed (FR-24)
};

// A release carries 5 to 16 payloads. A source is a root-level ZIP name matching
// [A-Za-z0-9][A-Za-z0-9._-]{0,63}; it must be unique, and targets are validated separately.
// Schema 1 keeps the window every shipped launcher has: 0.1.9 and 0.1.10 refuse a 17th entry
// before they read the launcher block, which is why a wide document is published as schema 2 only.
// Schema 2 is the delta document those parsers never request and carries up to 600.
inline constexpr std::size_t kMinPayloads = 5;
inline constexpr std::size_t kMaxPayloads = 16;
inline constexpr std::size_t kMaxPayloadsV2 = 600;
bool IsPayloadSourceName(std::string_view name);

// Schema 1, 5 to 16 payloads, safe targets under AzurPromiliaJP_Data/, canonical URLs,
// strict sizes, lower-case hashes, no duplicate keys, depth at most 32, valid UTF-8.
// Schema 2 is the delta document (`mode: "delta"`, `patch.fallback`, optional per-file `delta`)
// and widens the payload window to 5..600; every schema-1 key and rule stays exactly as before,
// so a schema-1 document never gains a key.  Schema 2 alone also accepts the wide release tag
// `patch-<revision>-r<N>`; the old launchers never request it.
// On failure `code` (when given) receives the stable E_MANIFEST_* / E_NET_* / E_DELTA_* code.
bool ParseManifest(std::string_view json, Manifest& out, std::string& error, std::string* code = nullptr);

// A target must be relative, forward-slash, under AzurPromiliaJP_Data/, at most 240 characters,
// with at least two segments and no escape, reserved name, trailing dot or space.
bool IsAllowedPatchTarget(std::string_view target, std::string& why);

// https + github.com + exact canonical path for the manifest, launcher, patch or repair archive,
// or an exact approved official JP CDN repair URL. A loopback address is accepted for the tests only.
bool IsAllowedDownloadUrl(std::string_view url, std::string& why);
// The official JP CDNs for repair assets: HTTPS only, no userinfo, IP literal, trailing dot, query,
// fragment or alternate port.
// - pjs-static.azurpromilia.jp under /project-3/jp/windows/ with one validated [a-z0-9]+.r bundle
//   basename or 0release_default_package_<revision>.bytes/.hash manifest basename.
// - launcher-pkg-azupro-jp.yo-star.com under /AZUPRO_JP-1.0.2-game/ with the exact
//   AzurPromiliaJP_Data/resources.assets path or a validated
//   AzurPromiliaJP_Data/StreamingAssets/.res/<package>/<name>.r target path.
// Used only by the local repair path.
inline constexpr const char* kCdnRepairBaseUrl = "https://pjs-static.azurpromilia.jp/project-3/jp/windows/";
bool IsAllowedCdnRepairUrl(std::string_view url, std::string& why);
// Official JP version API endpoints for signed POST requests (/patch and /getcdn).
// HTTPS only, exact host version.azurpromilia.jp, no userinfo/query/fragment/alt-port (plus loopback).
bool IsAllowedOfficialApiUrl(std::string_view url, std::string& why);
// Official JP game CDN for delta bundle and manifest downloads: primary pjs-static.azurpromilia.jp
// or backup pjs-static-back.azurpromilia.jp under /project-3/jp/windows/ for [a-z0-9]+.r or
// 0release_(default|raw_base|raw_nostreaming|raw_streaming)_package_<rev>.(bytes|hash) (plus loopback).
bool IsAllowedGameCdnUrl(std::string_view url, std::string& why);
// A delta BundleFiles target under AzurPromiliaJP_Data/.res/<package>/BundleFiles/<name>.r whose
// <name> passes the CDN basename grammar. Returns false for built-in StreamingAssets targets.
bool IsDeltaBundleTarget(std::string_view target, std::string& why);
// Canonical CDN URL for a delta BundleFiles target, a built-in StreamingAssets/.res bundle target,
// AzurPromiliaJP_Data/resources.assets, or a default_package ManifestFiles manifest target, or empty
// when the target is not eligible.
std::string CdnRepairUrlForTarget(std::string_view target);
// A repair asset: IsAllowedDownloadUrl or IsAllowedCdnRepairUrl plus a .r/.bytes/.assets/.hash name.
bool IsAllowedRepairUrl(std::string_view url, std::string& why);
// Redirects go only to github.com, objects.githubusercontent.com or
// release-assets.githubusercontent.com, or an exact approved CDN repair URL (or loopback in tests),
// HTTPS, port 443, no userinfo, no fragment. A signed query is allowed on a GitHub redirect target.
bool IsAllowedRedirectUrl(std::string_view url, std::string& why);
bool IsLoopbackUrl(const std::string& url, std::string& why);
std::string UrlHost(std::string_view url);

bool IsCanonicalLauncherUrl(std::string_view url);
bool IsCanonicalManifestUrl(std::string_view url);
// The latest manifest may be the canonical GitHub URL, or a local test feed: a loopback address
// ending in /manifest.json. No other host is accepted.
bool IsAllowedFeedUrl(std::string_view url, std::string& why);
bool IsCanonicalPatchUrl(std::string_view url, std::string_view revision);
// The delta archive lives beside the full one: releases/download/patch-<rev>/patch-<rev>-delta.zip.
bool IsCanonicalDeltaUrl(std::string_view url, std::string_view revision);
// A wide release's own tag, `patch-<revision>-r<N>`, and the archives under it:
// releases/download/patch-<rev>-r<N>/patch-<rev>-r<N>[-delta].zip.  Schema 2 accepts these beside
// the bare tag; schema 1 never does, so an old launcher cannot resolve a wide document by accident.
bool IsCanonicalSuffixedPatchUrl(std::string_view url, std::string_view revision);
bool IsCanonicalSuffixedDeltaUrl(std::string_view url, std::string_view revision);

std::string ResolveUrl(std::string_view base, std::string_view relative);
// The per-revision feed beside the latest manifest: .../releases/latest/download/manifest-<rev>.json.
// `latestUrl` is the configured feed (canonical or a loopback test feed).
std::string ManifestUrlForRevision(std::string_view revision, std::string_view latestUrl = kFeedUrl);
bool IsCanonicalManifestUrlForRevision(std::string_view url, std::string_view revision);
// The delta document 0.1.10 asks for first: .../manifest-<rev>-v2.json.
std::string ManifestUrlV2ForRevision(std::string_view revision, std::string_view latestUrl = kFeedUrl);
bool IsCanonicalManifestUrlV2ForRevision(std::string_view url, std::string_view revision);
int CompareVersions(std::string_view a, std::string_view b);  // 1.0.10 > 1.0.9

// True when the value is numeric x.y.z (each part digits, no leading zero unless "0").
bool IsNumericVersion(std::string_view value);

}  // namespace blueward
