#include "core/gamepath.h"

#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cwchar>
#include <fstream>
#include <set>

#include "core/fileio.h"
#include "core/json.h"
#include "core/log.h"
#include "core/manifest.h"
#include "core/sha256.h"
#include "core/text.h"

namespace blueward {

namespace {

// A package folder holds one or two manifests. The cap keeps a pathological directory a bounded
// refusal rather than an unbounded scan.
constexpr std::size_t kMaxPackageFiles = 64;

std::wstring Trim(std::wstring value) {
    while (!value.empty() && (value.front() == L' ' || value.front() == L'\t' || value.front() == L'"')) value.erase(value.begin());
    while (!value.empty() && (value.back() == L' ' || value.back() == L'\t' || value.back() == L'"')) value.pop_back();
    return value;
}

bool IsDigits(const std::wstring& value) {
    if (value.empty() || value.size() > 12) return false;
    for (const wchar_t c : value)
        if (c < L'0' || c > L'9') return false;
    return true;
}

bool IsAbsoluteLocal(const std::wstring& path) {
    if (path.size() < 3 || path[1] != L':' || (path[2] != L'\\' && path[2] != L'/')) return false;
    const wchar_t letter = static_cast<wchar_t>(towupper(path[0]));
    if (letter < L'A' || letter > L'Z') return false;
    const std::wstring root = std::wstring(1, letter) + L":\\";
    return GetDriveTypeW(root.c_str()) == DRIVE_FIXED;
}

bool HasReparse(const std::wstring& path) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

// GR itself and every component below it must be free of reparse points (FR-76).
bool PathComponentsClear(const std::wstring& gameDir) {
    if (HasReparse(gameDir)) return false;
    const wchar_t* tails[][3] = {{kDataDir, L"StreamingAssets", L".res"}, {kDataDir, kDeltaResDir, nullptr}};
    for (const auto& tail : tails) {
        std::wstring path = gameDir;
        for (const wchar_t* part : tail) {
            if (!part) break;
            path += L"\\";
            path += part;
            if (DirExists(path) && HasReparse(path)) return false;
        }
    }
    return true;
}

bool ValidGameRoot(const std::wstring& dir) {
    if (dir.empty()) return false;
    if (dir.rfind(L"\\\\", 0) == 0) return false;  // UNC or device path
    if (!IsAbsoluteLocal(dir)) return false;
    if (!FileExists(dir + L"\\" + kGameExe)) return false;
    if (!DirExists(dir + L"\\" + kDataDir)) return false;
    if (!DirExists(dir + L"\\" + kDataDir + L"\\" + kResDir)) return false;
    return PathComponentsClear(dir);
}

std::wstring RevisionFromVersionFile(const std::wstring& name) {
    const std::wstring suffix = L".version";
    if (name.size() <= suffix.size()) return {};
    std::wstring stem = name.substr(0, name.size() - suffix.size());
    const std::size_t underscore = stem.find_last_of(L'_');
    if (underscore == std::wstring::npos) return {};
    const std::wstring revision = stem.substr(underscore + 1);
    return IsDigits(revision) ? revision : std::wstring();
}

struct PackageVersion {
    bool found = false;
    bool valid = true;
    std::wstring value;
};

PackageVersion ReadPackageVersion(const std::wstring& resRoot, const wchar_t* package) {
    PackageVersion result;
    const std::wstring dir = resRoot + L"\\" + package;
    if (!DirExists(dir)) return result;
    std::vector<std::wstring> files;
    WIN32_FIND_DATAW data{};
    HANDLE find = FindFirstFileW((dir + L"\\*.version").c_str(), &data);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) continue;
            files.push_back(dir + L"\\" + data.cFileName);
        } while (FindNextFileW(find, &data));
        FindClose(find);
    }
    if (files.size() != 1) {
        result.found = !files.empty();
        result.valid = false;
        return result;
    }
    result.found = true;
    std::string bytes;
    if (!ReadFileBytes(files[0], bytes, 32)) {
        result.valid = false;
        return result;
    }
    while (!bytes.empty() && (bytes.back() == '\r' || bytes.back() == '\n' || bytes.back() == ' ' || bytes.back() == '\t')) bytes.pop_back();
    const std::wstring content = Widen(bytes);
    if (!IsDigits(content)) {
        result.valid = false;
        return result;
    }
    result.value = content;
    const std::wstring nameRevision = RevisionFromVersionFile(BaseName(files[0]));
    if (!nameRevision.empty() && nameRevision != content) {
        result.valid = false;
        result.value.clear();
    }
    return result;
}

