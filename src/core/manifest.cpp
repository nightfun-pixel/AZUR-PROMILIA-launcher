#include "core/manifest.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <initializer_list>
#include <set>
#include <utility>

#include "core/json.h"
#include "core/sha256.h"
#include "core/text.h"

namespace blueward {

namespace {

const char* kDataPrefix = "AzurPromiliaJP_Data/";
const char* kReleasePrefix = "https://github.com/nightfun-pixel/ap-launcher/releases/";
const char* kGameCdnBaseUrl =
    "https://launcher-pkg-azupro-jp.yo-star.com/AZUPRO_JP-1.0.2-game/";

bool IsDigits(std::string_view value, std::size_t maxLength) {
    if (value.empty() || value.size() > maxLength) return false;
    for (const char c : value)
        if (c < '0' || c > '9') return false;
    return true;
}

// The wide set's own release tag: `patch-<revision>-r<N>`.  Only a schema 2 document may name it;
// schema 1 keeps the bare `patch-<revision>` so 0.1.9/0.1.10 resolve exactly what they always did.
bool WideTagFor(std::string_view tag, std::string_view revision) {
    const std::string prefix = "patch-" + std::string(revision);
    if (tag.size() <= prefix.size() + 2) return false;
    if (tag.compare(0, prefix.size(), prefix) != 0) return false;
    if (tag.compare(prefix.size(), 2, "-r") != 0) return false;
    const std::string_view number = tag.substr(prefix.size() + 2);
    if (number.size() > 6) return false;
    for (const char c : number)
        if (c < '0' || c > '9') return false;
    return true;
}

// The numeric revision of a wide tag, or an empty string when the tag is not one.
std::string WideTagRevision(std::string_view tag) {
    const std::string_view prefix = "patch-";
    if (tag.rfind(prefix, 0) != 0) return {};
    const std::size_t dash = tag.rfind("-r");
    if (dash == std::string_view::npos || dash <= prefix.size()) return {};
    const std::string revision(tag.substr(prefix.size(), dash - prefix.size()));
    if (!WideTagFor(tag, revision)) return {};
    return revision;
}

std::string LowerAscii(std::string value) {
    for (char& c : value)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return value;
}

struct UrlParts {
    std::string scheme, host, port, path, query;
    bool hasQuery = false, hasFragment = false, credentials = false, ipLiteral = false, trailingDot = false;
    bool valid = false;
};

UrlParts SplitUrl(std::string_view url) {
    UrlParts parts;
    const std::size_t schemeEnd = url.find("://");
    if (schemeEnd == std::string_view::npos) return parts;
    parts.scheme = LowerAscii(std::string(url.substr(0, schemeEnd)));
    if (parts.scheme != "http" && parts.scheme != "https") return parts;
    std::string_view rest = url.substr(schemeEnd + 3);
    const std::size_t authorityEnd = rest.find_first_of("/?#");
    const std::string_view authority = rest.substr(0, authorityEnd);
    const std::string_view tail = authorityEnd == std::string_view::npos ? std::string_view() : rest.substr(authorityEnd);
    if (authority.find('@') != std::string_view::npos) {
        parts.credentials = true;
        return parts;
    }
    if (authority.empty()) return parts;
    std::string_view host = authority;
    const std::size_t colon = authority.rfind(':');
    if (authority.front() == '[') {
        const std::size_t close = authority.find(']');
        if (close == std::string_view::npos) return parts;
        host = authority.substr(0, close + 1);
        parts.ipLiteral = true;
        if (close + 1 < authority.size() && authority[close + 1] == ':') parts.port = std::string(authority.substr(close + 2));
    } else if (colon != std::string_view::npos && authority.find(':') == colon) {
        host = authority.substr(0, colon);
        parts.port = std::string(authority.substr(colon + 1));
    }
    parts.host = LowerAscii(std::string(host));
    if (parts.host.empty()) return parts;
    if (parts.host.back() == '.') {
        parts.trailingDot = true;
        parts.host.pop_back();
    }
    if (!parts.ipLiteral) {
        bool onlyDigitsAndDots = true;
        for (const char c : parts.host)
            if (!((c >= '0' && c <= '9') || c == '.')) onlyDigitsAndDots = false;
        if (onlyDigitsAndDots && parts.host.find('.') != std::string::npos) parts.ipLiteral = true;
    }
    if (!parts.port.empty() && !IsDigits(parts.port, 5)) return parts;
    std::size_t pathEnd = tail.find_first_of("?#");
    parts.path = std::string(tail.substr(0, pathEnd));
    if (parts.path.empty()) parts.path = "/";
    if (pathEnd != std::string_view::npos && tail[pathEnd] == '?') {
        parts.hasQuery = true;
        const std::size_t hash = tail.find('#', pathEnd);
        parts.query = std::string(tail.substr(pathEnd + 1, hash == std::string_view::npos ? std::string_view::npos : hash - pathEnd - 1));
        pathEnd = hash;
    }
    if (pathEnd != std::string_view::npos && tail[pathEnd] == '#') parts.hasFragment = true;
    parts.valid = true;
    return parts;
}

bool IsLoopbackHost(const std::string& host) {
    return host == "localhost" || host == "127.0.0.1" || host == "[::1]" || host == "::1";
}

bool StandardHttpsPort(const UrlParts& parts) { return parts.port.empty() || parts.port == "443"; }

bool CanonicalGithubHttps(const UrlParts& parts) {
    return parts.valid && parts.scheme == "https" && parts.host == "github.com" && StandardHttpsPort(parts) && !parts.credentials &&
           !parts.trailingDot && !parts.ipLiteral && !parts.hasQuery && !parts.hasFragment;
}

bool Hex64(const Json* value, std::string& out) {
    if (!value || !value->isString()) return false;
    const std::string& text = value->asString();
    if (!IsSha256Hex(text)) return false;
    out = text;
    return true;
}

bool PositiveSize(const Json* value, std::uint64_t minBytes, std::uint64_t maxBytes, std::uint64_t& out) {
    if (!value || !value->isInteger()) return false;
    const std::int64_t size = value->asInt();
    if (size < static_cast<std::int64_t>(minBytes) || static_cast<std::uint64_t>(size) > maxBytes) return false;
    out = static_cast<std::uint64_t>(size);
    return true;
}

bool ExactKeys(const Json& object, std::initializer_list<const char*> keys) {
    if (!object.isObject() || object.members().size() != keys.size()) return false;
    for (const char* key : keys)
        if (!object.Find(key)) return false;
    return true;
}

// The same exact-key rule with an allowed optional key: every required key must be present, every
// member must be one of required/optional, and the object may not repeat a key (HasDuplicateKeys
// already refuses that for the whole document).
bool ExactKeysWithOptional(const Json& object, std::initializer_list<const char*> keys,
                           std::initializer_list<const char*> optional) {
    if (!object.isObject()) return false;
    for (const char* key : keys)
        if (!object.Find(key)) return false;
    for (const auto& member : object.members()) {
        bool known = false;
        for (const char* key : keys)
            if (member.first == key) known = true;
        for (const char* key : optional)
            if (member.first == key) known = true;
        if (!known) return false;
    }
    return true;
}

bool HasDuplicateKeys(const Json& value) {
    if (value.isObject()) {
        std::set<std::string> keys;
        for (const auto& member : value.members()) {
            if (!keys.insert(member.first).second) return true;
            if (HasDuplicateKeys(member.second)) return true;
        }
    } else if (value.isArray()) {
        for (const Json& item : value.items())
            if (HasDuplicateKeys(item)) return true;
    }
    return false;
}

int DepthOf(const Json& value) {
    if (value.isObject()) {
        int depth = 0;
        for (const auto& member : value.members()) depth = std::max(depth, DepthOf(member.second));
        return depth + 1;
    }
    if (value.isArray()) {
        int depth = 0;
        for (const Json& item : value.items()) depth = std::max(depth, DepthOf(item));
        return depth + 1;
    }
    return 1;
}

bool ValidUtf8(std::string_view text) {
    std::size_t i = 0;
    while (i < text.size()) {
        const unsigned char b = static_cast<unsigned char>(text[i]);
        if (b < 0x80) {
            ++i;
            continue;
        }
        int extra = 0;
        unsigned cp = 0;
        if (b >= 0xC2 && b <= 0xDF) {
            extra = 1;
            cp = b & 0x1F;
        } else if (b >= 0xE0 && b <= 0xEF) {
            extra = 2;
            cp = b & 0x0F;
        } else if (b >= 0xF0 && b <= 0xF4) {
            extra = 3;
            cp = b & 0x07;
        } else {
            return false;
        }
        if (i + extra >= text.size()) return false;
        for (int k = 0; k < extra; ++k) {
            const unsigned char c = static_cast<unsigned char>(text[i + 1 + k]);
            if ((c & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (c & 0x3F);
        }
        if (extra == 2 && (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF))) return false;
        if (extra == 3 && (cp < 0x10000 || cp > 0x10FFFF)) return false;
        i += static_cast<std::size_t>(extra) + 1;
    }
    return true;
}

bool ReservedName(std::string name) {
    name = LowerAscii(std::move(name));
    const std::size_t dot = name.find('.');
    if (dot != std::string::npos) name = name.substr(0, dot);
    if (name == "con" || name == "prn" || name == "aux" || name == "nul") return true;
    if (name.size() == 3 && (name.rfind("com", 0) == 0 || name.rfind("lpt", 0) == 0)) return name[2] >= '1' && name[2] <= '9';
    return false;
}

bool NumericVersion(const std::string& value) {
    if (value.empty() || value.size() > 32) return false;
    int parts = 0;
    std::size_t at = 0;
    while (at <= value.size()) {
        const std::size_t dot = value.find('.', at);
        const std::string part = value.substr(at, dot == std::string::npos ? std::string::npos : dot - at);
        if (part.empty() || part.size() > 9) return false;
        for (const char c : part)
            if (c < '0' || c > '9') return false;
        if (part.size() > 1 && part.front() == '0') return false;
        ++parts;
        if (dot == std::string::npos) break;
        at = dot + 1;
    }
    return parts == 3;
}

bool PayloadSourceRules(std::string_view name) {
    if (name.empty() || name.size() > 64) return false;
    for (std::size_t i = 0; i < name.size(); ++i) {
        const char c = name[i];
        const bool alnum = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
        if (i == 0 && !alnum) return false;
        if (!alnum && c != '.' && c != '_' && c != '-') return false;
    }
    return true;
}

bool PatchVersion(const std::string& value) {
    if (value.empty() || value.size() > 64) return false;
    const unsigned char first = static_cast<unsigned char>(value.front());
    if (!(std::isalnum(first) != 0)) return false;
    for (const char c : value) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (!(std::isalnum(u) != 0 || c == '.' || c == '_' || c == '+' || c == '-')) return false;
    }
    return true;
}

std::string FieldError(const char* field, const char* why) { return std::string(field) + ": " + why; }

bool TargetRules(std::string_view target, std::string& why, bool checkReserved) {
    if (target.empty()) {
        why = "target is empty";
        return false;
    }
    if (target.size() > 240) {
        why = "target is longer than 240 characters";
        return false;
    }
    for (const char c : target) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (u < 0x20 || u == 0x7F) {
            why = "target contains a control character";
            return false;
        }
    }
    if (target.find('\\') != std::string_view::npos) {
        why = "target must use forward slashes";
        return false;
    }
    if (target.find(':') != std::string_view::npos) {
        why = "target must not contain a drive letter or colon";
        return false;
    }
    if (target.find('%') != std::string_view::npos) {
        why = "target must not contain percent escapes";
        return false;
    }
    if (target.front() == '/' || target.front() == '~' || target.front() == '$') {
        why = "target must be relative";
        return false;
    }
    if (target.rfind(kDataPrefix, 0) != 0) {
        why = std::string("target must stay under ") + kDataPrefix;
        return false;
    }
    int segments = 0;
    std::size_t at = 0;
    while (at <= target.size()) {
        const std::size_t next = target.find('/', at);
        const std::string_view part = target.substr(at, next == std::string_view::npos ? std::string_view::npos : next - at);
        if (part.empty() || part == "." || part == "..") {
            why = "target must not contain empty, '.' or '..' segments";
            return false;
        }
        if (part.back() == '.' || part.back() == ' ') {
            why = "target segment must not end with a dot or space";
            return false;
        }
        if (checkReserved && ReservedName(std::string(part))) {
            why = "target uses a reserved Windows name";
            return false;
        }
        ++segments;
        if (next == std::string_view::npos) break;
        at = next + 1;
    }
    if (segments < 2) {
        why = "target must have at least two segments";
        return false;
    }
    return true;
}

bool ValidBundleBasename(std::string_view name, std::string& why) {
    if (name.size() < 3 || name.size() > 130 || name.compare(name.size() - 2, 2, ".r") != 0) {
        why = "a CDN bundle name must be [a-z0-9]+.r";
        return false;
    }
    for (const char c : name.substr(0, name.size() - 2)) {
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) {
            why = "a CDN bundle name must be [a-z0-9]+.r";
            return false;
        }
    }
    return true;
}

