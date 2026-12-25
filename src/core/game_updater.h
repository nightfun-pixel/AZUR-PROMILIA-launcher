#pragma once
// Official JP CDN delta updater: queries the signed /patch API, downloads and verifies YooAsset
// manifests (including gzip-wrapped responses), plans minimal delta updates while reusing verified
// local .apbak originals from originals\index.json, and commits each package's bundles before its
// manifest so DetectLocalRevision never advances past an incomplete package.

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "core/download.h"
#include "core/http.h"
#include "core/installer.h"

namespace blueward {

inline constexpr const char* kOfficialPatchApiUrl = "https://version.azurpromilia.jp/version/client/v1_0/patch";
inline constexpr const char* kOfficialLaunchSecret = "abc123456";
inline constexpr const char* kOfficialAppVersion = "1.0.0.16";
inline constexpr std::uint64_t kMaxManifestUncompressedBytes = 128ull << 20;

inline constexpr const char* kDeltaPackages[] = {
    "default_package",
    "raw_base_package",
    "raw_nostreaming_package",
    "raw_streaming_package",
};

struct YooAssetPackRecord {
    std::string filename;
    std::uint64_t size = 0;
    std::uint32_t bundleCount = 0;
    std::uint32_t crc32 = 0;
};

struct UpstreamPatchInfo {
    std::string version;
    std::string releaseHot;
    std::string pkgUrl;
    std::map<std::string, std::string> packageRevisions;
    std::string cdnBase;
    std::vector<std::string> cdnBackups;
    std::string latestRevision;
};

struct PlannedPackFile {
    std::string package;
    std::string filename;
    std::string targetRel;
    std::wstring destPath;
    std::uint64_t size = 0;
    std::uint32_t crc32 = 0;
    bool fromLocalCache = false;
    std::wstring localCachePath;
};

struct PlannedManifest {
    std::string package;
    std::string revision;
    std::string bytesName;
    std::string hashName;
    std::string bytesMd5;
    std::wstring stagedBytes;
    std::wstring stagedHash;
    std::wstring destBytes;
    std::wstring destHash;
    bool hasHash = false;
    bool alreadyCurrent = false;
};

struct GameUpdatePlan {
    std::wstring gameDir;
    std::string localRevision;
    std::string targetRevision;
    std::string cdnBase;
    std::vector<std::string> cdnBackups;
    bool majorClientUpdateRequired = false;
    std::string majorUpdateReason;
    std::vector<PlannedManifest> manifests;
    std::vector<PlannedPackFile> files;
    std::size_t skippedBuiltinCount = 0;
    std::size_t skippedCleanCount = 0;
    std::size_t reusedCacheCount = 0;
    std::uint64_t reusedCacheBytes = 0;
    std::uint64_t downloadBytes = 0;
    std::uint64_t totalBytes = 0;
};

struct GameUpdateOptions {
    RunningProbe gameRunning;
    ProgressFn progress;
    std::function<void(const std::wstring&)> stageNote;
    std::atomic<bool>* cancel = nullptr;
};

struct GameUpdateReport {
    int downloadedFiles = 0;
    int cachedFiles = 0;
    int committedManifests = 0;
    std::uint64_t downloadedBytes = 0;
    std::uint64_t cachedBytes = 0;
    std::string code;
};

// Parses the YooAsset binary manifest header (OOY\0 + u16 version + 11 bytes + u16 pipeline/pkg/rev).
bool ParseYooAssetManifestHeader(const std::string& data, std::string& package, std::string& revision,
                                 std::string& error);

// Decodes trailing 48-byte pack records (<QQ base-38 filename + 16 reserved + <qII size/count/crc32).
bool ParseYooAssetTailPacks(const std::string& data, std::vector<YooAssetPackRecord>& out, std::string& error);

// Queries signed /patch API with client_sign = SHA-256(compactJsonBody + kOfficialLaunchSecret) and
// empty account/mac.
bool QueryUpstreamPatch(HttpClient& http, const std::string& localClientVersion, UpstreamPatchInfo& out,
                        std::string& error, const std::string& patchApiUrl = kOfficialPatchApiUrl,
                        const std::string& localHotVersion = {});

// Fetches the 4 delta manifests, detects static_package major client mismatches, skips built-in and
// already-clean files, matches cached .apbak originals by (size, crc32), and queues downloads.
bool PlanGameUpdate(HttpClient& http, const std::wstring& gameDir, const std::wstring& stateRoot,
                    const std::wstring& stagingDir, const UpstreamPatchInfo& upstream, GameUpdatePlan& plan,
                    std::atomic<bool>& cancel, const ProgressFn& progress, std::string& error);

// Restores any active translation (preserving .apbak cache), stages cached + downloaded files with
// exact (size, crc32) verification, commits each package's bundles BEFORE its manifest, cleans
// staging, and prunes the originals cache.
bool ApplyGameUpdate(HttpClient& http, const GameUpdatePlan& plan, const std::wstring& stateRoot,
                     const std::wstring& backupsRoot, const std::wstring& stagingDir, const GameUpdateOptions& opts,
                     GameUpdateReport& report, std::wstring& message, std::string* code = nullptr);

}  // namespace blueward