struct ReleaseFile {
    std::wstring package;
    std::wstring revision;
};

bool ParseReleaseFile(const std::wstring& name, const wchar_t* extension, ReleaseFile& out) {
    const std::wstring prefix = L"0release_";
    const std::size_t extLength = wcslen(extension);
    if (name.size() <= prefix.size() + extLength) return false;
    if (name.rfind(prefix, 0) != 0) return false;
    if (name.compare(name.size() - extLength, extLength, extension) != 0) return false;
    const std::wstring stem = name.substr(prefix.size(), name.size() - prefix.size() - extLength);
    const std::size_t underscore = stem.find_last_of(L'_');
    if (underscore == std::wstring::npos || underscore == 0) return false;
    out.package = stem.substr(0, underscore);
    out.revision = stem.substr(underscore + 1);
    if (out.package.empty() || !IsDigits(out.revision)) return false;
    return true;
}

// The first `limit` bytes of a file. ReadFileBytes refuses anything above its cap, and a delta
// manifest may be tens of megabytes, so the header probe needs its own bounded read.
bool ReadFilePrefix(const std::wstring& path, std::size_t limit, std::string& out) {
    out.clear();
    std::ifstream file(path, std::ios::binary);
    if (!file) return false;
    out.resize(limit);
    file.read(out.data(), static_cast<std::streamsize>(limit));
    out.resize(static_cast<std::size_t>(file.gcount()));
    return true;
}

// A `0release_<pkg>_<rev>.bytes` file is a YooAsset 2.3.1 binary manifest: "OOY\0", a u16-length
// file version, three flags, two i32 settings, then u16-length pipeline, package, revision and note
// strings. Package and revision repeat the file name, so a renamed or rewritten file is not
// trusted as a revision source. The body is not parsed: the client's serializer differs from stock
// YooAsset after the note, which is why only the header is checked here.
bool ReadManifestHeader(const std::wstring& path, std::wstring& package, std::wstring& revision) {
    std::string head;
    if (!ReadFilePrefix(path, 512, head)) return false;
    if (head.size() < 4 || head[0] != 'O' || head[1] != 'O' || head[2] != 'Y' || head[3] != '\0') return false;
    std::size_t at = 4;
    auto readString = [&](std::string& value) {
        if (at + 2 > head.size()) return false;
        const std::size_t length = static_cast<std::size_t>(static_cast<unsigned char>(head[at])) |
                                   (static_cast<std::size_t>(static_cast<unsigned char>(head[at + 1])) << 8);
        at += 2;
        if (at + length > head.size()) return false;
        value.assign(head, at, length);
        at += length;
        return true;
    };
    std::string version, pipeline;
    if (!readString(version) || version.empty()) return false;
    // Shape, not a pinned value: a YooAsset bump must not make every manifest unrecognised.
    for (const char c : version)
        if (!((c >= '0' && c <= '9') || c == '.')) return false;
    if (at + 11 > head.size()) return false;
    at += 11;  // three bools, OutputNameStyle, BuildBundleType
    std::string headerPackage, headerRevision;
    if (!readString(pipeline) || !readString(headerPackage) || !readString(headerRevision)) return false;
    package = Widen(headerPackage);
    revision = Widen(headerRevision);
    return true;
}

// The 32 hex characters beside a manifest are the MD5 of its bytes. Both the shape and the digest
// are checked when the sibling exists, so a leftover or swapped `.hash` cannot promote a
// half-written manifest. A missing `.hash` is not fatal on its own: the manifest header already
// repeats the package and the revision, and both are checked against the file name. This costs one
// sequential pass over the package manifests (about 60 MB on the 3283940 tree, 113 MB with the
// builtin copies).
std::wstring HashSibling(const std::wstring& bytesPath) {
    std::wstring hashPath = bytesPath;
    hashPath.replace(hashPath.size() - 6, 6, L".hash");
    return hashPath;
}

