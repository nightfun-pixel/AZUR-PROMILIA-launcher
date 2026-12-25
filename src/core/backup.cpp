#include "core/backup.h"

#include <windows.h>

#include <algorithm>
#include <cstdlib>
#include <map>
#include <set>

#include "core/fileio.h"
#include "core/json.h"
#include "core/text.h"

namespace blueward {

namespace {

bool IsDigits(std::string_view value, std::size_t maxLength) {
    if (value.empty() || value.size() > maxLength) return false;
    for (const char c : value)
        if (c < '0' || c > '9') return false;
    return true;
}

std::string LowerAscii(std::string value) {
    for (char& c : value)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return value;
}

bool SafeBasename(const std::string& name, std::string& error) {
    if (name.empty() || name == "." || name == "..") {
        error = "the target has no usable basename";
        return false;
    }
    if (name.size() > 200) {
        error = "the target basename is longer than 200 characters";
        return false;
    }
    for (const char c : name) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (u < 0x20 || u == 0x7F) {
            error = "the target basename contains a control character";
            return false;
        }
        if (c == '<' || c == '>' || c == ':' || c == '"' || c == '/' || c == '\\' || c == '|' || c == '?' || c == '*') {
            error = "the target basename contains a character Windows cannot store";
            return false;
        }
    }
    if (name.back() == '.' || name.back() == ' ') {
        error = "the target basename must not end with a dot or space";
        return false;
    }
    return true;
}

}  // namespace

std::wstring BackupPathFor(const std::wstring& target) { return target + kBackupSuffix; }

std::wstring OriginalsRoot(const std::wstring& stateRoot) { return stateRoot + L"\\originals"; }

std::wstring OriginalsIndexPath(const std::wstring& stateRoot) { return OriginalsRoot(stateRoot) + L"\\index.json"; }

std::wstring PreviousRoot(const std::wstring& stateRoot) { return OriginalsRoot(stateRoot) + L"\\prev"; }

bool BackupBasename(const std::string& target, std::string& out, std::string& error) {
    out.clear();
    error.clear();
    const std::size_t slash = target.find_last_of('/');
    const std::string basename = slash == std::string::npos ? target : target.substr(slash + 1);
    if (!SafeBasename(basename, error)) return false;
    out = basename;
    return true;
}

namespace {

bool SafeVersion(const std::string& version, std::string& error) {
    if (version.size() > 64) {
        error = "the patch version is longer than 64 characters";
        return false;
    }
    return SafeBasename(version, error);
}

// Splits a stored snapshot folder and validates its shape; returns the segments.
bool SnapshotSegments(const std::string& relative, std::vector<std::wstring>& segments, std::string& error) {
    segments.clear();
    error.clear();
    if (relative.empty() || relative.size() > 160) {
        error = "the stored snapshot path is empty or too long";
        return false;
    }
    if (relative.find('/') != std::string::npos) {
        error = "the stored snapshot path must use backslashes";
        return false;
    }
    const std::wstring wide = Widen(relative);
    if (wide.front() == L'\\' || (wide.size() > 1 && wide[1] == L':')) {
        error = "the stored snapshot path must be relative";
        return false;
    }
    std::size_t at = 0;
    while (at <= wide.size()) {
        const std::size_t next = wide.find(L'\\', at);
        std::wstring part = wide.substr(at, next == std::wstring::npos ? std::wstring::npos : next - at);
        if (part.empty() || part == L"." || part == L"..") {
            error = "the stored snapshot path must not contain empty, '.' or '..' segments";
            return false;
        }
        if (part.find(L':') != std::wstring::npos) {
            error = "the stored snapshot path must not contain a drive letter";
            return false;
        }
        segments.push_back(std::move(part));
        if (next == std::wstring::npos) break;
        at = next + 1;
    }
    if (segments.size() != 2) {
        error = "the stored snapshot path must have exactly two segments";
        return false;
    }
    if (segments[0] != L"prev") {
        error = "the stored snapshot path must start with prev";
        return false;
    }
    if (!SafeVersion(Narrow(segments[1]), error)) return false;
    return true;
}

std::wstring SnapshotPath(const std::wstring& stateRoot, const std::vector<std::wstring>& segments) {
    std::wstring path = OriginalsRoot(stateRoot);
    for (const std::wstring& segment : segments) path += L"\\" + segment;
    return path;
}

}  // namespace