bool PlainPackageToken(std::string_view package) {
    if (package.empty() || package.size() > 64) return false;
    for (const char c : package) {
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return false;
    }
    return true;
}

bool ManifestPackageBasename(std::string_view name) {
    const std::string_view prefix = "0release_default_package_";
    if (name.rfind(prefix, 0) != 0) return false;
    const std::string_view rest = name.substr(prefix.size());
    std::size_t suffix = 0;
    if (rest.size() > 6 && rest.compare(rest.size() - 6, 6, ".bytes") == 0)
        suffix = 6;
    else if (rest.size() > 5 && rest.compare(rest.size() - 5, 5, ".hash") == 0)
        suffix = 5;
    else
        return false;
    return IsDigits(rest.substr(0, rest.size() - suffix), 12);
}

bool DeltaManifestBasename(std::string_view name) {
    for (const std::string_view prefix : {
             "0release_default_package_",
             "0release_raw_base_package_",
             "0release_raw_nostreaming_package_",
             "0release_raw_streaming_package_",
         }) {
        if (name.rfind(prefix, 0) != 0) continue;
        const std::string_view rest = name.substr(prefix.size());
        std::size_t suffix = 0;
        if (rest.size() > 6 && rest.compare(rest.size() - 6, 6, ".bytes") == 0)
            suffix = 6;
        else if (rest.size() > 5 && rest.compare(rest.size() - 5, 5, ".hash") == 0)
            suffix = 5;
        else
            return false;
        return IsDigits(rest.substr(0, rest.size() - suffix), 12);
    }
    return false;
}