bool ManifestHashMatches(const std::wstring& bytesPath) {
    const std::wstring hashPath = HashSibling(bytesPath);
    std::string text;
    if (!ReadFileBytes(hashPath, text, 64)) return false;
    while (!text.empty() && (text.back() == '\r' || text.back() == '\n' || text.back() == ' ' || text.back() == '\t')) text.pop_back();
    if (text.size() != 32) return false;
    for (const char c : text) {
        const bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        if (!hex) return false;
    }
    std::string digest;
    if (!Md5File(bytesPath, digest)) return false;
    return LowerHex(text) == digest;
}

std::vector<std::wstring> PackageDirs(const std::wstring& root) {
    std::vector<std::wstring> packages;
    WIN32_FIND_DATAW data{};
    HANDLE find = FindFirstFileW((root + L"\\*").c_str(), &data);
    if (find == INVALID_HANDLE_VALUE) return packages;
    do {
        if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) continue;
        const std::wstring name = data.cFileName;
        if (name == L"." || name == L"..") continue;
        packages.push_back(name);
        if (packages.size() >= 128) break;
    } while (FindNextFileW(find, &data));
    FindClose(find);
    return packages;
}

std::vector<std::wstring> FilesWithPattern(const std::wstring& dir, const wchar_t* pattern) {
    std::vector<std::wstring> files;
    WIN32_FIND_DATAW data{};
    HANDLE find = FindFirstFileW((dir + L"\\" + pattern).c_str(), &data);
    if (find == INVALID_HANDLE_VALUE) return files;
    do {
        if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) continue;
        files.push_back(dir + L"\\" + data.cFileName);
        if (files.size() >= kMaxPackageFiles) break;
    } while (FindNextFileW(find, &data));
    FindClose(find);
    return files;
}

bool ReadRevisionContent(const std::wstring& path, std::wstring& out) {
    std::string bytes;
    if (!ReadFileBytes(path, bytes, 32)) return false;
    while (!bytes.empty() && (bytes.back() == '\r' || bytes.back() == '\n' || bytes.back() == ' ' || bytes.back() == '\t'))
        bytes.pop_back();
    out = Widen(bytes);
    return IsDigits(out);
}

int CompareRevision(const std::wstring& a, const std::wstring& b) {
    std::size_t ai = 0, bi = 0;
    while (ai + 1 < a.size() && a[ai] == L'0') ++ai;
    while (bi + 1 < b.size() && b[bi] == L'0') ++bi;
    const std::size_t al = a.size() - ai, bl = b.size() - bi;
    if (al != bl) return al < bl ? -1 : 1;
    const int cmp = a.compare(ai, al, b, bi, bl);
    return cmp < 0 ? -1 : (cmp > 0 ? 1 : 0);
}

struct RevisionCandidate {
    std::wstring revision;
    std::wstring package;
    RevisionSource source = RevisionSource::None;
};

// A file whose name claims a revision but whose content fails a check. It is skipped, but the
// revision its name (and, for a manifest, its header) asserts is kept: a rejected file that could
// outrank the winner means the tree is not trustworthy, and the whole result is refused rather
// than reporting a stale revision.
struct RejectedCandidate {
    std::wstring claim;
    std::wstring path;
};

struct RootScan {
    std::vector<RevisionCandidate> candidates;
    std::vector<RejectedCandidate> rejected;
    bool deltaManifestSeen = false;
};

// The larger of two numeric claims; an unreadable claim never wins over a readable one.
std::wstring HigherClaim(const std::wstring& a, const std::wstring& b) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    return CompareRevision(b, a) > 0 ? b : a;
}

