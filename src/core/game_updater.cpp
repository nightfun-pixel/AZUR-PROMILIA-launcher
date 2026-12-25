#include "core/game_updater.h"

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <map>
#include <set>
#include <utility>

#define MINIZ_NO_ZLIB_COMPATIBLE_NAMES
#include "miniz.h"

#include "core/backup.h"
#include "core/fileio.h"
#include "core/gamepath.h"
#include "core/gzip.h"
#include "core/json.h"
#include "core/log.h"
#include "core/manifest.h"
#include "core/messages.h"
#include "core/sha256.h"
#include "core/text.h"

namespace blueward {

namespace {

constexpr const char* kUnityUserAgent = "UnityPlayer/2022.3.62f3 (UnityWebRequest/1.0, libcurl/8.5.0-DEV)";
constexpr const char* kDefaultCdnPathSuffix = "jp/windows/";

bool IsDigits(std::string_view value, std::size_t maxLen = 12) {
    if (value.empty() || value.size() > maxLen) return false;
    for (const char c : value)
        if (c < '0' || c > '9') return false;
    return true;
}

bool IsSafeBundleName(std::string_view name) {
    if (name.size() < 3 || name.size() > 130 || name.compare(name.size() - 2, 2, ".r") != 0) return false;
    for (const char c : name.substr(0, name.size() - 2))
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) return false;
    return true;
}

std::string DecodeU64B38(std::uint64_t value) {
    static constexpr char kAlphabet[38] = {
        '\0', '0', '1', '2', '3', '4', '5', '6', '7', '8', '9',
        'a',  'b', 'c', 'd', 'e', 'f', 'g', 'h', 'i', 'j', 'k',
        'l',  'm', 'n', 'o', 'p', 'q', 'r', 's', 't', 'u', 'v',
        'w',  'x', 'y', 'z', '.',
    };
    std::string out;
    while (value != 0) {
        out.push_back(kAlphabet[value % 38]);
        value /= 38;
    }
    std::reverse(out.begin(), out.end());
    return out;
}

std::uint64_t ReadLe64(const unsigned char* p) {
    std::uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v |= static_cast<std::uint64_t>(p[i]) << (i * 8);
    return v;
}

std::uint32_t ReadLe32(const unsigned char* p) {
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}

std::string RandomHex16Bytes() {
    unsigned char raw[16]{};
    if (BCryptGenRandom(nullptr, raw, sizeof raw, BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        const std::uint64_t t = GetTickCount64();
        const std::uint64_t pid = GetCurrentProcessId();
        for (int i = 0; i < 8; ++i) {
            raw[i] = static_cast<unsigned char>((t >> (i * 8)) & 0xFF);
            raw[i + 8] = static_cast<unsigned char>((pid >> (i * 8)) & 0xFF);
        }
    }
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(32);
    for (const unsigned char b : raw) {
        out.push_back(kHex[b >> 4]);
        out.push_back(kHex[b & 0xF]);
    }
    return out;
}

std::string TrimAscii(std::string value) {
    while (!value.empty() && (value.front() == ' ' || value.front() == '\t' || value.front() == '\r' || value.front() == '\n'))
        value.erase(value.begin());
    while (!value.empty() && (value.back() == ' ' || value.back() == '\t' || value.back() == '\r' || value.back() == '\n'))
        value.pop_back();
    return value;
}

std::string LowerAscii(std::string value) {
    for (char& c : value)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return value;
}

std::string NormalizeCdnDir(std::string base) {
    if (base.empty()) return {};
    while (!base.empty() && base.back() == '/') base.pop_back();
    base.push_back('/');
    const std::string suffix = kDefaultCdnPathSuffix;
    if (base.size() < suffix.size() || base.compare(base.size() - suffix.size(), suffix.size(), suffix) != 0)
        base += suffix;
    return base;
}

std::vector<std::string> CdnCandidates(const std::string& primary, const std::vector<std::string>& backups,
                                       const std::string& filename) {
    std::vector<std::string> urls;
    auto add = [&](const std::string& base) {
        const std::string dir = NormalizeCdnDir(base);
        if (dir.empty()) return;
        const std::string url = dir + filename;
        if (std::find(urls.begin(), urls.end(), url) == urls.end()) urls.push_back(url);
    };
    add(primary);
    for (const std::string& backup : backups) add(backup);
    return urls;
}

bool ComputeFileCrc32(const std::wstring& path, std::uint64_t& outSize, std::uint32_t& outCrc32,
                      const std::atomic<bool>* cancel = nullptr) {
    outSize = 0;
    outCrc32 = 0;
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                              FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    std::vector<unsigned char> buffer(1u << 20);
    std::uint32_t crc = MZ_CRC32_INIT;
    std::uint64_t size = 0;
    bool ok = true;
    for (;;) {
        if (cancel && cancel->load()) {
            ok = false;
            break;
        }
        DWORD got = 0;
        if (!ReadFile(file, buffer.data(), static_cast<DWORD>(buffer.size()), &got, nullptr)) {
            ok = false;
            break;
        }
        if (got == 0) break;
        crc = static_cast<std::uint32_t>(mz_crc32(crc, buffer.data(), got));
        size += got;
    }
    CloseHandle(file);
    if (!ok) return false;
    outSize = size;
    outCrc32 = crc;
    return true;
}

bool FileMatchesSizeCrc(const std::wstring& path, std::uint64_t expectedSize, std::uint32_t expectedCrc32,
                        const std::atomic<bool>* cancel = nullptr) {
    if (!FileExists(path)) return false;
    if (FileSize(path) != expectedSize) return false;
    std::uint64_t actualSize = 0;
    std::uint32_t actualCrc = 0;
    return ComputeFileCrc32(path, actualSize, actualCrc, cancel) && actualSize == expectedSize &&
           actualCrc == expectedCrc32;
}

bool ParseContentRangeStart(const std::string& header, std::uint64_t expectedStart, std::uint64_t expectedTotal) {
    if (header.rfind("bytes ", 0) != 0) return false;
    const std::size_t dash = header.find('-', 6);
    const std::size_t slash = header.find('/', 6);
    if (dash == std::string::npos || slash == std::string::npos || dash >= slash) return false;
    const std::uint64_t start = std::strtoull(header.substr(6, dash - 6).c_str(), nullptr, 10);
    const std::string totalStr = header.substr(slash + 1);
    if (start != expectedStart) return false;
    if (expectedTotal > 0 && totalStr != "*") {
        const std::uint64_t total = std::strtoull(totalStr.c_str(), nullptr, 10);
        if (total != expectedTotal) return false;
    }
    return true;
}

enum class FetchOutcome { Ok, Cancelled, Failed };

FetchOutcome DownloadSingleUrlToPart(HttpClient& http, const std::string& url, const std::wstring& partPath,
                                     std::uint64_t expectedSize, bool allowResume, bool allowGzip,
                                     std::uint64_t maxBytes, const std::atomic<bool>& cancel,
                                     const std::function<bool(std::uint64_t, std::uint64_t)>& onProgress,
                                     std::string& error) {
    error.clear();
    std::string why;
    if (!IsAllowedUrl(url, why)) {
        error = "CDN URL refused: " + why;
        return FetchOutcome::Failed;
    }
    if (!MakeDirs(ParentDir(partPath))) {
        error = "cannot create staging folder";
        return FetchOutcome::Failed;
    }
    std::uint64_t existing = 0;
    if (allowResume && FileExists(partPath)) {
        existing = FileSize(partPath);
        if (expectedSize > 0 && existing == expectedSize) return FetchOutcome::Ok;
        if (expectedSize > 0 && existing > expectedSize) {
            RemoveFile(partPath);
            existing = 0;
        }
    } else if (FileExists(partPath)) {
        RemoveFile(partPath);
    }

    std::vector<HttpHeader> headers = {
        {"User-Agent", kUnityUserAgent},
        {"Accept", "*/*"},
    };
    if (allowResume && existing > 0) headers.push_back({"Range", "bytes=" + std::to_string(existing) + "-"});

    HANDLE file = INVALID_HANDLE_VALUE;
    std::uint64_t received = 0;
    std::uint64_t total = expectedSize;
    bool cancelled = false;
    bool failed = false;
    bool writeFailed = false;
    auto lastTick = std::chrono::steady_clock::now();

    auto closeFile = [&] {
        if (file != INVALID_HANDLE_VALUE) {
            CloseHandle(file);
            file = INVALID_HANDLE_VALUE;
        }
    };

    const HttpResult res = http.Get(
        url, headers,
        [&](const HttpResult& h) {
            if (cancel.load()) {
                cancelled = true;
                return false;
            }
            if (allowResume && existing > 0 && h.status == 206 &&
                ParseContentRangeStart(h.contentRange, existing, expectedSize)) {
                file = CreateFileW(partPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                   FILE_ATTRIBUTE_NORMAL, nullptr);
                if (file == INVALID_HANDLE_VALUE) {
                    writeFailed = true;
                    return false;
                }
                LARGE_INTEGER offset{};
                offset.QuadPart = static_cast<LONGLONG>(existing);
                if (!SetFilePointerEx(file, offset, nullptr, FILE_BEGIN)) {
                    writeFailed = true;
                    return false;
                }
                received = existing;
            } else if (h.status == 200) {
                file = CreateFileW(partPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                                   FILE_ATTRIBUTE_NORMAL, nullptr);
                if (file == INVALID_HANDLE_VALUE) {
                    writeFailed = true;
                    return false;
                }
                received = 0;
                if (total == 0 && h.hasContentLength) total = h.contentLength;
            } else {
                failed = true;
                error = "HTTP " + std::to_string(h.status);
                return false;
            }
            if (onProgress && !onProgress(received, total)) {
                cancelled = true;
                return false;
            }
            return true;
        },
        [&](const void* data, std::size_t size) {
            if (cancel.load()) {
                cancelled = true;
                return false;
            }
            if (file == INVALID_HANDLE_VALUE) {
                writeFailed = true;
                return false;
            }
            if (maxBytes > 0 && received + size > maxBytes) {
                writeFailed = true;
                error = "response exceeds size limit";
                return false;
            }
            DWORD written = 0;
            if (!WriteFile(file, data, static_cast<DWORD>(size), &written, nullptr) || written != size) {
                writeFailed = true;
                error = "cannot write staging file";
                return false;
            }
            received += size;
            const auto now = std::chrono::steady_clock::now();
            if (onProgress && ((total > 0 && received >= total) ||
                               std::chrono::duration_cast<std::chrono::milliseconds>(now - lastTick).count() >= 200)) {
                lastTick = now;
                if (!onProgress(received, total)) {
                    cancelled = true;
                    return false;
                }
            }
            return true;
        });
    closeFile();

    if (cancelled || cancel.load()) {
        if (!allowResume) RemoveFile(partPath);
        error = "cancelled";
        return FetchOutcome::Cancelled;
    }
    if (writeFailed || failed || !res.completed || (res.status != 200 && res.status != 206)) {
        if (error.empty()) error = res.error.empty() ? ("HTTP " + std::to_string(res.status)) : res.error;
        if (!allowResume) RemoveFile(partPath);
        return FetchOutcome::Failed;
    }

    if (allowGzip && HasGzipMagic(partPath)) {
        const std::wstring decoded = partPath + L".decoded";
        RemoveFile(decoded);
        const GzipDecodeResult gz = DecodeGzipFile(partPath, decoded, maxBytes, false, cancel);
        if (gz == GzipDecodeResult::Cancelled) {
            RemoveFile(partPath);
            RemoveFile(decoded);
            error = "cancelled";
            return FetchOutcome::Cancelled;
        }
        if (gz != GzipDecodeResult::Ok) {
            RemoveFile(partPath);
            RemoveFile(decoded);
            error = gz == GzipDecodeResult::Size ? "gzip manifest exceeds size limit" : "invalid gzip manifest";
            return FetchOutcome::Failed;
        }
        if (!MoveFileExW(decoded.c_str(), partPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            RemoveFile(partPath);
            RemoveFile(decoded);
            error = "cannot move decoded manifest";
            return FetchOutcome::Failed;
        }
    }
    return FetchOutcome::Ok;
}

bool LooksLikeFourPartVersion(std::string_view v) {
    if (v.empty() || v.size() > 32) return false;
    int dots = 0;
    bool partHasDigit = false;
    for (const char c : v) {
        if (c == '.') {
            if (!partHasDigit) return false;
            ++dots;
            partHasDigit = false;
        } else if (c >= '0' && c <= '9') {
            partHasDigit = true;
        } else {
            return false;
        }
    }
    return partHasDigit && dots == 3;
}

std::uint64_t ParseRevNumber(const std::string& rev) {
    return IsDigits(rev, 12) ? std::strtoull(rev.c_str(), nullptr, 10) : 0;
}

bool CheckHashFileMatches(const std::wstring& bytesPath, const std::wstring& hashPath, std::string& outMd5) {
    outMd5.clear();
    if (!Md5File(bytesPath, outMd5)) return false;
    if (!FileExists(hashPath)) return true;
    std::string text;
    if (!ReadFileBytes(hashPath, text, 128)) return false;
    text = LowerAscii(TrimAscii(text));
    if (text.size() != 32) return false;
    return text == outMd5;
}

}  // namespace

bool ParseYooAssetManifestHeader(const std::string& data, std::string& package, std::string& revision,
                                 std::string& error) {
    package.clear();
    revision.clear();
    error.clear();
    if (data.size() < 4 || data[0] != 'O' || data[1] != 'O' || data[2] != 'Y' || data[3] != '\0') {
        error = "not a YooAsset manifest (OOY\\0 missing)";
        return false;
    }
    std::size_t at = 4;
    auto readLStr = [&](std::string& out) {
        if (at + 2 > data.size()) return false;
        const std::size_t len = static_cast<std::size_t>(static_cast<unsigned char>(data[at])) |
                                (static_cast<std::size_t>(static_cast<unsigned char>(data[at + 1])) << 8);
        at += 2;
        if (at + len > data.size()) return false;
        out.assign(data, at, len);
        at += len;
        return true;
    };
    std::string version, pipeline;
    if (!readLStr(version) || version.empty()) {
        error = "manifest format version missing";
        return false;
    }
    for (const char c : version) {
        if (!((c >= '0' && c <= '9') || c == '.')) {
            error = "manifest format version invalid";
            return false;
        }
    }
    if (at + 11 > data.size()) {
        error = "manifest header truncated";
        return false;
    }
    at += 11;  // 3 bools + OutputNameStyle (u32) + BuildBundleType (u32)
    if (!readLStr(pipeline) || !readLStr(package) || !readLStr(revision)) {
        error = "manifest header strings truncated";
        return false;
    }
    if (package.empty() || revision.empty() || !IsDigits(revision, 12)) {
        error = "manifest package or revision invalid";
        return false;
    }
    return true;
}

bool ParseYooAssetTailPacks(const std::string& data, std::vector<YooAssetPackRecord>& out, std::string& error) {
    out.clear();
    error.clear();
    std::string pkg, rev;
    if (!ParseYooAssetManifestHeader(data, pkg, rev, error)) return false;
    if (data.size() < 48) {
        error = "manifest too small for tail pack records";
        return false;
    }
    std::size_t pos = data.size() - 16;
    while (pos >= 32) {
        const auto* tail = reinterpret_cast<const unsigned char*>(data.data() + pos);
        const auto rawSize = static_cast<std::int64_t>(ReadLe64(tail));
        const std::uint32_t bundleCount = ReadLe32(tail + 8);
        const std::uint32_t crc32 = ReadLe32(tail + 12);
        if (rawSize <= 0 || rawSize > 2000000000ll || bundleCount > 500000u) break;

        const auto* head = reinterpret_cast<const unsigned char*>(data.data() + (pos - 32));
        const std::uint64_t u0 = ReadLe64(head);
        const std::uint64_t u1 = ReadLe64(head + 8);
        const std::string filename = DecodeU64B38(u0) + DecodeU64B38(u1);
        if (!IsSafeBundleName(filename)) break;

        YooAssetPackRecord rec;
        rec.filename = filename;
        rec.size = static_cast<std::uint64_t>(rawSize);
        rec.bundleCount = bundleCount;
        rec.crc32 = crc32;
        out.push_back(std::move(rec));
        if (pos < 48) break;
        pos -= 48;
    }
    std::reverse(out.begin(), out.end());
    if (out.empty()) {
        error = "no valid tail pack records found in manifest";
        return false;
    }
    return true;
}

bool QueryUpstreamPatch(HttpClient& http, const std::string& localClientVersion, UpstreamPatchInfo& out,
                        std::string& error, const std::string& patchApiUrl, const std::string& localHotVersion) {
    out = {};
    error.clear();
    std::string why;
    if (!IsAllowedOfficialApiUrl(patchApiUrl, why)) {
        error = "refusing patch API URL: " + why;
        return false;
    }

    const std::string apiVersion =
        LooksLikeFourPartVersion(localClientVersion) ? localClientVersion : std::string(kOfficialAppVersion);
    const std::string hotVersion = localHotVersion.empty() ? std::string("0.0.0.0.0") : localHotVersion;
    const auto now = std::chrono::system_clock::now();
    const std::int64_t ts = std::chrono::duration_cast<std::chrono::seconds>(now.time_since_epoch()).count();

    Json req = Json::Object();
    req.Set("zoneId", Json::Int(908));
    req.Set("buildPipe", Json::Int(1));
    req.Set("channel", Json::String("ob1.0_jp"));
    req.Set("jobName", Json::String("P3.Daily.PC.JP.OB1.0.Release"));
    req.Set("version", Json::String(apiVersion));
    req.Set("hotVersion", Json::String(hotVersion));
    req.Set("timestamp", Json::Int(ts));
    req.Set("udid", Json::String(RandomHex16Bytes()));
    req.Set("account", Json::String(""));
    req.Set("mac", Json::String(""));
    req.Set("lang", Json::String("jp"));
    req.Set("subchannel", Json::String(""));
    req.Set("serverTag", Json::Int(0));

    const std::string rawBody = DumpJsonCompact(req);
    std::string sign;
    if (!Sha256String(rawBody + kOfficialLaunchSecret, sign)) {
        error = "cannot compute client_sign";
        return false;
    }

    const std::vector<HttpHeader> headers = {
        {"User-Agent", kUnityUserAgent},
        {"Accept", "application/json"},
        {"Content-Type", "application/json"},
        {"client_sign", sign},
    };
    std::string responseBody;
    std::string stopError;
    const HttpResult res = http.Post(
        patchApiUrl, headers, rawBody,
        [&](const HttpResult& h) {
            if (h.hasContentLength && h.contentLength > (1u << 20)) {
                stopError = "patch API response too large";
                return false;
            }
            return true;
        },
        [&](const void* data, std::size_t size) {
            if (responseBody.size() + size > (1u << 20)) {
                stopError = "patch API response too large";
                return false;
            }
            responseBody.append(static_cast<const char*>(data), size);
            return true;
        });
    if (!stopError.empty()) {
        error = stopError;
        return false;
    }
    if (!res.completed) {
        error = res.error.empty() ? "patch API request failed" : res.error;
        return false;
    }
    if (res.status != 200) {
        error = "patch API returned HTTP " + std::to_string(res.status);
        return false;
    }

    Json doc;
    if (!ParseJson(responseBody, doc, error) || !doc.isObject()) {
        if (error.empty()) error = "patch API returned non-JSON";
        return false;
    }
    const Json* code = doc.Find("code");
    if (code && code->isInteger() && code->asInt() != 0) {
        const Json* msg = doc.Find("message");
        error = "patch API code " + std::to_string(code->asInt()) +
                (msg && msg->isString() ? (" " + msg->asString()) : std::string());
        return false;
    }
    const Json* data = doc.Find("data");
    if (!data || !data->isObject()) {
        error = "patch API response missing data";
        return false;
    }
    if (const Json* ver = data->Find("version"); ver && ver->isString()) out.version = ver->asString();
    if (const Json* pkgUrl = data->Find("pkgUrl"); pkgUrl && pkgUrl->isString()) out.pkgUrl = pkgUrl->asString();
    if (const Json* cdn = data->Find("cdn"); cdn && cdn->isString()) out.cdnBase = NormalizeCdnDir(cdn->asString());
    if (const Json* backups = data->Find("cdnBak"); backups && backups->isArray()) {
        for (const Json& item : backups->items()) {
            if (item.isString() && !item.asString().empty()) out.cdnBackups.push_back(NormalizeCdnDir(item.asString()));
        }
    }
    if (const Json* hotSlots = data->Find("hotSlots"); hotSlots && hotSlots->isObject()) {
        if (const Json* releaseHot = hotSlots->Find("releaseHot"); releaseHot && releaseHot->isString()) {
            out.releaseHot = releaseHot->asString();
            static constexpr const char* kAllPackages[5] = {
                "static_package",
                "raw_base_package",
                "default_package",
                "raw_nostreaming_package",
                "raw_streaming_package",
            };
            std::size_t at = 0;
            std::size_t idx = 0;
            while (at <= out.releaseHot.size() && idx < 5) {
                const std::size_t dot = out.releaseHot.find('.', at);
                const std::string part = out.releaseHot.substr(at, dot == std::string::npos ? std::string::npos : dot - at);
                if (!part.empty()) out.packageRevisions[kAllPackages[idx]] = part;
                ++idx;
                if (dot == std::string::npos) break;
                at = dot + 1;
            }
        }
    }
    std::uint64_t bestRev = 0;
    for (const char* pkg : kDeltaPackages) {
        const auto it = out.packageRevisions.find(pkg);
        if (it == out.packageRevisions.end() || !IsDigits(it->second, 12)) continue;
        const std::uint64_t num = ParseRevNumber(it->second);
        if (num >= bestRev) {
            bestRev = num;
            out.latestRevision = it->second;
        }
    }
    if (out.packageRevisions.empty() || out.latestRevision.empty()) {
        error = "patch API response missing hotSlots.releaseHot package revisions";
        return false;
    }
    return true;
}

bool PlanGameUpdate(HttpClient& http, const std::wstring& gameDir, const std::wstring& stateRoot,
                    const std::wstring& stagingDir, const UpstreamPatchInfo& upstream, GameUpdatePlan& plan,
                    std::atomic<bool>& cancel, const ProgressFn& progress, std::string& error) {
    plan = {};
    error.clear();
    if (!IsGameDir(gameDir)) {
        error = "invalid game directory";
        return false;
    }
    plan.gameDir = gameDir;
    plan.cdnBase = NormalizeCdnDir(upstream.cdnBase);
    for (const std::string& b : upstream.cdnBackups) plan.cdnBackups.push_back(NormalizeCdnDir(b));
    plan.targetRevision = upstream.latestRevision;

    const RevisionInfo local = DetectLocalRevision(gameDir);
    if (local.valid) plan.localRevision = Narrow(local.revision);

    // Major client update check: compare local static_package revision vs upstream static_package
    // (never compare <game>\manifest.json launcher version against /patch data.version).
    const auto upstreamStatic = upstream.packageRevisions.find("static_package");
    const auto localStatic = local.packageRevisions.find(L"static_package");
    if (upstreamStatic != upstream.packageRevisions.end() && localStatic != local.packageRevisions.end() &&
        !upstreamStatic->second.empty() && !localStatic->second.empty() &&
        Narrow(localStatic->second) != upstreamStatic->second) {
        plan.majorClientUpdateRequired = true;
        plan.majorUpdateReason = "static_package revision changed from " + Narrow(localStatic->second) + " to " +
                                 upstreamStatic->second;
        return true;
    }
    if (!upstream.pkgUrl.empty()) {
        plan.majorClientUpdateRequired = true;
        plan.majorUpdateReason = "upstream requires a full client package update";
        return true;
    }
    if (plan.cdnBase.empty() && plan.cdnBackups.empty()) {
        error = "no CDN base URL available";
        return false;
    }

    // Build size-indexed lookup of verified local .apbak cache entries (lazy CRC32 on size hit).
    std::vector<OriginalEntry> indexEntries;
    ReadOriginalsIndex(stateRoot, indexEntries);
    struct CacheCandidate {
        std::wstring path;
        std::string targetLower;
        std::uint64_t size = 0;
        bool crcComputed = false;
        std::uint32_t crc32 = 0;
    };
    std::vector<CacheCandidate> cache;
    std::set<std::wstring> seenCachePaths;
    for (const OriginalEntry& entry : indexEntries) {
        std::wstring slot;
        std::string slotErr;
        if (!ResolveOriginalsRelative(stateRoot, entry.stored, slot, slotErr)) continue;
        if (!FileExists(slot)) continue;
        std::wstring lower = slot;
        for (wchar_t& c : lower) c = static_cast<wchar_t>(towlower(c));
        if (!seenCachePaths.insert(lower).second) continue;
        const std::uint64_t actualSize = FileSize(slot);
        if (entry.beforeSize > 0 && actualSize != entry.beforeSize) continue;
        cache.push_back({slot, LowerAscii(entry.target), actualSize, false, 0});
    }

    auto findInCache = [&](std::uint64_t size, std::uint32_t crc32, const std::string& preferTargetLower = {}) -> std::wstring {
        for (CacheCandidate& c : cache) {
            if (!preferTargetLower.empty() && c.targetLower != preferTargetLower) continue;
            if (c.size != size) continue;
            if (!c.crcComputed) {
                std::uint64_t sz = 0;
                if (!ComputeFileCrc32(c.path, sz, c.crc32, &cancel)) continue;
                c.size = sz;
                c.crcComputed = true;
            }
            if (c.crc32 == crc32) return c.path;
        }
        return {};
    };

    const std::wstring manifestsStage = stagingDir + L"\\manifests";
    if (!MakeDirs(manifestsStage)) {
        error = "cannot create manifest staging folder";
        return false;
    }

    for (const char* pkg : kDeltaPackages) {
        if (cancel.load()) {
            error = "cancelled";
            return false;
        }
        const auto revIt = upstream.packageRevisions.find(pkg);
        if (revIt == upstream.packageRevisions.end() || !IsDigits(revIt->second, 12)) continue;
        const std::string rev = revIt->second;

        const std::string bytesName = "0release_" + std::string(pkg) + "_" + rev + ".bytes";
        const std::string hashName = "0release_" + std::string(pkg) + "_" + rev + ".hash";
        const std::wstring destDir = gameDir + L"\\" + kDataDir + L"\\" + kDeltaResDir + L"\\" + Widen(pkg) + L"\\ManifestFiles";
        const std::wstring destBytes = destDir + L"\\" + Widen(bytesName);
        const std::wstring destHash = destDir + L"\\" + Widen(hashName);
        const std::wstring stagedBytes = manifestsStage + L"\\" + Widen(bytesName);
        const std::wstring stagedHash = manifestsStage + L"\\" + Widen(hashName);

        if (progress && !progress("checking", 0, 0)) {
            error = "cancelled";
            return false;
        }

        // Download .bytes (allowing gzip-wrapped CDN responses).
        std::string dlErr;
        bool bytesFetched = false;
        for (const std::string& url : CdnCandidates(plan.cdnBase, plan.cdnBackups, bytesName)) {
            const FetchOutcome fo = DownloadSingleUrlToPart(http, url, stagedBytes, 0, false, true,
                                                            kMaxManifestUncompressedBytes, cancel, nullptr, dlErr);
            if (fo == FetchOutcome::Cancelled) {
                error = "cancelled";
                return false;
            }
            if (fo == FetchOutcome::Ok) {
                bytesFetched = true;
                break;
            }
        }
        if (!bytesFetched) {
            error = "failed to download manifest " + bytesName + ": " + dlErr;
            return false;
        }

        // Download .hash (optional fallback if missing on CDN, verified strictly if present).
        bool hasHash = false;
        for (const std::string& url : CdnCandidates(plan.cdnBase, plan.cdnBackups, hashName)) {
            std::string hashErr;
            const FetchOutcome fo = DownloadSingleUrlToPart(http, url, stagedHash, 0, false, true, 128, cancel, nullptr, hashErr);
            if (fo == FetchOutcome::Cancelled) {
                error = "cancelled";
                return false;
            }
            if (fo == FetchOutcome::Ok) {
                hasHash = true;
                break;
            }
        }

        std::string actualMd5;
        if (!Md5File(stagedBytes, actualMd5)) {
            error = "cannot hash manifest " + bytesName;
            return false;
        }
        if (hasHash) {
            std::string hashText;
            if (!ReadFileBytes(stagedHash, hashText, 128)) {
                error = "cannot read manifest hash " + hashName;
                return false;
            }
            hashText = LowerAscii(TrimAscii(hashText));
            if (hashText.size() != 32) {
                error = "invalid .hash format for " + hashName;
                return false;
            }
            if (hashText != actualMd5) {
                error = "manifest MD5 mismatch for " + bytesName;
                return false;
            }
        }

        std::string manifestData;
        if (!ReadFileBytes(stagedBytes, manifestData, static_cast<std::size_t>(kMaxManifestUncompressedBytes))) {
            error = "cannot read downloaded manifest " + bytesName;
            return false;
        }
        std::string headerPkg, headerRev;
        if (!ParseYooAssetManifestHeader(manifestData, headerPkg, headerRev, error)) {
            error = bytesName + ": " + error;
            return false;
        }
        if (headerPkg != pkg || headerRev != rev) {
            error = "manifest header mismatch for " + bytesName + ": got " + headerPkg + "/" + headerRev;
            return false;
        }

        std::vector<YooAssetPackRecord> records;
        if (!ParseYooAssetTailPacks(manifestData, records, error)) {
            error = bytesName + ": " + error;
            return false;
        }

        PlannedManifest pm;
        pm.package = pkg;
        pm.revision = rev;
        pm.bytesName = bytesName;
        pm.hashName = hashName;
        pm.bytesMd5 = actualMd5;
        pm.stagedBytes = stagedBytes;
        pm.stagedHash = stagedHash;
        pm.destBytes = destBytes;
        pm.destHash = destHash;
        pm.hasHash = hasHash;
        std::string existingMd5;
        pm.alreadyCurrent = FileExists(destBytes) && FileSize(destBytes) == manifestData.size() &&
                            CheckHashFileMatches(destBytes, hasHash ? destHash : std::wstring(), existingMd5) &&
                            existingMd5 == actualMd5;
        plan.manifests.push_back(std::move(pm));

        const std::wstring builtinPkgDir = gameDir + L"\\" + kDataDir + L"\\" + kResDir + L"\\" + Widen(pkg);
        const std::wstring deltaBundleDir = gameDir + L"\\" + kDataDir + L"\\" + kDeltaResDir + L"\\" + Widen(pkg) + L"\\BundleFiles";

        for (const YooAssetPackRecord& rec : records) {
            if (cancel.load()) {
                error = "cancelled";
                return false;
            }
            const std::wstring builtinPath = builtinPkgDir + L"\\" + Widen(rec.filename);
            if (FileMatchesSizeCrc(builtinPath, rec.size, rec.crc32, &cancel)) {
                ++plan.skippedBuiltinCount;
                continue;
            }
            // If a translation is currently installed over this built-in file, its verified vanilla
            // copy sits in originals\index.json and RestoreInstall will put it back before commit.
            if (FileExists(builtinPath)) {
                const std::string builtinRelLower =
                    LowerAscii("AzurPromiliaJP_Data/StreamingAssets/.res/" + std::string(pkg) + "/" + rec.filename);
                if (!findInCache(rec.size, rec.crc32, builtinRelLower).empty()) {
                    ++plan.skippedBuiltinCount;
                    continue;
                }
            }
            const std::wstring deltaPath = deltaBundleDir + L"\\" + Widen(rec.filename);
            if (FileMatchesSizeCrc(deltaPath, rec.size, rec.crc32, &cancel)) {
                ++plan.skippedCleanCount;
                continue;
            }

            PlannedPackFile pf;
            pf.package = pkg;
            pf.filename = rec.filename;
            pf.targetRel = "AzurPromiliaJP_Data/.res/" + std::string(pkg) + "/BundleFiles/" + rec.filename;
            pf.destPath = deltaPath;
            pf.size = rec.size;
            pf.crc32 = rec.crc32;
            const std::wstring cached = findInCache(rec.size, rec.crc32);
            if (!cached.empty()) {
                pf.fromLocalCache = true;
                pf.localCachePath = cached;
                ++plan.reusedCacheCount;
                plan.reusedCacheBytes += rec.size;
            } else {
                plan.downloadBytes += rec.size;
            }
            plan.totalBytes += rec.size;
            plan.files.push_back(std::move(pf));
        }
    }

    if (plan.manifests.empty()) {
        error = "no delta package manifests found in upstream patch info";
        return false;
    }
    return true;
}

bool ApplyGameUpdate(HttpClient& http, const GameUpdatePlan& plan, const std::wstring& stateRoot,
                     const std::wstring& backupsRoot, const std::wstring& stagingDir, const GameUpdateOptions& opts,
                     GameUpdateReport& report, std::wstring& message, std::string* code) {
    report = {};
    message.clear();
    if (code) code->clear();
    auto fail = [&](const char* errCode, std::wstring msg) {
        report.code = errCode;
        if (code) *code = errCode;
        message = std::move(msg);
        return false;
    };
    const RunningProbe running =
        opts.gameRunning ? opts.gameRunning : RunningProbe([] { return GameProcessesRunning(IsProcessRunning); });
    if (running()) return fail("E_GAME_RUNNING", msg::FromUtf8(msg::kGameRunning));
    if (plan.majorClientUpdateRequired) {
        return fail("E_GAME_MAJOR_UPDATE",
                    L"Требуется крупное обновление клиента через официальный лаунчер Yostar.");
    }
    if (!IsGameDir(plan.gameDir)) return fail("E_GAME_INVALID", msg::FromUtf8(msg::kGameInvalid));
    if (plan.manifests.empty()) return fail("E_GAME_UPDATE_PLAN", L"План обновления игры пуст.");

    std::atomic<bool> localCancel{false};
    const std::atomic<bool>& cancel = opts.cancel ? *opts.cancel : localCancel;

    // 1. If a translation is currently installed, restore originals first (keeping .apbak cache!).
    if (HasInstallState(stateRoot)) {
        if (opts.stageNote) opts.stageNote(L"Возвращаем оригиналы перед обновлением игры…");
        std::wstring restoreMsg;
        std::string restoreCode;
        if (!RestoreInstall(plan.gameDir, stateRoot, backupsRoot, running, restoreMsg, &restoreCode) &&
            restoreCode != "E_RESTORE_NONE") {
            return fail(restoreCode.empty() ? "E_RESTORE_PARTIAL" : restoreCode.c_str(), restoreMsg);
        }
    }

    // 2. Stage every needed pack file (local cache copy or CDN download with resume & CRC32 check).
    std::uint64_t doneBytes = 0;
    auto stagePathFor = [&](const PlannedPackFile& pf) {
        return stagingDir + L"\\" + Widen(pf.package) + L"\\BundleFiles\\" + Widen(pf.filename);
    };

    for (const PlannedPackFile& pf : plan.files) {
        if (cancel.load()) return fail("E_CANCELLED", L"Обновление игры отменено.");
        if (running()) return fail("E_GAME_RUNNING", msg::FromUtf8(msg::kGameRunning));

        const std::wstring staged = stagePathFor(pf);
        const std::wstring part = staged + L".part";
        if (!MakeDirs(ParentDir(staged))) return fail("E_GAME_UPDATE_IO", L"Не удалось создать папку подготовки.");

        if (pf.fromLocalCache) {
            if (opts.stageNote) opts.stageNote(L"Из локального кэша: " + Widen(pf.filename));
            std::string copyErr;
            if (!CopyFileAtomic(pf.localCachePath, staged, copyErr) ||
                !FileMatchesSizeCrc(staged, pf.size, pf.crc32, &cancel)) {
                RemoveFile(staged);
                return fail("E_GAME_UPDATE_CACHE", L"Локальная копия не прошла проверку CRC32: " + Widen(pf.filename));
            }
            doneBytes += pf.size;
            report.cachedFiles += 1;
            report.cachedBytes += pf.size;
            if (opts.progress && !opts.progress("verifying", doneBytes, plan.totalBytes)) {
                return fail("E_CANCELLED", L"Обновление игры отменено.");
            }
            continue;
        }

        if (opts.stageNote) opts.stageNote(L"Скачиваем: " + Widen(pf.filename));
        const auto urls = CdnCandidates(plan.cdnBase, plan.cdnBackups, pf.filename);
        bool fetched = false;
        std::string lastErr;
        for (const std::string& url : urls) {
            const auto progCb = [&](std::uint64_t fileDone, std::uint64_t) {
                return !opts.progress || opts.progress("downloading", doneBytes + fileDone, plan.totalBytes);
            };
            const FetchOutcome fo =
                DownloadSingleUrlToPart(http, url, part, pf.size, true, false, pf.size, cancel, progCb, lastErr);
            if (fo == FetchOutcome::Cancelled) {
                return fail("E_CANCELLED", L"Обновление игры отменено.");
            }
            if (fo == FetchOutcome::Ok) {
                if (!FileMatchesSizeCrc(part, pf.size, pf.crc32, &cancel)) {
                    RemoveFile(part);
                    lastErr = "size/CRC32 mismatch";
                    continue;
                }
                if (!MoveFileExW(part.c_str(), staged.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
                    RemoveFile(part);
                    lastErr = "cannot finalize staged file";
                    continue;
                }
                fetched = true;
                break;
            }
        }
        if (!fetched) {
            return fail("E_GAME_UPDATE_DOWNLOAD",
                        L"Не удалось скачать файл игры " + Widen(pf.filename) + L": " + Widen(lastErr));
        }
        doneBytes += pf.size;
        report.downloadedFiles += 1;
        report.downloadedBytes += pf.size;
    }

    // 3. Commit package-by-package: ALL bundles for <pkg> first, then its manifest (.bytes + .hash).
    for (const PlannedManifest& pm : plan.manifests) {
        if (cancel.load()) return fail("E_CANCELLED", L"Обновление игры отменено.");
        if (running()) return fail("E_GAME_RUNNING", msg::FromUtf8(msg::kGameRunning));

        if (opts.stageNote) opts.stageNote(L"Устанавливаем пакет: " + Widen(pm.package));
        for (const PlannedPackFile& pf : plan.files) {
            if (pf.package != pm.package) continue;
            const std::wstring staged = stagePathFor(pf);
            std::string copyErr;
            if (!CopyFileAtomic(staged, pf.destPath, copyErr) ||
                !FileMatchesSizeCrc(pf.destPath, pf.size, pf.crc32, nullptr)) {
                return fail("E_GAME_UPDATE_COMMIT",
                            L"Не удалось записать файл пакета " + Widen(pf.filename) + L": " + Widen(copyErr));
            }
        }

        // Only after every bundle of this package succeeded, commit the manifest (.bytes & .hash).
        std::string copyErr;
        if (!FileExists(pm.stagedBytes)) {
            return fail("E_GAME_UPDATE_MANIFEST", L"Не найден подготовленный манифест: " + Widen(pm.bytesName));
        }
        if (!CopyFileAtomic(pm.stagedBytes, pm.destBytes, copyErr)) {
            return fail("E_GAME_UPDATE_COMMIT",
                        L"Не удалось записать манифест " + Widen(pm.bytesName) + L": " + Widen(copyErr));
        }
        std::string committedMd5;
        if (!Md5File(pm.destBytes, committedMd5) || committedMd5 != pm.bytesMd5) {
            return fail("E_GAME_UPDATE_COMMIT", L"Манифест не прошёл проверку MD5: " + Widen(pm.bytesName));
        }
        if (pm.hasHash && FileExists(pm.stagedHash)) {
            if (!CopyFileAtomic(pm.stagedHash, pm.destHash, copyErr)) {
                return fail("E_GAME_UPDATE_COMMIT",
                            L"Не удалось записать хеш манифеста " + Widen(pm.hashName) + L": " + Widen(copyErr));
            }
        }
        ++report.committedManifests;
    }

    DeleteTree(stagingDir);
    PruneOriginalsCache(stateRoot, plan.targetRevision);
    LogInfo(L"игра обновлена до ревизии " + Widen(plan.targetRevision) + L": скачано " +
            std::to_wstring(report.downloadedFiles) + L", из кэша " + std::to_wstring(report.cachedFiles));
    message = L"Игра обновлена до ревизии " + Widen(plan.targetRevision) + L".";
    return true;
}

}  // namespace blueward