bool StreamingAssetsTarget(std::string_view target, std::string& why) {
    const std::string_view prefix = "AzurPromiliaJP_Data/StreamingAssets/.res/";
    if (target.rfind(prefix, 0) != 0) {
        why = "only a StreamingAssets/.res target under AzurPromiliaJP_Data/ is eligible";
        return false;
    }
    const std::string_view rest = target.substr(prefix.size());
    const std::size_t slash = rest.find('/');
    if (slash == std::string_view::npos || !PlainPackageToken(rest.substr(0, slash))) {
        why = "the StreamingAssets target package is not a plain token";
        return false;
    }
    const std::string_view name = rest.substr(slash + 1);
    if (name.find('/') != std::string_view::npos) {
        why = "the StreamingAssets target must end at its basename";
        return false;
    }
    if (!ValidBundleBasename(name, why)) return false;
    return true;
}

bool ManifestFilesTarget(std::string_view target, std::string& basename, std::string& why) {
    basename.clear();
    why.clear();
    const std::string_view prefix = "AzurPromiliaJP_Data/.res/default_package/ManifestFiles/";
    if (target.rfind(prefix, 0) != 0) {
        why = "only a default_package ManifestFiles target is eligible";
        return false;
    }
    const std::string_view name = target.substr(prefix.size());
    if (name.find('/') != std::string_view::npos || !ManifestPackageBasename(name)) {
        why = "a ManifestFiles target must be 0release_default_package_<revision>.bytes or .hash";
        return false;
    }
    basename = std::string(name);
    return true;
}

bool DeltaBundleTarget(std::string_view target, std::string& basename, std::string& why) {
    basename.clear();
    why.clear();
    const std::string_view prefix = "AzurPromiliaJP_Data/.res/";
    if (target.rfind(prefix, 0) != 0) {
        why = "only a delta AzurPromiliaJP_Data/.res target is eligible";
        return false;
    }
    const std::string_view rest = target.substr(prefix.size());
    const std::size_t first = rest.find('/');
    if (first == std::string_view::npos) {
        why = "the delta target is not inside a package";
        return false;
    }
    const std::string_view package = rest.substr(0, first);
    if (!PlainPackageToken(package)) {
        why = "the delta package name is not a plain token";
        return false;
    }
    const std::string_view afterPackage = rest.substr(first + 1);
    const std::size_t second = afterPackage.find('/');
    if (second == std::string_view::npos || afterPackage.substr(0, second) != "BundleFiles") {
        why = "only a delta BundleFiles target is eligible";
        return false;
    }
    const std::string_view name = afterPackage.substr(second + 1);
    if (name.find('/') != std::string_view::npos) {
        why = "the delta BundleFiles target must end at its basename";
        return false;
    }
    if (!ValidBundleBasename(name, why)) return false;
    basename = std::string(name);
    return true;
}

}  // namespace

bool IsPayloadSourceName(std::string_view name) { return PayloadSourceRules(name); }

bool IsNumericVersion(std::string_view value) { return NumericVersion(std::string(value)); }

bool IsAllowedPatchTarget(std::string_view target, std::string& why) { return TargetRules(target, why, true); }

std::string UrlHost(std::string_view url) { return SplitUrl(url).host; }

namespace {

// A local test feed serves its archives from 127.0.0.1; the production path never does. The URL
// still has to name a .zip, so a loopback manifest cannot smuggle in an arbitrary file.
bool LoopbackArchiveUrl(std::string_view url) {
    const std::string value(url);
    std::string why;
    if (!IsLoopbackUrl(value, why)) return false;
    const std::string suffix = ".zip";
    return value.size() > suffix.size() && value.compare(value.size() - suffix.size(), suffix.size(), suffix) == 0;
}

}  // namespace

bool IsLoopbackUrl(const std::string& url, std::string& why) {
    const UrlParts parts = SplitUrl(url);
    if (!parts.valid) {
        why = "not a valid http or https address";
        return false;
    }
    if (!IsLoopbackHost(parts.host)) {
        why = "not a loopback address";
        return false;
    }
    return true;
}

bool IsCanonicalManifestUrl(std::string_view url) {
    return url == kFeedUrl;
}

bool IsAllowedFeedUrl(std::string_view url, std::string& why) {
    const std::string value(url);
    if (value == kFeedUrl) return true;
    if (!IsLoopbackUrl(value, why)) {
        why = "only the canonical GitHub latest manifest or a loopback test feed is allowed";
        return false;
    }
    const std::string suffix = "/manifest.json";
    if (value.size() <= suffix.size() || value.compare(value.size() - suffix.size(), suffix.size(), suffix) != 0) {
        why = "the feed URL must end in /manifest.json";
        return false;
    }
    return true;
}

bool IsCanonicalLauncherUrl(std::string_view url) {
    return url == kLauncherExeUrl;
}

bool IsCanonicalPatchUrl(std::string_view url, std::string_view revision) {
    if (!IsDigits(revision, 12)) return false;
    const std::string expected = std::string(kReleasePrefix) + "download/patch-" + std::string(revision) + "/patch-" + std::string(revision) + ".zip";
    return url == expected;
}

bool IsCanonicalDeltaUrl(std::string_view url, std::string_view revision) {
    if (!IsDigits(revision, 12)) return false;
    const std::string expected =
        std::string(kReleasePrefix) + "download/patch-" + std::string(revision) + "/patch-" + std::string(revision) + "-delta.zip";
    return url == expected;
}

bool IsCanonicalSuffixedPatchUrl(std::string_view url, std::string_view revision) {
    if (!IsDigits(revision, 12)) return false;
    const std::string head = std::string(kReleasePrefix) + "download/";
    if (url.rfind(head, 0) != 0) return false;
    const std::string_view rest = url.substr(head.size());
    const std::size_t slash = rest.find('/');
    if (slash == std::string_view::npos) return false;
    const std::string_view tag = rest.substr(0, slash);
    if (!WideTagFor(tag, revision)) return false;
    return rest.substr(slash + 1) == std::string(tag) + ".zip";
}