bool SnapshotDirRelative(const std::string& version, std::string& out, std::string& error) {
    out.clear();
    error.clear();
    if (!SafeVersion(version, error)) return false;
    out = "prev\\" + version;
    return true;
}

bool ResolveSnapshotDir(const std::wstring& stateRoot, const std::string& relative, std::wstring& out, std::string& error) {
    out.clear();
    std::vector<std::wstring> segments;
    if (!SnapshotSegments(relative, segments, error)) return false;
    out = SnapshotPath(stateRoot, segments);
    return true;
}

bool OriginalsRelative(const std::string& revision, const std::string& target, std::string& out, std::string& error) {
    out.clear();
    error.clear();
    if (!IsDigits(revision, 12)) {
        error = "the revision is not 1..12 digits";
        return false;
    }
    std::string basename;
    if (!BackupBasename(target, basename, error)) return false;
    out = revision + "\\" + basename + ".apbak";
    return true;
}

bool ResolveOriginalsRelative(const std::wstring& stateRoot, const std::string& relative, std::wstring& out, std::string& error) {
    out.clear();
    error.clear();
    if (relative.empty() || relative.size() > 260) {
        error = "the stored backup path is empty or too long";
        return false;
    }
    if (relative.find('/') != std::string::npos) {
        error = "the stored backup path must use backslashes";
        return false;
    }
    const std::wstring wide = Widen(relative);
    if (wide.front() == L'\\' || (wide.size() > 1 && wide[1] == L':')) {
        error = "the stored backup path must be relative";
        return false;
    }
    std::vector<std::wstring> segments;
    std::size_t at = 0;
    while (at <= wide.size()) {
        const std::size_t next = wide.find(L'\\', at);
        std::wstring part = wide.substr(at, next == std::wstring::npos ? std::wstring::npos : next - at);
        if (part.empty() || part == L"." || part == L"..") {
            error = "the stored backup path must not contain empty, '.' or '..' segments";
            return false;
        }
        if (part.find(L':') != std::wstring::npos) {
            error = "the stored backup path must not contain a drive letter";
            return false;
        }
        segments.push_back(std::move(part));
        if (next == std::wstring::npos) break;
        at = next + 1;
    }
    if (segments.size() != 2) {
        error = "the stored backup path must have exactly two segments";
        return false;
    }
    if (!IsDigits(Narrow(segments[0]), 12)) {
        error = "the stored backup folder must be a numeric revision";
        return false;
    }
    const std::wstring file = segments[1];
    const std::wstring suffix = kBackupSuffix;
    if (file.size() <= suffix.size() || file.compare(file.size() - suffix.size(), suffix.size(), suffix) != 0) {
        error = "the stored backup file must end with .apbak";
        return false;
    }
    if (!SafeBasename(Narrow(file.substr(0, file.size() - suffix.size())), error)) return false;
    out = OriginalsRoot(stateRoot) + L"\\" + segments[0] + L"\\" + file;
    return true;
}

bool OriginalsPath(const std::wstring& stateRoot, const std::string& revision, const std::string& target, std::wstring& out,
                   std::string& error) {
    std::string relative;
    if (!OriginalsRelative(revision, target, relative, error)) return false;
    return ResolveOriginalsRelative(stateRoot, relative, out, error);
}