// One tree, every package. `markers` is true for the builtin tree, whose `0release_*.version`
// files name the revision the client was installed with; both trees carry `0release_*.bytes`
// manifests, in the package folder and in its ManifestFiles subfolder. A package may hold several
// manifests: the game writes the new one beside the previous revision and only deletes it later,
// which is what the 3283940 and 3299062 updates did. A package may also exist in one tree only.
bool ScanRoot(const std::wstring& root, RevisionSource source, bool markers, RootScan& scan) {
    if (!DirExists(root)) return true;
    for (const std::wstring& package : PackageDirs(root)) {
        const std::wstring dir = root + L"\\" + package;
        if (markers) {
            const std::vector<std::wstring> files = FilesWithPattern(dir, L"0release_*.version");
            if (files.size() >= kMaxPackageFiles) return false;  // the scan is capped; refuse rather than guess
            if (files.size() > 1) {
                // Two markers in one package: the client is mid-update and neither names the
                // installed revision on its own. Both claims are kept so a newer one still refuses
                // the tree.
                for (const std::wstring& file : files) {
                    ReleaseFile parsed;
                    const bool named = ParseReleaseFile(BaseName(file), L".version", parsed);
                    scan.rejected.push_back({named ? parsed.revision : std::wstring(), file});
                }
                LogWarn(L"два маркера ревизии в пакете " + package + L": ревизия не определена однозначно");
            } else if (!files.empty()) {
                ReleaseFile parsed;
                const bool named = ParseReleaseFile(BaseName(files[0]), L".version", parsed);
                if (!named) {
                    scan.rejected.push_back({{}, files[0]});
                } else if (parsed.package != package) {
                    scan.rejected.push_back({parsed.revision, files[0]});
                    LogWarn(L"маркер ревизии лежит в чужом пакете: " + BaseName(files[0]));
                } else {
                    std::wstring content;
                    const bool readable = ReadRevisionContent(files[0], content);
                    if (!readable || content != parsed.revision) {
                        scan.rejected.push_back({readable ? HigherClaim(parsed.revision, content) : parsed.revision, files[0]});
                        LogWarn(L"содержимое маркера ревизии не совпадает с именем: " + BaseName(files[0]));
                    } else {
                        scan.candidates.push_back({parsed.revision, package, source});
                    }
                }
            }
        }
        for (const std::wstring& manifestDir : {dir, dir + L"\\ManifestFiles"}) {
            const std::vector<std::wstring> files = FilesWithPattern(manifestDir, L"0release_*.bytes");
            if (files.empty()) continue;
            if (files.size() >= kMaxPackageFiles) return false;
            for (const std::wstring& file : files) {
                ReleaseFile parsed;
                if (!ParseReleaseFile(BaseName(file), L".bytes", parsed)) {
                    scan.rejected.push_back({{}, file});
                    LogWarn(L"пропущен манифест с неразобранным именем: " + BaseName(file));
                    continue;
                }
                if (parsed.package != package) {
                    scan.rejected.push_back({parsed.revision, file});
                    LogWarn(L"пропущен манифест чужого пакета: " + BaseName(file));
                    continue;
                }
                if (source == RevisionSource::Delta) scan.deltaManifestSeen = true;
                std::wstring headerPackage, headerRevision;
                if (!ReadManifestHeader(file, headerPackage, headerRevision)) {
                    scan.rejected.push_back({parsed.revision, file});
                    LogWarn(L"пропущен манифест без заголовка YooAsset: " + BaseName(file));
                    continue;
                }
                if (headerPackage != package || headerRevision != parsed.revision) {
                    const std::wstring claim = HigherClaim(parsed.revision, IsDigits(headerRevision) ? headerRevision : std::wstring());
                    scan.rejected.push_back({claim, file});
                    LogWarn(L"заголовок манифеста не совпадает с именем: " + BaseName(file));
                    continue;
                }
                if (FileExists(HashSibling(file))) {
                    if (!ManifestHashMatches(file)) {
                        scan.rejected.push_back({parsed.revision, file});
                        LogWarn(L"не совпадает .hash манифеста: " + BaseName(file));
                        continue;
                    }
                } else {
                    LogWarn(L"нет .hash рядом с манифестом, ревизия принята по заголовку: " + BaseName(file));
                }
                scan.candidates.push_back({parsed.revision, package, source});
            }
        }
    }
    return true;
}