bool IsCanonicalSuffixedDeltaUrl(std::string_view url, std::string_view revision) {
    if (!IsDigits(revision, 12)) return false;
    const std::string head = std::string(kReleasePrefix) + "download/";
    if (url.rfind(head, 0) != 0) return false;
    const std::string_view rest = url.substr(head.size());
    const std::size_t slash = rest.find('/');
    if (slash == std::string_view::npos) return false;
    const std::string_view tag = rest.substr(0, slash);
    if (!WideTagFor(tag, revision)) return false;
    return rest.substr(slash + 1) == std::string(tag) + "-delta.zip";
}

std::string ManifestUrlForRevision(std::string_view revision, std::string_view latestUrl) {
    if (!IsDigits(revision, 12)) return {};
    std::string why;
    if (!IsAllowedFeedUrl(latestUrl, why)) return {};
    std::string base(latestUrl);
    const std::string suffix = "/manifest.json";
    if (base.size() <= suffix.size() || base.compare(base.size() - suffix.size(), suffix.size(), suffix) != 0) return {};
    base.resize(base.size() - suffix.size());
    return base + "/manifest-" + std::string(revision) + ".json";
}

bool IsCanonicalManifestUrlForRevision(std::string_view url, std::string_view revision) {
    const std::string expected = ManifestUrlForRevision(revision);
    return !expected.empty() && url == expected;
}

std::string ManifestUrlV2ForRevision(std::string_view revision, std::string_view latestUrl) {
    if (!IsDigits(revision, 12)) return {};
    std::string why;
    if (!IsAllowedFeedUrl(latestUrl, why)) return {};
    std::string base(latestUrl);
    const std::string suffix = "/manifest.json";
    if (base.size() <= suffix.size() || base.compare(base.size() - suffix.size(), suffix.size(), suffix) != 0) return {};
    base.resize(base.size() - suffix.size());
    return base + "/manifest-" + std::string(revision) + "-v2.json";
}

bool IsCanonicalManifestUrlV2ForRevision(std::string_view url, std::string_view revision) {
    const std::string expected = ManifestUrlV2ForRevision(revision);
    return !expected.empty() && url == expected;
}

bool IsAllowedDownloadUrl(std::string_view url, std::string& why) {
    std::string cdnWhy;
    if (IsAllowedCdnRepairUrl(url, cdnWhy)) return true;
    const UrlParts parts = SplitUrl(url);
    if (!parts.valid) {
        why = "not a valid http or https address";
        return false;
    }
    if (IsLoopbackHost(parts.host)) return true;  // test-only loopback exception
    if (!CanonicalGithubHttps(parts)) {
        why = "only the canonical github.com https release URLs are allowed";
        return false;
    }
    if (IsCanonicalManifestUrl(url) || IsCanonicalLauncherUrl(url)) return true;
    // The patch path is derived from the canonical launcher URL.
    const std::string canonical = kLauncherExeUrl;
    const std::string repo = canonical.substr(0, canonical.find("/releases/"));
    const std::string host = "https://github.com";
    if (repo.rfind(host, 0) != 0) {
        why = "the canonical launcher URL is malformed";
        return false;
    }
    const std::string path = parts.path;
    const std::string manifestPrefix = repo.substr(host.size()) + "/releases/latest/download/manifest-";
    if (path.rfind(manifestPrefix, 0) == 0 && path.size() > manifestPrefix.size() + 5 &&
        path.compare(path.size() - 5, 5, ".json") == 0) {
        std::string revision = path.substr(manifestPrefix.size(), path.size() - manifestPrefix.size() - 5);
        const bool v2 = revision.size() > 3 && revision.compare(revision.size() - 3, 3, "-v2") == 0;
        if (v2) revision.resize(revision.size() - 3);
        if (v2 ? IsCanonicalManifestUrlV2ForRevision(url, revision) : IsCanonicalManifestUrlForRevision(url, revision)) return true;
    }
    const std::string pathPrefix = repo.substr(host.size()) + "/releases/download/patch-";
    if (path.rfind(pathPrefix, 0) == 0) {
        const std::size_t slash = path.find('/', pathPrefix.size());
        if (slash == std::string::npos) {
            why = "the patch URL is not the tagged archive";
            return false;
        }
        const std::string revision = path.substr(pathPrefix.size(), slash - pathPrefix.size());
        if (IsCanonicalPatchUrl(url, revision) || IsCanonicalDeltaUrl(url, revision)) return true;
        // A wide release's own tag (`patch-<revision>-r<N>`); the exact check runs on the number.
        const std::string base = WideTagRevision("patch-" + revision);
        if (!base.empty() &&
            (IsCanonicalSuffixedPatchUrl(url, base) || IsCanonicalSuffixedDeltaUrl(url, base)))
            return true;
    }
    // The repair pack lives in its own `repair-<revision>` release: one asset per payload. The
    // asset name is checked separately by IsAllowedRepairUrl; here only the canonical release path
    // and a single file name below it are allowed.
    const std::string repairPrefix = repo.substr(host.size()) + "/releases/download/repair-";
    if (path.rfind(repairPrefix, 0) == 0) {
        const std::string_view rest = std::string_view(path).substr(repairPrefix.size());
        const std::size_t slash = rest.find('/');
        if (slash == std::string_view::npos || slash == 0) {
            why = "the repair URL is not a tagged asset";
            return false;
        }
        const std::string_view revision = rest.substr(0, slash);
        if (!IsDigits(revision, 12)) {
            why = "the repair release tag must be repair-<revision>";
            return false;
        }
        const std::string_view asset = rest.substr(slash + 1);
        if (asset.empty() || asset == "." || asset == ".." || asset.find('/') != std::string_view::npos) {
            why = "a repair URL must name one file directly below its release tag";
            return false;
        }
        return true;
    }
    why = "only the canonical github.com https release URLs are allowed";
    return false;
}