void ReadOriginalsIndex(const std::wstring& stateRoot, std::vector<OriginalEntry>& entries) {
    entries.clear();
    std::string bytes;
    if (!ReadFileBytes(OriginalsIndexPath(stateRoot), bytes, 4u << 20)) return;
    Json document;
    std::string error;
    if (!ParseJson(bytes, document, error) || !document.isObject()) return;
    const Json* schema = document.Find("schema");
    if (!schema || !schema->isInteger() || schema->asInt() != kOriginalsIndexSchema) return;
    const Json* files = document.Find("files");
    if (!files || !files->isArray()) return;
    for (const Json& item : files->items()) {
        if (!item.isObject()) continue;
        const Json* target = item.Find("target");
        const Json* stored = item.Find("stored");
        if (!target || !target->isString() || target->asString().empty() || !stored || !stored->isString() ||
            stored->asString().empty())
            continue;
        OriginalEntry entry;
        entry.target = target->asString();
        entry.stored = stored->asString();
        const Json* hash = item.Find("before_sha256");
        if (hash && hash->isString()) entry.beforeSha256 = hash->asString();
        const Json* size = item.Find("before_size");
        if (size && size->isInteger() && size->asInt() > 0) entry.beforeSize = static_cast<std::uint64_t>(size->asInt());
        const Json* revision = item.Find("revision");
        if (revision && revision->isString()) entry.revision = revision->asString();
        const Json* patch = item.Find("patch_version");
        if (patch && patch->isString()) entry.patchVersion = patch->asString();
        const Json* storedAt = item.Find("stored_at");
        if (storedAt && storedAt->isString()) entry.storedAt = storedAt->asString();
        const Json* origin = item.Find("origin");
        if (origin && origin->isString()) entry.origin = origin->asString();
        entries.push_back(std::move(entry));
    }
}

namespace {

bool WriteOriginalsIndex(const std::wstring& stateRoot, const std::vector<OriginalEntry>& entries, std::string& error) {
    Json files = Json::Array();
    for (const OriginalEntry& entry : entries) {
        Json item = Json::Object();
        item.Set("target", Json::String(entry.target));
        item.Set("stored", Json::String(entry.stored));
        item.Set("before_sha256", Json::String(entry.beforeSha256));
        item.Set("before_size", Json::Int(static_cast<std::int64_t>(entry.beforeSize)));
        item.Set("revision", Json::String(entry.revision));
        item.Set("patch_version", Json::String(entry.patchVersion));
        item.Set("stored_at", Json::String(entry.storedAt));
        item.Set("origin", Json::String(entry.origin));
        files.Push(std::move(item));
    }
    Json document = Json::Object();
    document.Set("schema", Json::Int(kOriginalsIndexSchema));
    document.Set("files", std::move(files));
    if (!MakeDirs(OriginalsRoot(stateRoot))) {
        error = "cannot create the originals folder";
        return false;
    }
    return WriteFileAtomic(OriginalsIndexPath(stateRoot), DumpJson(document), error);
}

}  // namespace

bool UpsertOriginal(const std::wstring& stateRoot, const OriginalEntry& entry, std::string& error) {
    error.clear();
    std::wstring slot;
    if (!ResolveOriginalsRelative(stateRoot, entry.stored, slot, error)) return false;
    std::vector<OriginalEntry> entries;
    ReadOriginalsIndex(stateRoot, entries);
    const std::string target = LowerAscii(entry.target);
    const std::string revision = LowerAscii(entry.revision);
    entries.erase(std::remove_if(entries.begin(), entries.end(),
                                 [&](const OriginalEntry& existing) {
                                     return LowerAscii(existing.target) == target &&
                                            LowerAscii(existing.revision) == revision;
                                 }),
                  entries.end());
    entries.push_back(entry);
    return WriteOriginalsIndex(stateRoot, entries, error);
}