std::wstring HeadVersion(const std::wstring& gameDir) {
    std::string bytes;
    if (ReadFileBytes(gameDir + L"\\game-launcher-config.json", bytes, 64u << 10)) {
        Json document;
        std::string error;
        if (ParseJson(bytes, document, error)) {
            const Json* version = document.Find("version");
            if (version && version->isString() && IsNumericVersion(version->asString())) return Widen(version->asString());
        }
    }
    // Bounded fallback: the first 64 KiB of the 8 MB launcher manifest, not a full parse.
    std::string head;
    if (!ReadFileBytes(gameDir + L"\\manifest.json", head, 64u << 10)) return {};
    const std::string needle = "\"version\"";
    std::size_t at = head.find(needle);
    while (at != std::string::npos) {
        std::size_t i = at + needle.size();
        while (i < head.size() && (head[i] == ' ' || head[i] == '\t' || head[i] == '\r' || head[i] == '\n')) ++i;
        if (i < head.size() && head[i] == ':') {
            ++i;
            while (i < head.size() && (head[i] == ' ' || head[i] == '\t' || head[i] == '\r' || head[i] == '\n')) ++i;
            if (i < head.size() && head[i] == '"') {
                const std::size_t end = head.find('"', i + 1);
                if (end != std::string::npos) {
                    const std::string value = head.substr(i + 1, end - i - 1);
                    if (IsNumericVersion(value)) return Widen(value);
                }
            }
        }
        at = head.find(needle, at + 1);
    }
    return {};
}

}  // namespace

bool IsGameDir(const std::wstring& dir) { return ValidGameRoot(dir); }

std::wstring ResRoot(const std::wstring& gameDir) { return gameDir + L"\\" + kDataDir + L"\\" + kResDir; }

std::wstring NormalizeGameDir(const std::wstring& chosen) {
    std::wstring path = Trim(chosen);
    if (path.empty()) return {};
    if (path.rfind(L"\\\\", 0) == 0) return {};
    std::replace(path.begin(), path.end(), L'/', L'\\');
    while (path.size() > 3 && path.back() == L'\\') path.pop_back();
    if (path.size() == 2 && path[1] == L':') path += L'\\';
    if (FileExists(path) && _wcsicmp(BaseName(path).c_str(), kGameExe) == 0) path = ParentDir(path);
    std::vector<std::wstring> candidates;
    candidates.push_back(path);
    candidates.push_back(path + L"\\AZUPRO_JP");
    const std::wstring parent = ParentDir(path);
    if (!parent.empty()) {
        candidates.push_back(parent);
        candidates.push_back(parent + L"\\AZUPRO_JP");
    }
    if (_wcsicmp(BaseName(path).c_str(), kDataDir) == 0) candidates.push_back(ParentDir(path));
    for (const std::wstring& candidate : candidates) {
        std::wstring normal = candidate;
        while (normal.size() > 3 && normal.back() == L'\\') normal.pop_back();
        if (ValidGameRoot(normal)) return normal;
    }
    return {};
}

std::wstring ReadGameVersion(const std::wstring& gameDir) { return HeadVersion(gameDir); }

bool ReadResVersions(const std::wstring& resRoot, std::map<std::wstring, std::wstring>& versions) {
    versions.clear();
    if (!DirExists(resRoot)) return false;
    for (const wchar_t* package : {L"default_package", L"raw_base_package", L"raw_streaming_package", L"static_package"}) {
        const PackageVersion version = ReadPackageVersion(resRoot, package);
        if (version.found && version.valid) versions[package] = version.value;
    }
    return !versions.empty();
}