bool IsAllowedCdnRepairUrl(std::string_view url, std::string& why) {
    const UrlParts parts = SplitUrl(url);
    if (!parts.valid) {
        why = "not a valid http or https address";
        return false;
    }
    if (parts.scheme != "https") {
        why = "the CDN repair URL must use HTTPS";
        return false;
    }
    if (parts.host != "pjs-static.azurpromilia.jp" &&
        parts.host != "launcher-pkg-azupro-jp.yo-star.com") {
        why = "only the official pjs-static.azurpromilia.jp and launcher-pkg-azupro-jp.yo-star.com CDN hosts are allowed";
        return false;
    }
    if (!StandardHttpsPort(parts)) {
        why = "the CDN repair URL must use port 443";
        return false;
    }
    if (parts.credentials || parts.trailingDot || parts.ipLiteral || parts.hasQuery || parts.hasFragment) {
        why = "a CDN repair URL with userinfo, an IP literal, a trailing dot, a query or a fragment is refused";
        return false;
    }
    if (parts.host == "pjs-static.azurpromilia.jp") {
        const std::string_view prefix = "/project-3/jp/windows/";
        if (parts.path.size() <= prefix.size() || parts.path.compare(0, prefix.size(), prefix) != 0) {
            why = "the pjs-static CDN repair URL must stay under /project-3/jp/windows/";
            return false;
        }
        const std::string_view name = std::string_view(parts.path).substr(prefix.size());
        if (name.find('/') != std::string_view::npos) {
            why = "the pjs-static CDN repair URL must name one file directly below the prefix";
            return false;
        }
        std::string ignored;
        if (!ValidBundleBasename(name, ignored) && !ManifestPackageBasename(name)) {
            why = "a pjs-static CDN repair name must be [a-z0-9]+.r or 0release_default_package_<revision>.bytes/.hash";
            return false;
        }
        return true;
    }
    const std::string_view prefix = "/AZUPRO_JP-1.0.2-game/";
    if (parts.path.size() <= prefix.size() || parts.path.compare(0, prefix.size(), prefix) != 0) {
        why = "the launcher-pkg CDN repair URL must stay under /AZUPRO_JP-1.0.2-game/";
        return false;
    }
    const std::string_view relative = std::string_view(parts.path).substr(prefix.size());
    if (relative == "AzurPromiliaJP_Data/resources.assets") return true;
    if (StreamingAssetsTarget(relative, why)) return true;
    why = "the launcher-pkg CDN repair URL must name resources.assets or a StreamingAssets/.res bundle";
    return false;
}

bool IsAllowedOfficialApiUrl(std::string_view url, std::string& why) {
    const UrlParts parts = SplitUrl(url);
    if (!parts.valid) {
        why = "not a valid http or https address";
        return false;
    }
    if (parts.credentials || parts.hasQuery || parts.hasFragment) {
        why = "an official API URL with userinfo, a query or a fragment is refused";
        return false;
    }
    if (IsLoopbackHost(parts.host)) return true;  // test-only loopback exception
    if (parts.scheme != "https") {
        why = "the official API URL must use HTTPS";
        return false;
    }
    if (parts.host != "version.azurpromilia.jp") {
        why = "only version.azurpromilia.jp is allowed for official API calls";
        return false;
    }
    if (!StandardHttpsPort(parts)) {
        why = "the official API URL must use port 443";
        return false;
    }
    if (parts.trailingDot || parts.ipLiteral) {
        why = "an official API URL with an IP literal or trailing dot is refused";
        return false;
    }
    if (parts.path != "/version/client/v1_0/patch" && parts.path != "/version/client/v1_0/getcdn") {
        why = "only /version/client/v1_0/patch and /version/client/v1_0/getcdn are allowed";
        return false;
    }
    return true;
}

bool IsAllowedGameCdnUrl(std::string_view url, std::string& why) {
    const UrlParts parts = SplitUrl(url);
    if (!parts.valid) {
        why = "not a valid http or https address";
        return false;
    }
    if (parts.credentials || parts.hasQuery || parts.hasFragment) {
        why = "a game CDN URL with userinfo, a query or a fragment is refused";
        return false;
    }
    if (IsLoopbackHost(parts.host)) return true;  // test-only loopback exception
    if (parts.scheme != "https") {
        why = "the game CDN URL must use HTTPS";
        return false;
    }
    if (parts.host != "pjs-static.azurpromilia.jp" && parts.host != "pjs-static-back.azurpromilia.jp") {
        why = "only pjs-static.azurpromilia.jp and pjs-static-back.azurpromilia.jp are allowed";
        return false;
    }
    if (!StandardHttpsPort(parts)) {
        why = "the game CDN URL must use port 443";
        return false;
    }
    if (parts.trailingDot || parts.ipLiteral) {
        why = "a game CDN URL with an IP literal or trailing dot is refused";
        return false;
    }
    const std::string_view prefix = "/project-3/jp/windows/";
    if (parts.path.size() <= prefix.size() || parts.path.compare(0, prefix.size(), prefix) != 0) {
        why = "the game CDN URL must stay under /project-3/jp/windows/";
        return false;
    }
    const std::string_view name = std::string_view(parts.path).substr(prefix.size());
    if (name.find('/') != std::string_view::npos) {
        why = "the game CDN URL must name one file directly below the prefix";
        return false;
    }
    std::string ignored;
    if (!ValidBundleBasename(name, ignored) && !DeltaManifestBasename(name)) {
        why = "a game CDN name must be [a-z0-9]+.r or 0release_<delta_pkg>_<rev>.bytes/.hash";
        return false;
    }
    return true;
}

bool IsDeltaBundleTarget(std::string_view target, std::string& why) {
    std::string basename;
    return DeltaBundleTarget(target, basename, why);
}

std::string CdnRepairUrlForTarget(std::string_view target) {
    std::string basename, why;
    if (DeltaBundleTarget(target, basename, why))
        return std::string(kCdnRepairBaseUrl) + basename;
    if (ManifestFilesTarget(target, basename, why))
        return std::string(kCdnRepairBaseUrl) + basename;
    if (target == "AzurPromiliaJP_Data/resources.assets")
        return std::string(kGameCdnBaseUrl) + "AzurPromiliaJP_Data/resources.assets";
    if (StreamingAssetsTarget(target, why))
        return std::string(kGameCdnBaseUrl) + std::string(target);
    return {};
}

bool IsAllowedRepairUrl(std::string_view url, std::string& why) {
    std::string cdnWhy;
    if (IsAllowedCdnRepairUrl(url, cdnWhy)) return true;
    if (!IsAllowedDownloadUrl(url, why)) return false;
    const UrlParts parts = SplitUrl(url);
    std::string path = LowerAscii(parts.path);
    for (const char* suffix : {".r", ".bytes", ".assets", ".hash"}) {
        const std::string ending(suffix);
        if (path.size() > ending.size() && path.compare(path.size() - ending.size(), ending.size(), ending) == 0)
            return true;
    }
    why = "a repair URL must name a .r, .bytes, .assets or .hash asset";
    return false;
}

bool IsAllowedRedirectUrl(std::string_view url, std::string& why) {
    const UrlParts parts = SplitUrl(url);
    if (!parts.valid) {
        why = "redirect is not a valid address";
        return false;
    }
    if (IsLoopbackHost(parts.host)) return true;  // test-only loopback exception
    if (parts.scheme != "https") {
        why = "a redirect must stay on HTTPS";
        return false;
    }
    if (parts.port.empty() ? false : parts.port != "443") {
        why = "a redirect must use port 443";
        return false;
    }
    if (parts.credentials || parts.trailingDot || parts.ipLiteral || parts.hasFragment) {
        why = "a redirect with userinfo, an IP literal, a trailing dot or a fragment is refused";
        return false;
    }
    // Exact hosts only. GitHub redirects release assets to release-assets.githubusercontent.com;
    // a suffixed lookalike such as release-assets.githubusercontent.com.evil is a different host
    // and is refused below. The official CDN is accepted only for its exact repair file path.
    if (parts.host == "github.com" || parts.host == "objects.githubusercontent.com" ||
        parts.host == "release-assets.githubusercontent.com")
        return true;
    if (IsAllowedCdnRepairUrl(url, why)) return true;
    why = "redirect host " + parts.host + " is not allowed";
    return false;
}