bool RemoveOriginals(const std::wstring& stateRoot, const std::vector<std::string>& targets, std::string& error,
                     std::string_view revision) {
    error.clear();
    if (targets.empty() || !FileExists(OriginalsIndexPath(stateRoot))) return true;
    std::vector<OriginalEntry> entries;
    ReadOriginalsIndex(stateRoot, entries);
    const std::string revFilter = LowerAscii(std::string(revision));
    const std::size_t before = entries.size();
    entries.erase(std::remove_if(entries.begin(), entries.end(),
                                 [&](const OriginalEntry& entry) {
                                     if (!revFilter.empty() && LowerAscii(entry.revision) != revFilter) return false;
                                     const std::string lower = LowerAscii(entry.target);
                                     return std::find_if(targets.begin(), targets.end(), [&](const std::string& target) {
                                                return LowerAscii(target) == lower;
                                            }) != targets.end();
                                 }),
                  entries.end());
    if (entries.size() == before) return true;
    return WriteOriginalsIndex(stateRoot, entries, error);
}

namespace {

struct CachedRevisionDir {
    std::string name;
    std::wstring path;
    std::size_t fileCount = 0;
    std::uint64_t totalBytes = 0;
    std::string latestStoredAt;
    std::uint64_t numeric = 0;
};

std::vector<CachedRevisionDir> ScanRevisionDirs(const std::wstring& stateRoot, const std::vector<OriginalEntry>& entries) {
    std::vector<CachedRevisionDir> out;
    const std::wstring root = OriginalsRoot(stateRoot);
    if (!DirExists(root)) return out;
    std::map<std::string, std::string> newestByRev;
    for (const OriginalEntry& entry : entries) {
        if (!IsDigits(entry.revision, 12)) continue;
        auto& newest = newestByRev[entry.revision];
        if (entry.storedAt > newest) newest = entry.storedAt;
    }
    WIN32_FIND_DATAW data{};
    HANDLE find = FindFirstFileW((root + L"\\*").c_str(), &data);
    if (find == INVALID_HANDLE_VALUE) return out;
    do {
        if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) continue;
        const std::wstring wname = data.cFileName;
        if (wname == L"." || wname == L".." || _wcsicmp(wname.c_str(), L"prev") == 0) continue;
        const std::string name = Narrow(wname);
        if (!IsDigits(name, 12)) continue;
        CachedRevisionDir rev;
        rev.name = name;
        rev.path = root + L"\\" + wname;
        rev.numeric = std::strtoull(name.c_str(), nullptr, 10);
        const auto it = newestByRev.find(name);
        if (it != newestByRev.end()) rev.latestStoredAt = it->second;
        for (const std::wstring& file : ListFiles(rev.path)) {
            ++rev.fileCount;
            rev.totalBytes += FileSize(file);
        }
        out.push_back(std::move(rev));
    } while (FindNextFileW(find, &data));
    FindClose(find);
    return out;
}

bool EntryBelongsToRevision(const OriginalEntry& entry, const std::string& rev) {
    if (entry.revision == rev) return true;
    const std::string prefix = rev + "\\";
    return entry.stored.rfind(prefix, 0) == 0;
}

}  // namespace

OriginalsCacheStats GetOriginalsCacheStats(const std::wstring& stateRoot) {
    OriginalsCacheStats stats;
    std::vector<OriginalEntry> entries;
    const auto dirs = ScanRevisionDirs(stateRoot, entries);
    stats.revisionCount = dirs.size();
    for (const CachedRevisionDir& dir : dirs) {
        stats.fileCount += dir.fileCount;
        stats.totalBytes += dir.totalBytes;
    }
    return stats;
}