RevisionInfo DetectLocalRevision(const std::wstring& gameDir) {
    RevisionInfo info;
    if (!IsGameDir(gameDir)) return info;
    RootScan scan;
    if (!ScanRoot(ResRoot(gameDir), RevisionSource::Builtin, true, scan)) return info;
    if (!ScanRoot(gameDir + L"\\" + kDataDir + L"\\" + kDeltaResDir, RevisionSource::Delta, false, scan)) return info;
    if (scan.candidates.empty()) return info;

    const RevisionCandidate* highest = &scan.candidates.front();
    bool highestBuiltin = highest->source == RevisionSource::Builtin;
    for (const RevisionCandidate& candidate : scan.candidates) {
        const int cmp = CompareRevision(candidate.revision, highest->revision);
        if (cmp > 0) {
            highest = &candidate;
            highestBuiltin = candidate.source == RevisionSource::Builtin;
        } else if (cmp == 0 && candidate.source == RevisionSource::Builtin) {
            highestBuiltin = true;
        }
    }
    // A rejected file only matters when it could have won: its own name claims a revision above the
    // winner, so the installed revision is not knowable and reporting the winner would be a guess.
    for (const RejectedCandidate& rejected : scan.rejected) {
        if (rejected.claim.empty() || CompareRevision(rejected.claim, highest->revision) <= 0) continue;
        LogWarn(L"отклонённый кандидат новее найденной ревизии " + highest->revision + L": " + rejected.path);
        return info;
    }
    info.revision = highest->revision;
    info.source = highestBuiltin ? RevisionSource::Builtin : RevisionSource::Delta;
    info.resourcesDownloaded = scan.deltaManifestSeen;
    for (const RevisionCandidate& candidate : scan.candidates) {
        if (std::find(info.packages.begin(), info.packages.end(), candidate.package) == info.packages.end())
            info.packages.push_back(candidate.package);
        auto it = info.packageRevisions.find(candidate.package);
        if (it == info.packageRevisions.end() || CompareRevision(candidate.revision, it->second) > 0)
            info.packageRevisions[candidate.package] = candidate.revision;
    }
    std::sort(info.packages.begin(), info.packages.end());
    info.valid = true;
    return info;
}

std::wstring LocalResourceRevision(const std::wstring& gameDir) {
    const RevisionInfo info = DetectLocalRevision(gameDir);
    return info.valid ? info.revision : std::wstring();
}

bool IsProcessRunning(const std::wstring& exeName) {
    if (exeName.empty()) return false;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof entry;
    bool found = false;
    if (Process32FirstW(snapshot, &entry)) {
        do {
            if (_wcsicmp(entry.szExeFile, exeName.c_str()) == 0) {
                found = true;
                break;
            }
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return found;
}

bool GameProcessesRunning(const std::function<bool(const std::wstring&)>& probe) {
    if (!probe) return false;
    return probe(kGameExe) || probe(kGameLauncherExe);
}

std::vector<std::wstring> CommonGameRoots(const std::wstring& exeDir) {
    std::vector<std::wstring> roots;
    auto add = [&](const std::wstring& root) {
        if (root.empty()) return;
        if (roots.size() >= 128) return;
        if (std::find(roots.begin(), roots.end(), root) == roots.end()) roots.push_back(root);
    };
    wchar_t buffer[MAX_PATH]{};
    if (GetEnvironmentVariableW(L"ProgramFiles", buffer, MAX_PATH) > 0) add(std::wstring(buffer) + L"\\YostarGames\\AZUPRO_JP");
    if (GetEnvironmentVariableW(L"ProgramFiles(x86)", buffer, MAX_PATH) > 0) add(std::wstring(buffer) + L"\\YostarGames\\AZUPRO_JP");
    const DWORD drives = GetLogicalDrives();
    for (int i = 0; i < 26 && roots.size() < 128; ++i) {
        if ((drives & (1u << i)) == 0) continue;
        const wchar_t letter = static_cast<wchar_t>(L'A' + i);
        const std::wstring drive = std::wstring(1, letter) + L":\\";
        if (GetDriveTypeW(drive.c_str()) != DRIVE_FIXED) continue;
        add(drive + L"YostarGames\\AZUPRO_JP");
        add(drive + L"Games\\YostarGames\\AZUPRO_JP");
        add(drive + L"AZUPRO_JP");
    }
    (void)exeDir;
    return roots;
}

std::wstring AutoDetectGameDir(const std::vector<std::wstring>& roots) {
    int probes = 0;
    for (const std::wstring& root : roots) {
        if (++probes > 128) break;
        if (ValidGameRoot(root)) return root;
        const std::wstring child = root + L"\\AZUPRO_JP";
        if (++probes > 128) break;
        if (ValidGameRoot(child)) return child;
    }
    return {};
}

}  // namespace blueward