std::string ResolveUrl(std::string_view base, std::string_view relative) {
    if (relative.rfind("https://", 0) == 0 || relative.rfind("http://", 0) == 0) return std::string(relative);
    const std::size_t schemeEnd = base.find("://");
    if (schemeEnd == std::string_view::npos) return std::string(relative);
    const std::size_t authorityEnd = base.find('/', schemeEnd + 3);
    const std::string origin = std::string(base.substr(0, authorityEnd == std::string_view::npos ? base.size() : authorityEnd));
    if (!relative.empty() && relative.front() == '/') return origin + std::string(relative);
    const std::size_t lastSlash = base.find_last_of('/');
    if (lastSlash == std::string_view::npos || lastSlash < schemeEnd + 3) return origin + "/" + std::string(relative);
    return std::string(base.substr(0, lastSlash + 1)) + std::string(relative);
}

int CompareVersions(std::string_view a, std::string_view b) {
    auto numeric = [](std::string_view part, long long& out) {
        out = 0;
        if (part.empty()) return true;
        if (part.size() > 9) return false;
        for (const char c : part) {
            if (c < '0' || c > '9') return false;
            out = out * 10 + (c - '0');
        }
        return true;
    };
    auto split_suffix = [](std::string_view part) {
        const std::size_t dash = part.find('-');
        if (dash == std::string_view::npos) return std::pair<std::string_view, std::string_view>{part, {}};
        return std::pair<std::string_view, std::string_view>{part.substr(0, dash), part.substr(dash + 1)};
    };
    std::size_t ai = 0, bi = 0;
    for (int index = 0; index < 8; ++index) {
        std::string_view ap, bp;
        if (ai <= a.size()) {
            const std::size_t dot = a.find('.', ai);
            ap = a.substr(ai, dot == std::string_view::npos ? std::string_view::npos : dot - ai);
            ai = dot == std::string_view::npos ? a.size() + 1 : dot + 1;
        }
        if (bi <= b.size()) {
            const std::size_t dot = b.find('.', bi);
            bp = b.substr(bi, dot == std::string_view::npos ? std::string_view::npos : dot - bi);
            bi = dot == std::string_view::npos ? b.size() + 1 : dot + 1;
        }
        if (ap.empty() && bp.empty()) return 0;
        const auto [aMain, aSuffix] = split_suffix(ap);
        const auto [bMain, bSuffix] = split_suffix(bp);
        long long an = 0, bn = 0;
        const bool aNumeric = numeric(aMain, an), bNumeric = numeric(bMain, bn);
        if (aNumeric && bNumeric) {
            if (an != bn) return an < bn ? -1 : 1;
            if (aSuffix.empty() && bSuffix.empty()) continue;
            if (aSuffix.empty()) return -1;
            if (bSuffix.empty()) return 1;
            long long as = 0, bs = 0;
            if (numeric(aSuffix, as) && numeric(bSuffix, bs)) {
                if (as != bs) return as < bs ? -1 : 1;
            } else {
                const int cmp = aSuffix.compare(bSuffix);
                if (cmp != 0) return cmp < 0 ? -1 : 1;
            }
        } else {
            const int cmp = ap.compare(bp);
            if (cmp != 0) return cmp < 0 ? -1 : 1;
        }
    }
    return 0;
}