bool PruneOriginalsCache(const std::wstring& stateRoot, const std::string& keepCurrentRev,
                         std::size_t maxRevisions, std::uint64_t maxTotalBytes) {
    std::vector<OriginalEntry> entries;
    ReadOriginalsIndex(stateRoot, entries);
    std::vector<CachedRevisionDir> dirs = ScanRevisionDirs(stateRoot, entries);
    if (dirs.empty()) return true;

    std::uint64_t totalBytes = 0;
    std::vector<CachedRevisionDir> others;
    std::size_t keptCount = 0;
    for (const CachedRevisionDir& dir : dirs) {
        totalBytes += dir.totalBytes;
        if (!keepCurrentRev.empty() && dir.name == keepCurrentRev) {
            ++keptCount;
        } else {
            others.push_back(dir);
        }
    }
    // Oldest first: lowest stored_at timestamp, then lowest numeric revision.
    std::sort(others.begin(), others.end(), [](const CachedRevisionDir& a, const CachedRevisionDir& b) {
        if (a.latestStoredAt != b.latestStoredAt) return a.latestStoredAt < b.latestStoredAt;
        return a.numeric < b.numeric;
    });

    std::set<std::string> dropped;
    std::size_t remainingCount = keptCount + others.size();
    for (const CachedRevisionDir& dir : others) {
        const bool overCount = remainingCount > maxRevisions;
        const bool overBytes = totalBytes > maxTotalBytes;
        if (!overCount && !overBytes) break;
        if (!DeleteTree(dir.path)) continue;
        dropped.insert(dir.name);
        --remainingCount;
        totalBytes = totalBytes >= dir.totalBytes ? totalBytes - dir.totalBytes : 0;
    }
    if (dropped.empty()) return true;

    const std::size_t before = entries.size();
    entries.erase(std::remove_if(entries.begin(), entries.end(),
                                 [&](const OriginalEntry& entry) {
                                     for (const std::string& rev : dropped)
                                         if (EntryBelongsToRevision(entry, rev)) return true;
                                     return false;
                                 }),
                  entries.end());
    if (entries.size() == before) return true;
    std::string error;
    return WriteOriginalsIndex(stateRoot, entries, error);
}

bool ClearOriginalsCache(const std::wstring& stateRoot, const std::wstring& excludeActiveRev, std::string& error) {
    error.clear();
    const std::string active = Narrow(excludeActiveRev);
    std::vector<OriginalEntry> entries;
    ReadOriginalsIndex(stateRoot, entries);
    const std::vector<CachedRevisionDir> dirs = ScanRevisionDirs(stateRoot, entries);
    std::set<std::string> dropped;
    bool allOk = true;
    for (const CachedRevisionDir& dir : dirs) {
        if (!active.empty() && dir.name == active) continue;
        if (!DeleteTree(dir.path)) {
            error = "cannot remove cached originals for revision " + dir.name;
            allOk = false;
            continue;
        }
        dropped.insert(dir.name);
    }
    if (!dropped.empty() && FileExists(OriginalsIndexPath(stateRoot))) {
        const std::size_t before = entries.size();
        entries.erase(std::remove_if(entries.begin(), entries.end(),
                                     [&](const OriginalEntry& entry) {
                                         for (const std::string& rev : dropped)
                                             if (EntryBelongsToRevision(entry, rev)) return true;
                                         return false;
                                     }),
                      entries.end());
        if (entries.size() != before) {
            std::string writeError;
            if (!WriteOriginalsIndex(stateRoot, entries, writeError)) {
                if (error.empty()) error = writeError;
                allOk = false;
            }
        }
    }
    return allOk;
}

bool BackupOnce(const std::wstring& target, const std::wstring& backup, bool& created, std::string& error) {
    created = false;
    if (FileExists(backup)) return true;
    if (!FileExists(target)) {
        error = "backup source does not exist";
        return false;
    }
    if (!CopyFileAtomic(target, backup, error)) return false;
    if (FileSize(backup) != FileSize(target)) {
        error = "backup size does not match the original";
        RemoveFile(backup);
        return false;
    }
    created = true;
    return true;
}

bool RestoreOne(const std::wstring& backup, const std::wstring& target, std::string& error) {
    if (!FileExists(backup)) {
        error = "backup file is missing";
        return false;
    }
    const DWORD targetAttributes = GetFileAttributesW(target.c_str());
    const bool readOnly = targetAttributes != INVALID_FILE_ATTRIBUTES && (targetAttributes & FILE_ATTRIBUTE_READONLY) != 0;
    if (!CopyFileAtomic(backup, target, error)) return false;
    if (readOnly) SetFileAttributesW(target.c_str(), FILE_ATTRIBUTE_READONLY);
    return true;
}

}  // namespace blueward