bool ParseManifest(std::string_view json, Manifest& out, std::string& error, std::string* code) {
    out = {};
    error.clear();
    if (code) code->clear();
    auto fail = [&](const char* errorCode, std::string message) {
        if (code) *code = errorCode;
        error = std::move(message);
        return false;
    };
    std::string_view text = json;
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF && static_cast<unsigned char>(text[1]) == 0xBB &&
        static_cast<unsigned char>(text[2]) == 0xBF)
        text.remove_prefix(3);
    if (!ValidUtf8(text)) return fail("E_MANIFEST_PARSE", "manifest is not valid UTF-8");
    Json document;
    std::string parseError;
    if (!ParseJson(text, document, parseError)) return fail("E_MANIFEST_PARSE", "manifest is not valid JSON: " + parseError);
    if (!document.isObject()) return fail("E_MANIFEST_SCHEMA", "manifest must be an object");
    if (DepthOf(document) > 32) return fail("E_MANIFEST_SCHEMA", "manifest is nested deeper than 32 levels");
    if (HasDuplicateKeys(document)) return fail("E_MANIFEST_SCHEMA", "manifest contains a duplicate object key");
    if (!ExactKeys(document, {"schema", "launcher", "patch"})) return fail("E_MANIFEST_SCHEMA", "manifest must have exactly schema, launcher, patch");

    const Json* schema = document.Find("schema");
    if (!schema || !schema->isInteger() || (schema->asInt() != 1 && schema->asInt() != 2))
        return fail("E_MANIFEST_SCHEMA", "schema: must be 1 or 2");
    const int schemaVersion = static_cast<int>(schema->asInt());
    const Json* launcher = document.Find("launcher");
    if (!launcher || !ExactKeys(*launcher, {"version", "url", "sha256", "size"}))
        return fail("E_MANIFEST_SCHEMA", "launcher: must have exactly version, url, sha256, size");
    const Json* patch = document.Find("patch");
    if (schemaVersion == 1) {
        if (!patch || !ExactKeysWithOptional(*patch, {"version", "game_version", "resource_revision", "url", "sha256", "size", "files"},
                                            {"repair"}))
            return fail("E_MANIFEST_SCHEMA",
                        "patch: must have exactly version, game_version, resource_revision, url, sha256, size, files and an optional repair");
    } else {
        if (!patch ||
            !ExactKeysWithOptional(*patch,
                                   {"version", "game_version", "resource_revision", "mode", "url", "sha256", "size", "fallback", "files"},
                                   {"repair"}))
            return fail("E_MANIFEST_SCHEMA",
                        "patch: must have exactly version, game_version, resource_revision, mode, url, sha256, size, fallback, files and an optional repair");
    }

    Manifest manifest;
    manifest.schema = schemaVersion;
    manifest.sha256 = [&] {
        std::string hash;
        Sha256String(json, hash);
        return hash;
    }();

    const Json* launcherVersion = launcher->Find("version");
    if (!launcherVersion || !launcherVersion->isString() || !NumericVersion(launcherVersion->asString()))
        return fail("E_MANIFEST_SCHEMA", FieldError("launcher.version", "must be numeric x.y.z, 32 characters or fewer"));
    manifest.launcher.version = launcherVersion->asString();
    const Json* launcherUrl = launcher->Find("url");
    if (!launcherUrl || !launcherUrl->isString() || !IsCanonicalLauncherUrl(launcherUrl->asString()))
        return fail("E_NET_URL", FieldError("launcher.url", "must be the canonical latest BLUEWARD.exe URL"));
    manifest.launcher.url = launcherUrl->asString();
    if (!Hex64(launcher->Find("sha256"), manifest.launcher.sha256))
        return fail("E_MANIFEST_SCHEMA", FieldError("launcher.sha256", "must be 64 lower-case hex characters"));
    if (!PositiveSize(launcher->Find("size"), 1, kLauncherSizeLimit, manifest.launcher.size))
        return fail("E_MANIFEST_SCHEMA", FieldError("launcher.size", "must be 1..67108864"));

    const Json* patchVersion = patch->Find("version");
    if (!patchVersion || !patchVersion->isString() || !PatchVersion(patchVersion->asString()))
        return fail("E_MANIFEST_SCHEMA", FieldError("patch.version", "must match the patch version grammar"));
    manifest.patch.version = patchVersion->asString();
    const Json* gameVersion = patch->Find("game_version");
    if (!gameVersion || !gameVersion->isString() || !NumericVersion(gameVersion->asString()))
        return fail("E_MANIFEST_SCHEMA", FieldError("patch.game_version", "must be numeric x.y.z"));
    manifest.patch.gameVersion = gameVersion->asString();
    const Json* revision = patch->Find("resource_revision");
    if (!revision || !revision->isString() || !IsDigits(revision->asString(), 12))
        return fail("E_MANIFEST_SCHEMA", FieldError("patch.resource_revision", "must be a string of 1..12 digits"));
    manifest.patch.resourceRevision = revision->asString();
    const Json* patchUrl = patch->Find("url");
    if (!patchUrl || !patchUrl->isString())
        return fail("E_NET_URL", FieldError("patch.url", "must be a string"));
    if (schemaVersion == 1) {
        if (!IsCanonicalPatchUrl(patchUrl->asString(), manifest.patch.resourceRevision) &&
            !LoopbackArchiveUrl(patchUrl->asString()))
            return fail("E_NET_URL", FieldError("patch.url", "must be the canonical tagged patch archive URL"));
    } else {
        const Json* mode = patch->Find("mode");
        if (!mode || !mode->isString() || mode->asString() != "delta")
            return fail("E_MANIFEST_SCHEMA", FieldError("patch.mode", "must be \"delta\""));
        if (!IsCanonicalDeltaUrl(patchUrl->asString(), manifest.patch.resourceRevision) &&
            !IsCanonicalSuffixedDeltaUrl(patchUrl->asString(), manifest.patch.resourceRevision) &&
            !LoopbackArchiveUrl(patchUrl->asString()))
            return fail("E_NET_URL", FieldError("patch.url", "must be the canonical tagged delta archive URL"));
        manifest.patch.delta = true;

        const Json* fallback = patch->Find("fallback");
        if (!fallback || !ExactKeys(*fallback, {"url", "sha256", "size"}))
            return fail("E_MANIFEST_SCHEMA", "patch.fallback: must have exactly url, sha256, size");
        const Json* fallbackUrl = fallback->Find("url");
        if (!fallbackUrl || !fallbackUrl->isString() ||
            (!IsCanonicalPatchUrl(fallbackUrl->asString(), manifest.patch.resourceRevision) &&
             !IsCanonicalSuffixedPatchUrl(fallbackUrl->asString(), manifest.patch.resourceRevision) &&
             !LoopbackArchiveUrl(fallbackUrl->asString())))
            return fail("E_NET_URL", FieldError("patch.fallback.url", "must be the canonical tagged patch archive URL"));
        manifest.patch.fallback.url = fallbackUrl->asString();
        if (!Hex64(fallback->Find("sha256"), manifest.patch.fallback.sha256))
            return fail("E_MANIFEST_SCHEMA", FieldError("patch.fallback.sha256", "must be 64 lower-case hex characters"));
        if (!PositiveSize(fallback->Find("size"), 1, kArchiveSizeLimit, manifest.patch.fallback.size))
            return fail("E_MANIFEST_SCHEMA", FieldError("patch.fallback.size", "must be 1..2147483648"));
        manifest.patch.hasFallback = true;
    }
    manifest.patch.url = patchUrl->asString();
    if (!Hex64(patch->Find("sha256"), manifest.patch.sha256))
        return fail("E_MANIFEST_SCHEMA", FieldError("patch.sha256", "must be 64 lower-case hex characters"));
    if (!PositiveSize(patch->Find("size"), 1, kArchiveSizeLimit, manifest.patch.size))
        return fail("E_MANIFEST_SCHEMA", FieldError("patch.size", "must be 1..2147483648"));

    const Json* files = patch->Find("files");
    const std::size_t fileCount = files && files->isArray() ? files->items().size() : 0;
    // Schema 1 keeps the 5..16 window of every launcher ever shipped: 0.1.9 and 0.1.10 refuse a
    // 17th entry with E_MANIFEST_SCHEMA, so a wide set must never be written there.  Schema 2 is
    // the document those launchers never request, and it carries up to 600 payloads.
    const std::size_t payloadLimit = schemaVersion == 2 ? kMaxPayloadsV2 : kMaxPayloads;
    if (!files || !files->isArray() || fileCount < kMinPayloads || fileCount > payloadLimit)
        return fail("E_MANIFEST_SCHEMA",
                    FieldError("patch.files", schemaVersion == 2
                                                    ? "must list 5 to 600 payloads"
                                                    : "must list 5 to 16 payloads"));
    std::vector<std::string> sources;
    std::vector<std::string> targets;
    std::vector<std::string> basenames;
    std::uint64_t totalSize = 0;
    for (const Json& item : files->items()) {
        const bool hasDelta = item.Find("delta") != nullptr;
        const bool shapeOk =
            hasDelta ? ExactKeys(item, {"source", "target", "before_sha256", "before_size", "sha256", "size", "delta"})
                     : ExactKeys(item, {"source", "target", "before_sha256", "before_size", "sha256", "size"});
        if (!shapeOk) return fail("E_MANIFEST_SCHEMA", "patch.files[]: has the wrong keys");
        if (hasDelta && schemaVersion == 1)
            return fail("E_MANIFEST_SCHEMA", "patch.files[].delta: requires schema 2");
        const Json* source = item.Find("source");
        if (!source || !source->isString() || !IsPayloadSourceName(source->asString()))
            return fail("E_MANIFEST_SOURCE", FieldError("patch.files[].source", "must match [A-Za-z0-9][A-Za-z0-9._-]{0,63}"));
        const std::string lowerSource = LowerAscii(source->asString());
        if (std::find(sources.begin(), sources.end(), lowerSource) != sources.end())
            return fail("E_MANIFEST_SOURCE", FieldError("patch.files[].source", "is listed twice"));
        sources.push_back(lowerSource);
        const Json* target = item.Find("target");
        if (!target || !target->isString()) return fail("E_MANIFEST_TARGET", FieldError("patch.files[].target", "must be a string"));
        std::string why;
        if (!IsAllowedPatchTarget(target->asString(), why)) return fail("E_MANIFEST_TARGET", FieldError("patch.files[].target", why.c_str()));
        if (std::find(targets.begin(), targets.end(), target->asString()) != targets.end())
            return fail("E_MANIFEST_TARGET", FieldError("patch.files[].target", "is listed twice"));
        targets.push_back(target->asString());
        const std::string basename = target->asString().substr(target->asString().find_last_of('/') + 1);
        const std::string lowerBasename = LowerAscii(basename);
        if (std::find(basenames.begin(), basenames.end(), lowerBasename) != basenames.end())
            return fail("E_MANIFEST_TARGET", FieldError("patch.files[].target", "has a duplicate basename"));
        basenames.push_back(lowerBasename);

        PatchFile file;
        file.source = source->asString();
        file.target = target->asString();
        if (!Hex64(item.Find("before_sha256"), file.beforeSha256))
            return fail("E_MANIFEST_SCHEMA", FieldError("patch.files[].before_sha256", "must be 64 lower-case hex characters"));
        if (!PositiveSize(item.Find("before_size"), 1, kPayloadSizeLimit, file.beforeSize))
            return fail("E_MANIFEST_SCHEMA", FieldError("patch.files[].before_size", "must be 1..1073741824"));
        if (!Hex64(item.Find("sha256"), file.sha256))
            return fail("E_MANIFEST_SCHEMA", FieldError("patch.files[].sha256", "must be 64 lower-case hex characters"));
        if (!PositiveSize(item.Find("size"), 1, kPayloadSizeLimit, file.size))
            return fail("E_MANIFEST_SCHEMA", FieldError("patch.files[].size", "must be 1..1073741824"));
        if (hasDelta) {
            const Json* delta = item.Find("delta");
            if (!ExactKeys(*delta, {"codec", "frame", "sha256", "size"}))
                return fail("E_MANIFEST_SCHEMA", "patch.files[].delta: must have exactly codec, frame, sha256, size");
            const Json* codec = delta->Find("codec");
            if (!codec || !codec->isString() || codec->asString() != "zstd-patch")
                return fail("E_DELTA_CODEC", FieldError("patch.files[].delta.codec", "must be \"zstd-patch\""));
            const Json* frame = delta->Find("frame");
            if (!frame || !frame->isInteger() || frame->asInt() != 1)
                return fail("E_DELTA_CODEC", FieldError("patch.files[].delta.frame", "must be 1"));
            file.hasDelta = true;
            file.delta.codec = codec->asString();
            file.delta.frame = 1;
            if (!Hex64(delta->Find("sha256"), file.delta.sha256))
                return fail("E_MANIFEST_SCHEMA", FieldError("patch.files[].delta.sha256", "must be 64 lower-case hex characters"));
            if (!PositiveSize(delta->Find("size"), 1, kPayloadSizeLimit, file.delta.size))
                return fail("E_DELTA_SIZE", FieldError("patch.files[].delta.size", "must be 1..1073741824"));
        }
        totalSize += file.size;
        if (totalSize > kTotalPayloadSizeLimit) return fail("E_MANIFEST_SCHEMA", "the payloads exceed 8589934592 bytes");
        manifest.patch.files.push_back(std::move(file));
    }

    // patch.repair is optional in both schemas. Every entry names one payload and repeats that
    // payload's before identity; the parser refuses any other shape before a repair can write.
    if (const Json* repair = patch->Find("repair")) {
        if (!repair->isArray()) return fail("E_MANIFEST_REPAIR", "patch.repair: must be an array");
        std::vector<std::string> repairSources;
        for (const Json& item : repair->items()) {
            if (!item.isObject() || !ExactKeys(item, {"source", "url", "sha256", "size"}))
                return fail("E_MANIFEST_REPAIR", "patch.repair[]: must have exactly source, url, sha256, size");
            const Json* source = item.Find("source");
            if (!source || !source->isString() || !IsPayloadSourceName(source->asString()))
                return fail("E_MANIFEST_REPAIR", FieldError("patch.repair[].source", "must match [A-Za-z0-9][A-Za-z0-9._-]{0,63}"));
            const std::string lowerSource = LowerAscii(source->asString());
            if (std::find(repairSources.begin(), repairSources.end(), lowerSource) != repairSources.end())
                return fail("E_MANIFEST_REPAIR", FieldError("patch.repair[].source", "is listed twice"));
            repairSources.push_back(lowerSource);
            const auto file = std::find_if(manifest.patch.files.begin(), manifest.patch.files.end(),
                                           [&](const PatchFile& candidate) { return candidate.source == source->asString(); });
            if (file == manifest.patch.files.end())
                return fail("E_MANIFEST_REPAIR", FieldError("patch.repair[].source", "does not name a patch.files[] payload"));
            RepairEntry entry;
            entry.source = source->asString();
            const Json* url = item.Find("url");
            std::string why;
            if (!url || !url->isString() || !IsAllowedRepairUrl(url->asString(), why))
                return fail("E_MANIFEST_REPAIR", FieldError("patch.repair[].url", why.c_str()));
            std::string cdnWhy;
            if (IsAllowedCdnRepairUrl(url->asString(), cdnWhy)) {
                if (schemaVersion != 2)
                    return fail("E_MANIFEST_REPAIR", FieldError("patch.repair[].url", "the official CDN repair URL requires schema 2"));
                if (CdnRepairUrlForTarget(file->target) != url->asString())
                    return fail("E_MANIFEST_REPAIR",
                                FieldError("patch.repair[].url", "must be the official CDN URL derived from the payload's target"));
            }
            entry.url = url->asString();
            if (!Hex64(item.Find("sha256"), entry.sha256))
                return fail("E_MANIFEST_REPAIR", FieldError("patch.repair[].sha256", "must be 64 lower-case hex characters"));
            if (!PositiveSize(item.Find("size"), 1, kPayloadSizeLimit, entry.size))
                return fail("E_MANIFEST_REPAIR", FieldError("patch.repair[].size", "must be 1..1073741824"));
            if (entry.sha256 != file->beforeSha256 || entry.size != file->beforeSize)
                return fail("E_MANIFEST_REPAIR",
                            FieldError("patch.repair[]", "must repeat the matching payload's before_sha256 and before_size"));
            manifest.patch.repair.push_back(std::move(entry));
        }
    }
    out = std::move(manifest);
    return true;
}

}  // namespace blueward
