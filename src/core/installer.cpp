#include "core/installer.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <set>

#include "miniz.h"

#include "core/backup.h"
#include "core/delta.h"
#include "core/errors.h"
#include "core/fileio.h"
#include "core/gamepath.h"
#include "core/http.h"
#include "core/json.h"
#include "core/log.h"
#include "core/messages.h"
#include "core/sha256.h"
#include "core/text.h"
#include "core/zip.h"

namespace blueward {

namespace {

constexpr int kStateSchema = 2;
constexpr int kJournalSchema = 2;
constexpr std::uint64_t kHeadroom = 64ull << 20;
constexpr int kSearchDepth = 8;
constexpr std::size_t kSearchEntries = 200000;
constexpr std::uint64_t kSearchMillis = 15000;

std::wstring Timestamp() {
    SYSTEMTIME now{};
    GetLocalTime(&now);
    wchar_t text[40];
    swprintf(text, 40, L"%04u%02u%02u-%02u%02u%02u", now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond);
    return text;
}

std::string IsoTimestamp() {
    SYSTEMTIME now{};
    GetSystemTime(&now);
    char text[32];
    snprintf(text, 32, "%04u-%02u-%02uT%02u:%02u:%02uZ", now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond);
    return text;
}

std::string LowerAscii(std::string value) {
    for (char& c : value)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return value;
}

bool AllDigits(const std::string& value, std::size_t maxLength) {
    if (value.empty() || value.size() > maxLength) return false;
    for (const char c : value)
        if (c < '0' || c > '9') return false;
    return true;
}

std::wstring BaseLower(const std::wstring& path) {
    std::wstring name = BaseName(path);
    for (wchar_t& c : name) c = static_cast<wchar_t>(towlower(c));
    return name;
}

Json FileJson(const ResolvedFile& file, bool journal) {
    Json entry = Json::Object();
    entry.Set("source", Json::String(file.source));
    entry.Set("target", Json::String(file.target));
    entry.Set("resolved_target", Json::String(Narrow(file.targetPath)));
    entry.Set("resolved_via", Json::String(file.resolvedVia));
    entry.Set("before_sha256", Json::String(file.beforeSha256));
    entry.Set("before_size", Json::Int(static_cast<std::int64_t>(file.beforeSize)));
    entry.Set("sha256", Json::String(file.sha256));
    entry.Set("size", Json::Int(static_cast<std::int64_t>(file.size)));
    entry.Set("attributes", Json::Int(static_cast<std::int64_t>(file.attributes)));
    entry.Set("backup_rel", Json::String(file.backupRel));
    if (journal) {
        entry.Set("backup", Json::String(Narrow(file.backupPath)));
        entry.Set("backup_reused", Json::Bool(file.backupReused));
        entry.Set("backup_indexed", Json::Bool(file.backupIndexed));
        entry.Set("already_installed", Json::Bool(file.skipped));
        entry.Set("committed", Json::Bool(file.committed));
    } else {
        entry.Set("installed_sha256", Json::String(file.sha256));
        entry.Set("installed_size", Json::Int(static_cast<std::int64_t>(file.size)));
    }
    return entry;
}

Json PreviousJson(const PreviousVersion& previous) {
    Json files = Json::Array();
    for (const PreviousFile& file : previous.files) {
        Json entry = Json::Object();
        entry.Set("target", Json::String(file.target));
        entry.Set("size", Json::Int(static_cast<std::int64_t>(file.size)));
        entry.Set("sha256", Json::String(file.sha256));
        entry.Set("attributes", Json::Int(static_cast<std::int64_t>(file.attributes)));
        files.Push(std::move(entry));
    }
    Json document = Json::Object();
    document.Set("version", Json::String(previous.version));
    document.Set("revision", Json::String(previous.revision));
    document.Set("snapshot_dir", Json::String(previous.snapshotRel));
    document.Set("files", std::move(files));
    return document;
}

Json StateJson(const InstallState& state) {
    Json files = Json::Array();
    for (const ResolvedFile& file : state.files) files.Push(FileJson(file, false));
    Json document = Json::Object();
    document.Set("schema", Json::Int(kStateSchema));
    document.Set("originals_root", Json::String("originals"));
    document.Set("game_root", Json::String(Narrow(state.gameRoot)));
    document.Set("patch_version", Json::String(state.patchVersion));
    document.Set("game_version", Json::String(state.gameVersion));
    document.Set("resource_revision", Json::String(state.resourceRevision));
    document.Set("manifest_sha256", Json::String(state.manifestSha256));
    document.Set("installed_at", Json::String(state.installedAt));
    document.Set("files", std::move(files));
    if (state.previous.present) document.Set("previous", PreviousJson(state.previous));
    return document;
}

Json JournalJson(const InstallState& state, const std::string& status) {
    Json files = Json::Array();
    for (const ResolvedFile& file : state.files) files.Push(FileJson(file, true));
    Json document = Json::Object();
    document.Set("schema", Json::Int(kJournalSchema));
    document.Set("status", Json::String(status));
    document.Set("created", Json::String(IsoTimestamp()));
    document.Set("game_root", Json::String(Narrow(state.gameRoot)));
    document.Set("patch_version", Json::String(state.patchVersion));
    document.Set("game_version", Json::String(state.gameVersion));
    document.Set("resource_revision", Json::String(state.resourceRevision));
    document.Set("manifest_sha256", Json::String(state.manifestSha256));
    document.Set("files", std::move(files));
    return document;
}

bool ParseFileEntry(const Json& entry, bool journal, const std::wstring& stateRoot, const std::string& revision, ResolvedFile& file,
                    std::string& error) {
    const Json* source = entry.Find("source");
    const Json* target = entry.Find("target");
    const Json* resolved = entry.Find("resolved_target");
    const Json* via = entry.Find("resolved_via");
    const Json* beforeHash = entry.Find("before_sha256");
    const Json* beforeSize = entry.Find("before_size");
    const Json* newHash = entry.Find(journal ? "sha256" : "installed_sha256");
    const Json* newSize = entry.Find(journal ? "size" : "installed_size");
    const Json* attributes = entry.Find("attributes");
    if (!source || !source->isString() || !target || !target->isString() || !resolved || !resolved->isString() || !via ||
        !via->isString() || !beforeHash || !beforeHash->isString() || !beforeSize || !beforeSize->isInteger() || !newHash ||
        !newHash->isString() || !newSize || !newSize->isInteger()) {
        error = "a state entry is incomplete";
        return false;
    }
    file.source = source->asString();
    file.target = target->asString();
    file.targetPath = Widen(resolved->asString());
    file.resolvedVia = via->asString();
    file.beforeSha256 = beforeHash->asString();
    file.beforeSize = static_cast<std::uint64_t>(beforeSize->asInt());
    file.sha256 = newHash->asString();
    file.size = static_cast<std::uint64_t>(newSize->asInt());
    file.attributes = attributes && attributes->isInteger() ? static_cast<DWORD>(attributes->asInt()) : FILE_ATTRIBUTE_NORMAL;
    file.backupRel.clear();
    file.backupPath.clear();
    std::string pathError;
    const Json* rel = entry.Find("backup_rel");
    if (rel && rel->isString() && !rel->asString().empty()) {
        std::wstring slot;
        if (!ResolveOriginalsRelative(stateRoot, rel->asString(), slot, pathError)) {
            error = "a state entry has an unsafe backup path";
            return false;
        }
        file.backupRel = rel->asString();
        file.backupPath = slot;
    } else {
        // Schema 1: install.json gets the derived slot, a journal keeps its recorded sibling.
        OriginalsRelative(revision, file.target, file.backupRel, pathError);
        const Json* legacy = journal ? entry.Find("backup") : nullptr;
        file.backupPath = legacy && legacy->isString() ? Widen(legacy->asString()) : BackupPathFor(file.targetPath);
    }
    if (journal) {
        const Json* reused = entry.Find("backup_reused");
        const Json* indexed = entry.Find("backup_indexed");
        const Json* skipped = entry.Find("already_installed");
        const Json* committed = entry.Find("committed");
        file.backupReused = reused && reused->type() == Json::Type::Bool && reused->asBool();
        file.backupIndexed = !(indexed && indexed->type() == Json::Type::Bool) || indexed->asBool();
        file.skipped = skipped && skipped->type() == Json::Type::Bool && skipped->asBool();
        file.committed = committed && committed->type() == Json::Type::Bool && committed->asBool();
    }
    if (file.beforeSize == 0 || file.size == 0 || !IsSha256Hex(file.beforeSha256) || !IsSha256Hex(file.sha256)) {
        error = "a state entry has an invalid identity";
        return false;
    }
    return true;
}

// Lenient by design: a damaged `previous` block only hides the rollback action. It must never stop
// restore-to-vanilla, and the restore transaction re-validates every path and hash anyway.
bool ParsePrevious(const Json& node, const std::wstring& stateRoot, PreviousVersion& previous) {
    previous = {};
    if (!node.isObject()) return false;
    const Json* version = node.Find("version");
    const Json* revision = node.Find("revision");
    const Json* dir = node.Find("snapshot_dir");
    const Json* files = node.Find("files");
    if (!version || !version->isString() || !revision || !revision->isString() || !dir || !dir->isString() || !files ||
        !files->isArray() || files->items().empty())
        return false;
    PreviousVersion parsed;
    parsed.version = version->asString();
    parsed.revision = revision->asString();
    parsed.snapshotRel = dir->asString();
    if (parsed.version.empty() || !AllDigits(parsed.revision, 12)) return false;
    std::wstring dirPath;
    std::string pathError;
    if (!ResolveSnapshotDir(stateRoot, parsed.snapshotRel, dirPath, pathError)) return false;
    for (const Json& entry : files->items()) {
        if (!entry.isObject()) return false;
        const Json* target = entry.Find("target");
        const Json* hash = entry.Find("sha256");
        const Json* size = entry.Find("size");
        if (!target || !target->isString() || !hash || !hash->isString() || !size || !size->isInteger()) return false;
        std::string why;
        if (!IsAllowedPatchTarget(target->asString(), why)) return false;
        PreviousFile file;
        file.target = target->asString();
        file.sha256 = hash->asString();
        file.size = static_cast<std::uint64_t>(size->asInt());
        const Json* attributes = entry.Find("attributes");
        file.attributes = attributes && attributes->isInteger() ? static_cast<DWORD>(attributes->asInt()) : FILE_ATTRIBUTE_NORMAL;
        if (file.size == 0 || !IsSha256Hex(file.sha256)) return false;
        parsed.files.push_back(std::move(file));
    }
    parsed.present = true;
    previous = std::move(parsed);
    return true;
}

bool ReadStateFile(const std::wstring& path, InstallState& state, std::string& status, std::string& error,
                   const std::wstring& stateRoot) {
    state = {};
    status.clear();
    std::string bytes;
    if (!ReadFileBytes(path, bytes, 4u << 20)) {
        error = "cannot read the state file";
        return false;
    }
    Json document;
    std::string parseError;
    if (!ParseJson(bytes, document, parseError) || !document.isObject()) {
        error = "the state file is not valid JSON: " + parseError;
        return false;
    }
    const Json* schema = document.Find("schema");
    if (!schema || !schema->isInteger() || (schema->asInt() != 1 && schema->asInt() != kStateSchema)) {
        error = "unsupported state schema";
        return false;
    }
    const Json* gameRoot = document.Find("game_root");
    if (!gameRoot || !gameRoot->isString()) {
        error = "the state file has no game_root";
        return false;
    }
    state.schema = static_cast<int>(schema->asInt());
    state.gameRoot = Widen(gameRoot->asString());
    const Json* patch = document.Find("patch_version");
    if (patch && patch->isString()) state.patchVersion = patch->asString();
    const Json* game = document.Find("game_version");
    if (game && game->isString()) state.gameVersion = game->asString();
    const Json* revision = document.Find("resource_revision");
    if (revision && revision->isString()) state.resourceRevision = revision->asString();
    const Json* manifestHash = document.Find("manifest_sha256");
    if (manifestHash && manifestHash->isString()) state.manifestSha256 = manifestHash->asString();
    const Json* installedAt = document.Find("installed_at");
    if (installedAt && installedAt->isString()) state.installedAt = installedAt->asString();
    const Json* statusValue = document.Find("status");
    if (statusValue && statusValue->isString()) status = statusValue->asString();
    const Json* files = document.Find("files");
    if (!files || !files->isArray() || files->items().empty()) {
        error = "the state file has no files";
        return false;
    }
    const bool journal = !status.empty();
    for (const Json& entry : files->items()) {
        ResolvedFile file;
        if (!ParseFileEntry(entry, journal, stateRoot, state.resourceRevision, file, error)) return false;
        state.files.push_back(std::move(file));
    }
    const Json* previous = document.Find("previous");
    if (!journal && previous) ParsePrevious(*previous, stateRoot, state.previous);
    return true;
}

bool WriteState(const std::wstring& path, const InstallState& state, std::string& error) {
    MakeDirs(ParentDir(path));
    return WriteFileAtomic(path, DumpJson(StateJson(state)), error);
}

bool WriteJournal(const std::wstring& dir, const InstallState& state, const std::string& status, std::string& error) {
    return WriteFileAtomic(dir + L"\\journal.json", DumpJson(JournalJson(state, status)), error);
}

std::wstring JournalName(const std::wstring& backupsRoot) {
    MakeDirs(backupsRoot);
    const std::wstring base = Timestamp();
    std::wstring dir = backupsRoot + L"\\" + base;
    for (int attempt = 2; DirExists(dir); ++attempt) {
        if (attempt > 100) break;
        dir = backupsRoot + L"\\" + base + L"-" + std::to_wstring(attempt);
    }
    return dir;
}

std::vector<std::wstring> JournalDirs(const std::wstring& backupsRoot) {
    std::vector<std::wstring> dirs;
    if (!DirExists(backupsRoot)) return dirs;
    WIN32_FIND_DATAW data{};
    HANDLE find = FindFirstFileW((backupsRoot + L"\\*").c_str(), &data);
    if (find == INVALID_HANDLE_VALUE) return dirs;
    do {
        if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) continue;
        const std::wstring name = data.cFileName;
        if (name == L"." || name == L"..") continue;
        const std::wstring dir = backupsRoot + L"\\" + name;
        if (FileExists(dir + L"\\journal.json")) dirs.push_back(dir);
    } while (FindNextFileW(find, &data));
    FindClose(find);
    std::sort(dirs.begin(), dirs.end(), [](const std::wstring& a, const std::wstring& b) { return BaseName(a) > BaseName(b); });
    return dirs;
}

bool ReparseBelow(const std::wstring& gameDir, const std::wstring& path) {
    auto hasReparse = [](const std::wstring& value) {
        const DWORD attributes = GetFileAttributesW(value.c_str());
        return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
    };
    std::wstring current = gameDir;
    if (hasReparse(current)) return true;
    std::wstring relative = path.size() > gameDir.size() ? path.substr(gameDir.size()) : std::wstring();
    std::size_t at = 0;
    while (at < relative.size()) {
        while (at < relative.size() && relative[at] == L'\\') ++at;
        if (at >= relative.size()) break;
        std::size_t next = relative.find(L'\\', at);
        current += L"\\" + relative.substr(at, next == std::string::npos ? std::string::npos : next - at);
        const DWORD attributes = GetFileAttributesW(current.c_str());
        if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) return true;
        if (next == std::string::npos) break;
        at = next;
    }
    return false;
}

bool SearchRoot(const std::wstring& root, const std::wstring& basenameLower, std::vector<std::wstring>& matches, bool& limitReached) {
    if (!DirExists(root)) return true;
    struct Item {
        std::wstring dir;
        int depth;
    };
    std::vector<Item> queue{{root, 0}};
    std::size_t visited = 0;
    const ULONGLONG started = GetTickCount64();
    for (std::size_t index = 0; index < queue.size(); ++index) {
        if (GetTickCount64() - started > kSearchMillis) {
            limitReached = true;
            return false;
        }
        const Item item = queue[index];
        WIN32_FIND_DATAW data{};
        HANDLE find = FindFirstFileW((item.dir + L"\\*").c_str(), &data);
        if (find == INVALID_HANDLE_VALUE) continue;
        do {
            const std::wstring name = data.cFileName;
            if (name == L"." || name == L"..") continue;
            if (++visited > kSearchEntries) {
                limitReached = true;
                FindClose(find);
                return false;
            }
            if ((data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) continue;
            if (_wcsicmp(name.c_str(), basenameLower.c_str()) == 0 && (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                matches.push_back(item.dir + L"\\" + name);
                continue;
            }
            if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 && item.depth < kSearchDepth) queue.push_back({item.dir + L"\\" + name, item.depth + 1});
        } while (FindNextFileW(find, &data));
        FindClose(find);
    }
    return true;
}

std::wstring GateText(const std::wstring& revision, const std::wstring& detail) {
    return msg::RevisionUpdate(revision) + L" " + detail;
}

// A missing payload on a tree whose revision already equals the manifest is a damaged install,
// not an outdated game: the "update the game" sentence would name the revision that is on disk.
bool RevisionMismatch(const InstallPlan& plan) {
    const std::wstring local = LocalResourceRevision(plan.gameDir);
    return !local.empty() && local != Widen(plan.resourceRevision);
}

bool ReplaceWithNew(const std::wstring& target, const std::wstring& staged, const std::string& expectedSha, DWORD attributes,
                    std::string& error) {
    MakeDirs(ParentDir(target));
    const std::wstring temp = target + L".blueward-new";
    if (!CopyFileAtomic(staged, temp, error)) return false;
    std::string hash;
    if (!Sha256File(temp, hash) || hash != expectedSha) {
        error = "the staged copy does not match the manifest hash";
        RemoveFile(temp);
        return false;
    }
    if (FileExists(target)) SetFileAttributesW(target.c_str(), FILE_ATTRIBUTE_NORMAL);
    bool replaced = ReplaceFileW(target.c_str(), temp.c_str(), nullptr, REPLACEFILE_WRITE_THROUGH, nullptr, nullptr) != FALSE;
    if (!replaced) replaced = MoveFileExW(temp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
    if (!replaced) {
        error = "cannot replace the target (Windows " + std::to_string(GetLastError()) + ")";
        RemoveFile(temp);
        return false;
    }
    if (!Sha256File(target, hash) || hash != expectedSha) {
        error = "the replaced target does not match the manifest hash";
        return false;
    }
    if (attributes != INVALID_FILE_ATTRIBUTES) SetFileAttributesW(target.c_str(), attributes);
    return true;
}

// Applies the delta blob to `<target>.blueward-new`, verifies it, and swaps it in. The base is
// re-hashed inside ApplyZstdPatch, so a target changed after Gate B stops here with E_DELTA_BASE.
bool ReplaceWithPatched(const std::wstring& target, const std::wstring& deltaPath, const ResolvedFile& file,
                        std::string& error, std::string& code) {
    const std::wstring temp = target + L".blueward-new";
    if (!ApplyZstdPatch(target, deltaPath, temp, file.beforeSha256, file.size, file.sha256, error, &code)) return false;
    if (FileExists(target)) SetFileAttributesW(target.c_str(), FILE_ATTRIBUTE_NORMAL);
    bool replaced = ReplaceFileW(target.c_str(), temp.c_str(), nullptr, REPLACEFILE_WRITE_THROUGH, nullptr, nullptr) != FALSE;
    if (!replaced) replaced = MoveFileExW(temp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
    if (!replaced) {
        code = "E_DELTA_APPLY";
        error = "cannot replace the target (Windows " + std::to_string(GetLastError()) + ")";
        RemoveFile(temp);
        return false;
    }
    std::string hash;
    if (!Sha256File(target, hash) || hash != file.sha256) {
        code = "E_DELTA_OUTPUT";
        error = "the replaced target does not match the manifest hash";
        return false;
    }
    if (file.attributes != INVALID_FILE_ATTRIBUTES) SetFileAttributesW(target.c_str(), file.attributes);
    return true;
}

bool BackupMatches(const std::wstring& path, std::uint64_t size, const std::string& sha256) {
    std::string hash;
    return FileExists(path) && FileSize(path) == size && Sha256File(path, hash) && hash == sha256;
}

// Only plain YooAsset manifest files can be served gzipped by the official CDN without a
// Content-Encoding header (0release_<package>_<revision>.bytes/.hash). Other repair assets stay
// raw even if their first two bytes happen to look like gzip magic.
bool IsGzipManifestRepairUrl(const std::string& url) {
    const std::size_t slash = url.find_last_of('/');
    if (slash == std::string::npos) return false;
    const std::string_view name = std::string_view(url).substr(slash + 1);
    if (name.size() <= 8 || name.rfind("0release_", 0) != 0) return false;
    const auto endsWith = [&](std::string_view suffix) {
        return name.size() > suffix.size() && name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0;
    };
    if (!endsWith(".bytes") && !endsWith(".hash")) return false;
    for (const char c : name) {
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '-')) return false;
    }
    return true;
}

class GzipReader {
public:
    ~GzipReader() {
        if (handle_ != INVALID_HANDLE_VALUE) CloseHandle(handle_);
    }
    GzipReader() = default;
    GzipReader(const GzipReader&) = delete;
    GzipReader& operator=(const GzipReader&) = delete;

    bool Open(const std::wstring& path) {
        handle_ = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (handle_ == INVALID_HANDLE_VALUE) return false;
        LARGE_INTEGER size{};
        if (!GetFileSizeEx(handle_, &size) || size.QuadPart < 0) return false;
        remaining_ = static_cast<std::uint64_t>(size.QuadPart);
        return true;
    }
    std::uint64_t Remaining() const { return remaining_; }
    bool ReadExact(void* data, std::size_t size) {
        if (size > remaining_) return false;
        std::size_t got = 0;
        if (!ReadChunk(data, size, got)) return false;
        return got == size;
    }
    bool ReadChunk(void* data, std::size_t wanted, std::size_t& got) {
        got = 0;
        const std::uint64_t limit = (std::min)(static_cast<std::uint64_t>(wanted), remaining_);
        auto* out = static_cast<unsigned char*>(data);
        while (got < limit) {
            DWORD n = 0;
            const DWORD ask = static_cast<DWORD>((std::min)(static_cast<std::uint64_t>(limit - got), 1ull << 20));
            if (!ReadFile(handle_, out + got, ask, &n, nullptr) || n == 0) return false;
            got += n;
            remaining_ -= n;
        }
        return true;
    }

private:
    HANDLE handle_ = INVALID_HANDLE_VALUE;
    std::uint64_t remaining_ = 0;
};

enum class GzipDecodeResult { Ok, Cancelled, Size, Invalid, Io };

GzipDecodeResult DecodeGzipManifestFile(const std::wstring& source, const std::wstring& destination, std::uint64_t expectedSize,
                                       const std::atomic<bool>& cancel) {
    GzipReader reader;
    if (!reader.Open(source)) return GzipDecodeResult::Io;
    std::uint32_t headerCrc = MZ_CRC32_INIT;
    auto readHeader = [&](void* data, std::size_t size) {
        if (!reader.ReadExact(data, size)) return false;
        headerCrc = static_cast<std::uint32_t>(
            mz_crc32(headerCrc, static_cast<const mz_uint8*>(data), size));
        return true;
    };
    unsigned char header[10];
    if (!readHeader(header, sizeof header)) return GzipDecodeResult::Invalid;
    if (header[0] != 0x1f || header[1] != 0x8b || header[2] != 8 || (header[3] & 0xE0) != 0)
        return GzipDecodeResult::Invalid;
    const unsigned char flags = header[3];
    if ((flags & 0x04) != 0) {  // FEXTRA
        unsigned char lengthBytes[2];
        if (!readHeader(lengthBytes, 2)) return GzipDecodeResult::Invalid;
        std::size_t extra = static_cast<std::size_t>(lengthBytes[0]) | (static_cast<std::size_t>(lengthBytes[1]) << 8);
        unsigned char buffer[4096];
        while (extra > 0) {
            const std::size_t chunk = (std::min)(extra, sizeof buffer);
            if (!readHeader(buffer, chunk)) return GzipDecodeResult::Invalid;
            extra -= chunk;
        }
    }
    for (const unsigned char fieldFlag : {0x08, 0x10}) {  // FNAME, FCOMMENT
        if ((flags & fieldFlag) == 0) continue;
        for (;;) {
            unsigned char byte = 0;
            if (!readHeader(&byte, 1)) return GzipDecodeResult::Invalid;
            if (byte == 0) break;
        }
    }
    if ((flags & 0x02) != 0) {  // FHCRC
        unsigned char stored[2];
        if (!reader.ReadExact(stored, 2)) return GzipDecodeResult::Invalid;
        const std::uint32_t expected = headerCrc & 0xFFFFu;
        const std::uint32_t actual = static_cast<std::uint32_t>(stored[0]) | (static_cast<std::uint32_t>(stored[1]) << 8);
        if (expected != actual) return GzipDecodeResult::Invalid;
    }

    HANDLE out = CreateFileW(destination.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (out == INVALID_HANDLE_VALUE) return GzipDecodeResult::Io;
    auto cleanup = [&] { CloseHandle(out); out = INVALID_HANDLE_VALUE; };

    std::array<mz_uint8, TINFL_LZ_DICT_SIZE> dictionary{};
    tinfl_decompressor decompressor;
    tinfl_init(&decompressor);
    std::vector<unsigned char> input(64u << 10);
    std::size_t pos = 0, end = 0, dictOffset = 0;
    std::uint64_t total = 0;
    std::uint32_t crc = MZ_CRC32_INIT;
    tinfl_status status = TINFL_STATUS_NEEDS_MORE_INPUT;
    for (;;) {
        if (cancel.load()) {
            cleanup();
            return GzipDecodeResult::Cancelled;
        }
        if (pos == end) {
            std::size_t got = 0;
            if (reader.Remaining() > 0) {
                if (!reader.ReadChunk(input.data(), input.size(), got)) {
                    cleanup();
                    return GzipDecodeResult::Io;
                }
            }
            pos = 0;
            end = got;
        }
        if (end == 0 && status != TINFL_STATUS_HAS_MORE_OUTPUT) {
            cleanup();
            return GzipDecodeResult::Invalid;
        }
        std::size_t inBytes = end - pos;
        std::size_t outBytes = TINFL_LZ_DICT_SIZE - dictOffset;
        const mz_uint32 inflateFlags = reader.Remaining() > 0 ? TINFL_FLAG_HAS_MORE_INPUT : 0;
        const std::size_t offeredInput = inBytes;
        status = tinfl_decompress(&decompressor, input.data() + pos, &inBytes, dictionary.data(),
                                 dictionary.data() + dictOffset, &outBytes, inflateFlags);
        pos += inBytes;
        if (outBytes > 0) {
            if (total > expectedSize || outBytes > expectedSize - total) {
                cleanup();
                return GzipDecodeResult::Size;
            }
            DWORD written = 0;
            if (!WriteFile(out, dictionary.data() + dictOffset, static_cast<DWORD>(outBytes), &written, nullptr) ||
                written != outBytes) {
                cleanup();
                return GzipDecodeResult::Io;
            }
            crc = static_cast<std::uint32_t>(
                mz_crc32(crc, dictionary.data() + dictOffset, outBytes));
            total += outBytes;
            dictOffset = (dictOffset + outBytes) & (TINFL_LZ_DICT_SIZE - 1);
        }
        if (status == TINFL_STATUS_DONE) break;
        if (status < 0) {
            cleanup();
            return GzipDecodeResult::Invalid;
        }
        if (status == TINFL_STATUS_NEEDS_MORE_INPUT) {
            if (pos == end && reader.Remaining() == 0) {
                cleanup();
                return GzipDecodeResult::Invalid;
            }
            if (inBytes == 0 && outBytes == 0 && offeredInput > 0) {
                cleanup();
                return GzipDecodeResult::Invalid;
            }
            continue;
        }
        if (status == TINFL_STATUS_HAS_MORE_OUTPUT) continue;
        cleanup();
        return GzipDecodeResult::Invalid;
    }

    unsigned char trailer[8];
    std::size_t trailerGot = 0;
    const std::size_t buffered = end - pos;
    if (buffered > 0) {
        const std::size_t take = (std::min)(buffered, sizeof trailer);
        std::memcpy(trailer, input.data() + pos, take);
        pos += take;
        trailerGot = take;
    }
    if (trailerGot < sizeof trailer) {
        if (!reader.ReadExact(trailer + trailerGot, sizeof trailer - trailerGot)) {
            cleanup();
            return GzipDecodeResult::Invalid;
        }
    }
    if (pos != end || reader.Remaining() != 0) {  // trailing data after the single member
        cleanup();
        return GzipDecodeResult::Invalid;
    }
    const auto readLe32 = [](const unsigned char* bytes) {
        return static_cast<std::uint32_t>(bytes[0]) | (static_cast<std::uint32_t>(bytes[1]) << 8) |
               (static_cast<std::uint32_t>(bytes[2]) << 16) | (static_cast<std::uint32_t>(bytes[3]) << 24);
    };
    if (readLe32(trailer) != crc ||
        total > 0xFFFFFFFFull || readLe32(trailer + 4) != static_cast<std::uint32_t>(total)) {
        cleanup();
        return GzipDecodeResult::Invalid;
    }
    if (total != expectedSize) {
        cleanup();
        return GzipDecodeResult::Size;
    }
    if (!FlushFileBuffers(out)) {
        cleanup();
        return GzipDecodeResult::Io;
    }
    cleanup();
    return GzipDecodeResult::Ok;
}

// Downloads one repair asset to `part`, reporting the same kind of progress phases as an install.
// The caller deletes `part` on every failure; a size mismatch and a hash mismatch are distinct
// codes because the publisher's repair pack is checked by identity, not by HTTP success.
bool DownloadRepair(const RepairEntry& entry, const std::wstring& part, const std::wstring& name, HttpClient& http,
                    const ProgressFn& progress, std::atomic<bool>& cancel, std::wstring& message, std::string& code) {
    std::string why;
    if (!IsAllowedRepairUrl(entry.url, why)) {
        code = "E_REPAIR_URL";
        message = msg::RepairUrl(name);
        return false;
    }
    MakeDirs(ParentDir(part));
    HANDLE file = CreateFileW(part.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        code = "E_REPAIR_DOWNLOAD";
        message = msg::RepairDownload(name);
        return false;
    }
    bool cancelled = false, failed = false, writeFailed = false;
    std::uint64_t received = 0;
    auto lastTick = std::chrono::steady_clock::now();
    const HttpResult result = http.Get(
        entry.url, {},
        [&](const HttpResult& headers) {
            if (cancel.load()) {
                cancelled = true;
                return false;
            }
            if (headers.status != 200) {
                failed = true;
                return false;
            }
            if (progress && !progress("repairing", 0, entry.size)) {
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
            DWORD written = 0;
            if (!WriteFile(file, data, static_cast<DWORD>(size), &written, nullptr) || written != size) {
                writeFailed = true;
                return false;
            }
            received += size;
            const auto now = std::chrono::steady_clock::now();
            if (progress && (received >= entry.size ||
                             std::chrono::duration_cast<std::chrono::milliseconds>(now - lastTick).count() >= 250)) {
                lastTick = now;
                if (!progress("repairing", received, entry.size)) {
                    cancelled = true;
                    return false;
                }
            }
            return true;
        });
    CloseHandle(file);
    if (cancelled) {
        RemoveFile(part);
        code.clear();
        message = msg::RepairCancelled();
        return false;
    }
    if (writeFailed || failed || !result.completed || result.status != 200) {
        RemoveFile(part);
        code = "E_REPAIR_DOWNLOAD";
        message = msg::RepairDownload(name);
        return false;
    }
    // The official CDN occasionally serves a gzip-wrapped manifest file without a
    // Content-Encoding header. Only manifest repair URLs are inspected; every other repair
    // asset is treated as raw bytes.
    if (IsGzipManifestRepairUrl(entry.url)) {
        unsigned char magic[2] = {};
        DWORD magicRead = 0;
        HANDLE probe = CreateFileW(part.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                   nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        const bool gzipMagic = probe != INVALID_HANDLE_VALUE &&
                               ReadFile(probe, magic, sizeof magic, &magicRead, nullptr) && magicRead == sizeof magic &&
                               magic[0] == 0x1f && magic[1] == 0x8b;
        if (probe != INVALID_HANDLE_VALUE) CloseHandle(probe);
        if (gzipMagic) {
            const std::wstring decoded = part + L".decoded";
            RemoveFile(decoded);
            const GzipDecodeResult decodedResult = DecodeGzipManifestFile(part, decoded, entry.size, cancel);
            if (decodedResult == GzipDecodeResult::Cancelled) {
                RemoveFile(part);
                RemoveFile(decoded);
                code.clear();
                message = msg::RepairCancelled();
                return false;
            }
            if (decodedResult == GzipDecodeResult::Size) {
                RemoveFile(part);
                RemoveFile(decoded);
                code = "E_REPAIR_SIZE";
                message = msg::RepairSize(name);
                return false;
            }
            if (decodedResult != GzipDecodeResult::Ok) {
                RemoveFile(part);
                RemoveFile(decoded);
                code = "E_REPAIR_DOWNLOAD";
                message = msg::RepairDownload(name);
                return false;
            }
            if (!MoveFileExW(decoded.c_str(), part.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
                RemoveFile(part);
                RemoveFile(decoded);
                code = "E_REPAIR_DOWNLOAD";
                message = msg::RepairDownload(name);
                return false;
            }
        }
    }
    if (FileSize(part) != entry.size) {
        RemoveFile(part);
        code = "E_REPAIR_SIZE";
        message = msg::RepairSize(name);
        return false;
    }
    if (progress && !progress("verifying", 0, entry.size)) {
        RemoveFile(part);
        code.clear();
        message = msg::RepairCancelled();
        return false;
    }
    std::string hash;
    std::string shaErr;
    auto lastHashTick = std::chrono::steady_clock::now();
    const bool hashed = Sha256File(
        part, hash,
        [&](std::uint64_t done, std::uint64_t tot) {
            if (cancel.load()) return false;
            if (!progress) return true;
            const auto now = std::chrono::steady_clock::now();
            if (done >= tot || std::chrono::duration_cast<std::chrono::milliseconds>(now - lastHashTick).count() >= 250) {
                lastHashTick = now;
                return progress("verifying", done, tot);
            }
            return true;
        },
        shaErr);
    if (cancel.load()) {
        RemoveFile(part);
        code.clear();
        message = msg::RepairCancelled();
        return false;
    }
    if (!hashed || hash != entry.sha256) {
        RemoveFile(part);
        code = "E_REPAIR_HASH";
        message = msg::RepairHash(name);
        return false;
    }
    code.clear();
    return true;
}

bool SnapshotFileFor(const std::wstring& stateRoot, const std::string& snapshotRel, const std::string& target, std::wstring& out) {
    std::string basename, error;
    std::wstring dir;
    if (!BackupBasename(target, basename, error) || !ResolveSnapshotDir(stateRoot, snapshotRel, dir, error)) return false;
    out = dir + L"\\" + Widen(basename);
    return true;
}

struct SnapshotItem {
    std::wstring source;
    std::string target;
    std::string sha256;
    std::uint64_t size = 0;
    DWORD attributes = FILE_ATTRIBUTE_NORMAL;
};

enum class SnapshotOutcome { Ok, Mismatch, Failed };

// Copies the current targets into <state>\originals\prev\<version>\ and verifies every copy. A
// mismatch means the tree is not the recorded install; the caller carries the older snapshot
// forward and installs without a new one instead of refusing.
SnapshotOutcome WriteSnapshot(const std::wstring& stateRoot, const std::string& version, const std::string& revision,
                              const std::vector<SnapshotItem>& items, PreviousVersion& previous, std::wstring& failing,
                              std::string& error) {
    previous = {};
    failing.clear();
    error.clear();
    std::string relative;
    std::wstring dir;
    if (!SnapshotDirRelative(version, relative, error) || !ResolveSnapshotDir(stateRoot, relative, dir, error)) {
        return SnapshotOutcome::Failed;
    }
    if (!DeleteTree(dir) || !MakeDirs(dir)) {
        error = "cannot create the snapshot folder";
        return SnapshotOutcome::Failed;
    }
    PreviousVersion built;
    built.version = version;
    built.revision = revision;
    built.snapshotRel = relative;
    for (const SnapshotItem& item : items) {
        std::wstring path;
        if (!SnapshotFileFor(stateRoot, relative, item.target, path)) {
            error = "the target has no usable basename";
            DeleteTree(dir);
            return SnapshotOutcome::Failed;
        }
        std::string copyError;
        if (!CopyFileAtomic(item.source, path, copyError)) {
            error = copyError;
            failing = BaseName(item.source);
            DeleteTree(dir);
            return SnapshotOutcome::Failed;
        }
        std::string hash;
        if (FileSize(path) != item.size || !Sha256File(path, hash) || hash != item.sha256) {
            failing = BaseName(item.source);
            DeleteTree(dir);
            return SnapshotOutcome::Mismatch;
        }
        PreviousFile file;
        file.target = item.target;
        file.sha256 = item.sha256;
        file.size = item.size;
        file.attributes = item.attributes;
        built.files.push_back(std::move(file));
    }
    built.present = true;
    previous = std::move(built);
    return SnapshotOutcome::Ok;
}

// Keeps the named version folders and removes every other snapshot.
void PruneSnapshots(const std::wstring& stateRoot, const std::vector<std::wstring>& keep) {
    const std::wstring root = PreviousRoot(stateRoot);
    if (!DirExists(root)) return;
    WIN32_FIND_DATAW data{};
    HANDLE find = FindFirstFileW((root + L"\\*").c_str(), &data);
    if (find == INVALID_HANDLE_VALUE) return;
    do {
        const std::wstring name = data.cFileName;
        if (name == L"." || name == L"..") continue;
        const std::wstring path = root + L"\\" + name;
        if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            RemoveFile(path);
            continue;
        }
        bool kept = false;
        for (const std::wstring& version : keep)
            if (_wcsicmp(name.c_str(), version.c_str()) == 0) kept = true;
        if (!kept) DeleteTree(path);
    } while (FindNextFileW(find, &data));
    FindClose(find);
}

// Removes the snapshot folder this attempt created unless the attempt committed.
class SnapshotGuard {
public:
    explicit SnapshotGuard(std::wstring dir) : dir_(std::move(dir)) {}
    SnapshotGuard(const SnapshotGuard&) = delete;
    SnapshotGuard& operator=(const SnapshotGuard&) = delete;
    ~SnapshotGuard() {
        if (!keep_ && !dir_.empty()) DeleteTree(dir_);
    }
    void Keep() { keep_ = true; }

private:
    std::wstring dir_;
    bool keep_ = false;
};

const PreviousFile* FindPreviousFile(const std::vector<PreviousFile>& files, const std::string& target) {
    for (const PreviousFile& file : files)
        if (_stricmp(file.target.c_str(), target.c_str()) == 0) return &file;
    return nullptr;
}

bool SameTargetSet(const std::vector<ResolvedFile>& current, const std::vector<PreviousFile>& previous) {
    if (current.size() != previous.size()) return false;
    for (const ResolvedFile& file : current)
        if (!FindPreviousFile(previous, file.target)) return false;
    return true;
}

bool UnderDir(const std::wstring& dir, const std::wstring& path) {
    std::wstring root = FullPath(dir), child = FullPath(path);
    for (wchar_t& c : root) c = static_cast<wchar_t>(towlower(c));
    for (wchar_t& c : child) c = static_cast<wchar_t>(towlower(c));
    return child.size() > root.size() && child.compare(0, root.size(), root) == 0 && child[root.size()] == L'\\';
}

bool Rollback(const InstallState& state, const std::wstring& stateRoot, const std::wstring& journalDir, bool& complete,
              std::vector<std::wstring>& failed) {
    complete = true;
    std::vector<std::string> restored;
    for (auto it = state.files.rbegin(); it != state.files.rend(); ++it) {
        const ResolvedFile& file = *it;
        std::string hash;
        if (file.skipped && FileExists(file.targetPath) && Sha256File(file.targetPath, hash) && hash == file.sha256) {
            // This file was already the patch's output before the transaction and was never touched.
            RemoveFile(file.targetPath + L".blueward-new");
            continue;
        }
        if (FileExists(file.targetPath) && Sha256File(file.targetPath, hash) && hash == file.beforeSha256) {
            RemoveFile(file.targetPath + L".blueward-new");
            continue;
        }
        if (!BackupMatches(file.backupPath, file.beforeSize, file.beforeSha256)) {
            failed.push_back(BaseName(file.targetPath));
            complete = false;
            continue;
        }
        std::string error;
        if (!CopyFileAtomic(file.backupPath, file.targetPath, error) || !Sha256File(file.targetPath, hash) || hash != file.beforeSha256) {
            failed.push_back(BaseName(file.targetPath));
            complete = false;
            continue;
        }
        if (file.attributes != INVALID_FILE_ATTRIBUTES) SetFileAttributesW(file.targetPath.c_str(), file.attributes);
        RemoveFile(file.backupPath);
        // Only vanilla originals are listed in originals\index.json; a previous-version snapshot is
        // not, so a rollback of that transaction must leave the index alone.
        if (file.backupIndexed) restored.push_back(file.target);
        RemoveFile(file.targetPath + L".blueward-new");
    }
    if (!restored.empty()) {
        std::string error;
        RemoveOriginals(stateRoot, restored, error);
    }
    if (!journalDir.empty() && complete) DeleteTree(journalDir);
    return complete;
}

void RemoveCreatedBackups(const std::wstring& stateRoot, const std::vector<std::wstring>& paths, const std::vector<std::string>& targets) {
    for (const std::wstring& path : paths) RemoveFile(path);
    std::string error;
    RemoveOriginals(stateRoot, targets, error);
}

class GameLock {
public:
    ~GameLock() {
        if (mutex_) {
            ReleaseMutex(mutex_);
            CloseHandle(mutex_);
        }
    }
    bool Acquire(const std::wstring& gameDir, std::string& error) {
        std::wstring canonical = FullPath(gameDir);
        for (wchar_t& c : canonical) c = static_cast<wchar_t>(towlower(c));
        std::string hash;
        Sha256String(Narrow(canonical), hash);
        const std::wstring name = L"Local\\BluewardGameFiles-" + Widen(hash);
        mutex_ = CreateMutexW(nullptr, FALSE, name.c_str());
        if (!mutex_) {
            error = "cannot create the per-game mutex";
            return false;
        }
        const DWORD wait = WaitForSingleObject(mutex_, 30000);
        if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED) {
            CloseHandle(mutex_);
            mutex_ = nullptr;
            error = "another BLUEWARD instance holds the game lock";
            return false;
        }
        return true;
    }

private:
    HANDLE mutex_ = nullptr;
};

bool EnoughSpace(const std::wstring& path, std::uint64_t needed) {
    ULARGE_INTEGER freeBytes{};
    if (!GetDiskFreeSpaceExW(path.c_str(), &freeBytes, nullptr, nullptr)) return true;
    return freeBytes.QuadPart >= needed;
}

std::wstring JoinErrors(const std::vector<std::wstring>& errors) {
    std::wstring message;
    for (std::size_t i = 0; i < errors.size(); ++i) {
        if (i > 0) message += L"\n";
        message += errors[i];
    }
    return message;
}

std::wstring UniqueRepairTemp(const std::wstring& stateRoot, const std::string& prefix) {
    static std::atomic<unsigned long long> sequence{0};
    const unsigned long long n = sequence.fetch_add(1);
    return stateRoot + L"\\" + Widen(prefix) + L"-" + std::to_wstring(static_cast<unsigned long>(GetCurrentProcessId())) + L"-" +
           std::to_wstring(static_cast<unsigned long long>(GetTickCount64())) + L"-" + std::to_wstring(n) + L".part";
}

std::string RunningFailureCode() {
    return IsProcessRunning(kGameLauncherExe) ? "E_LAUNCHER_RUNNING" : "E_GAME_RUNNING";
}

std::wstring RunningFailureMessage() {
    return msg::FromUtf8(IsProcessRunning(kGameLauncherExe) ? msg::kLauncherRunning : msg::kGameRunning);
}

// The official Yostar CDN routes describe 1.0.2 assets only. Refuse them for every other client
// version so a future game build never downloads a same-named asset from the wrong release.
bool CdnGameVersionMatches(const InstallPlan& plan) {
    if (plan.gameVersion != "1.0.2" || plan.gameDir.empty()) return false;
    const std::wstring local = ReadGameVersion(plan.gameDir);
    return local.empty() || local == L"1.0.2";
}

bool CdnRevisionMatches(const InstallPlan& plan) {
    if (plan.schema != 2 || plan.resourceRevision.empty() || plan.gameDir.empty()) return false;
    if (!CdnGameVersionMatches(plan)) return false;
    const std::wstring local = LocalResourceRevision(plan.gameDir);
    return !local.empty() && local == Widen(plan.resourceRevision);
}

bool MakeCdnRepairEntry(const ResolvedFile& file, RepairEntry& entry) {
    std::string why;
    const std::string url = CdnRepairUrlForTarget(file.target);
    if (url.empty() || !IsAllowedCdnRepairUrl(url, why)) return false;
    entry.source = file.source;
    entry.url = url;
    entry.sha256 = file.beforeSha256;
    entry.size = file.beforeSize;
    return true;
}

bool BuildCdnRepairEntry(const InstallPlan& plan, const ResolvedFile& file, RepairEntry& entry) {
    if (!CdnRevisionMatches(plan)) return false;
    return MakeCdnRepairEntry(file, entry);
}

bool RepairUrlAllowedForFile(const InstallPlan& plan, const ResolvedFile& file, const std::string& url, std::string& why) {
    if (!IsAllowedRepairUrl(url, why)) return false;
    std::string cdnWhy;
    if (IsAllowedCdnRepairUrl(url, cdnWhy)) {
        if (!CdnGameVersionMatches(plan)) {
            why = "the official CDN repair route is only for game 1.0.2";
            return false;
        }
        if (plan.schema != 2) {
            why = "the official CDN repair URL requires a schema-2 plan";
            return false;
        }
        if (!CdnRevisionMatches(plan)) {
            why = "the local resource revision does not match the manifest revision";
            return false;
        }
        if (CdnRepairUrlForTarget(file.target) != url) {
            why = "the official CDN URL does not match the payload's delta BundleFiles target";
            return false;
        }
    }
    return true;
}

bool HasRemoteRepair(const InstallPlan& plan, const ResolvedFile& file, std::uint64_t& repairSize, bool cdnRevisionMatches) {
    if (const RepairEntry* entry = FindRepair(plan, file.source)) {
        repairSize = entry->size;
        return true;
    }
    RepairEntry cdn;
    if (cdnRevisionMatches && MakeCdnRepairEntry(file, cdn)) {
        repairSize = cdn.size;
        return true;
    }
    return false;
}

std::vector<RepairEntry> RepairCandidates(const InstallPlan& plan, const ResolvedFile& file) {
    std::vector<RepairEntry> candidates;
    auto add = [&](const RepairEntry& raw) {
        if (raw.source != file.source) return;
        for (const RepairEntry& existing : candidates)
            if (existing.url == raw.url) return;
        RepairEntry entry;
        entry.source = file.source;
        entry.url = raw.url;
        // Always verify downloaded bytes against the manifest payload identity, never against a
        // separately supplied repair block value.
        entry.sha256 = file.beforeSha256;
        entry.size = file.beforeSize;
        candidates.push_back(std::move(entry));
    };
    RepairEntry cdn;
    if (BuildCdnRepairEntry(plan, file, cdn)) add(cdn);
    if (const RepairEntry* listed = FindRepair(plan, file.source)) add(*listed);
    for (const RepairEntry& entry : plan.repair) {
        if (entry.source != file.source) continue;
        std::string cdnWhy;
        if (IsAllowedCdnRepairUrl(entry.url, cdnWhy) && !CdnGameVersionMatches(plan)) continue;
        add(entry);
    }
    return candidates;
}

}  // namespace

std::wstring InstallStatePath(const std::wstring& stateRoot) { return stateRoot + L"\\install.json"; }

std::wstring JournalDir(const std::wstring& backupsRoot) { return JournalName(backupsRoot); }

bool HasInstallState(const std::wstring& stateRoot) { return FileExists(InstallStatePath(stateRoot)); }

bool InstalledVersion(const std::wstring& stateRoot, std::string& version, std::wstring* installedAt) {
    version.clear();
    if (!HasInstallState(stateRoot)) return false;
    InstallState state;
    std::string status, error;
    if (!ReadStateFile(InstallStatePath(stateRoot), state, status, error, stateRoot)) return false;
    version = state.patchVersion;
    if (installedAt) *installedAt = Widen(state.installedAt);
    return true;
}

const RepairEntry* FindRepair(const InstallPlan& plan, std::string_view source) {
    for (const RepairEntry& entry : plan.cdnRepair)
        if (entry.source == source) return &entry;
    for (const RepairEntry& entry : plan.repair) {
        if (entry.source != source) continue;
        std::string why;
        if (IsAllowedCdnRepairUrl(entry.url, why) && !CdnGameVersionMatches(plan)) continue;
        return &entry;
    }
    return nullptr;
}

bool BuildPlan(const Manifest& manifest, const std::wstring& gameDir, InstallPlan& plan, std::string& error) {
    plan = {};
    error.clear();
    if (!IsGameDir(gameDir)) {
        plan.errorCode = "E_GAME_INVALID";
        error = "not a valid game folder";
        return false;
    }
    plan.patchVersion = manifest.patch.version;
    plan.gameVersion = manifest.patch.gameVersion;
    plan.resourceRevision = manifest.patch.resourceRevision;
    plan.manifestSha256 = manifest.sha256;
    plan.zipSize = manifest.patch.size;
    plan.zipSha256 = manifest.patch.sha256;
    plan.archiveUrl = manifest.patch.url;
    plan.schema = manifest.schema;
    plan.deltaArchive = manifest.patch.delta;
    plan.hasFallback = manifest.patch.hasFallback;
    plan.fallbackUrl = manifest.patch.fallback.url;
    plan.fallbackSha256 = manifest.patch.fallback.sha256;
    plan.fallbackSize = manifest.patch.fallback.size;
    plan.repair = manifest.patch.repair;
    plan.gameDir = gameDir;
    plan.resRoot = ResRoot(gameDir);
    if (!CdnGameVersionMatches(plan)) {
        plan.repair.erase(std::remove_if(plan.repair.begin(), plan.repair.end(),
                                         [](const RepairEntry& entry) {
                                             std::string why;
                                             return IsAllowedCdnRepairUrl(entry.url, why);
                                         }),
                          plan.repair.end());
    }
    const std::wstring rootA = gameDir + L"\\" + kDataDir + L"\\.res";
    const std::wstring rootB = ResRoot(gameDir);
    for (const PatchFile& file : manifest.patch.files) {
        ResolvedFile resolved;
        resolved.source = file.source;
        resolved.target = file.target;
        resolved.beforeSha256 = file.beforeSha256;
        resolved.beforeSize = file.beforeSize;
        resolved.sha256 = file.sha256;
        resolved.size = file.size;
        resolved.hasDelta = file.hasDelta;
        resolved.deltaSha256 = file.delta.sha256;
        resolved.deltaSize = file.delta.size;
        if (!SafeJoin(gameDir, file.target, resolved.exactPath)) {
            plan.errorCode = "E_MANIFEST_TARGET";
            error = "target escapes the game folder: " + file.target;
            return false;
        }
        const std::wstring basename = BaseName(resolved.exactPath);
        const std::wstring basenameLower = BaseLower(resolved.exactPath);
        resolved.targetPath = resolved.exactPath;
        if (ReparseBelow(gameDir, resolved.exactPath)) {
            plan.errorCode = "E_TARGET_REPARSE";
            error = "a target component is a reparse point: " + file.target;
            return false;
        }
        if (DirExists(resolved.exactPath)) {
            plan.errorCode = "E_TARGET_NOT_FILE";
            error = "the target is a directory: " + file.target;
            return false;
        }
        if (FileExists(resolved.exactPath)) {
            resolved.resolvedVia = "exact";
        } else {
            std::vector<std::wstring> matches;
            bool limit = false;
            if (!SearchRoot(rootA, basenameLower, matches, limit) || !SearchRoot(rootB, basenameLower, matches, limit)) {
                plan.errorCode = "E_TARGET_SEARCH";
                error = "the fallback search exceeded its limit";
                return false;
            }
            if (matches.size() > 1) {
                plan.errorCode = "E_TARGET_AMBIGUOUS";
                error = "more than one file matches " + Narrow(basename);
                return false;
            }
            if (matches.size() == 1) {
                resolved.targetPath = matches[0];
                resolved.resolvedVia = matches[0].rfind(rootA, 0) == 0 ? "fallback-a" : "fallback-b";
            } else {
                resolved.missing = true;
                resolved.resolvedVia = "missing";
            }
        }
        resolved.backupPath = BackupPathFor(resolved.targetPath);
        const DWORD attributes = GetFileAttributesW(resolved.targetPath.c_str());
        resolved.attributes = attributes == INVALID_FILE_ATTRIBUTES ? FILE_ATTRIBUTE_NORMAL : attributes;
        plan.files.push_back(std::move(resolved));
    }
    // The document decided the window: schema 1 is 5..16 for every launcher, schema 2 up to 600.
    const std::size_t payloadLimit = manifest.schema == 2 ? kMaxPayloadsV2 : kMaxPayloads;
    if (plan.files.size() < kMinPayloads || plan.files.size() > payloadLimit) {
        plan.errorCode = "E_MANIFEST_SCHEMA";
        error = manifest.schema == 2 ? "the manifest does not list 5 to 600 payloads"
                                     : "the manifest does not list 5 to 16 payloads";
        return false;
    }
    // Schema-2 delta BundleFiles targets can be repaired from the official JP CDN only while the
    // installed resource revision matches the manifest. The URL is derived from the validated
    // target basename; the manifest supplies no CDN address.
    if (CdnRevisionMatches(plan)) {
        for (const ResolvedFile& file : plan.files) {
            RepairEntry entry;
            if (!MakeCdnRepairEntry(file, entry)) continue;
            plan.cdnRepair.push_back(std::move(entry));
        }
    }
    return true;
}

bool SelectFullPatch(InstallPlan& plan, std::string& error) {
    error.clear();
    if (!plan.deltaArchive) return true;
    if (!plan.hasFallback) {
        plan.errorCode = "E_MANIFEST_SCHEMA";
        error = "the delta manifest has no full fallback archive";
        return false;
    }
    plan.deltaArchive = false;
    plan.archiveUrl = plan.fallbackUrl;
    plan.zipSize = plan.fallbackSize;
    plan.zipSha256 = plan.fallbackSha256;
    return true;
}

bool CheckGameRevision(const InstallPlan& plan, std::wstring& message, std::string* code) {
    message.clear();
    if (code) code->clear();
    if (plan.resourceRevision.empty()) {
        message = msg::FromUtf8(msg::kRevisionUnknown);
        if (code) *code = "E_MANIFEST_REVISION";
        return false;
    }
    const std::wstring local = LocalResourceRevision(plan.gameDir);
    if (local.empty()) return true;  // Gate A skipped; Gate B is authoritative
    if (local != Widen(plan.resourceRevision)) {
        message = msg::RevisionUpdate(Widen(plan.resourceRevision));
        if (code) *code = "E_VERSION_REVISION";
        return false;
    }
    return true;
}

bool CheckGameVersion(const InstallPlan& plan, const std::wstring& localVersion, std::wstring& message) {
    message.clear();
    if (plan.gameVersion.empty() || localVersion.empty()) return true;
    if (Widen(plan.gameVersion) == localVersion) return true;
    message = msg::GameVersion(Widen(plan.gameVersion), localVersion);
    return false;
}

GateResult CheckBefore(const InstallPlan& plan, const std::wstring& stateRoot, std::wstring& detail, std::string* code, bool* usedManaged,
                       std::vector<TargetState>* states) {
    detail.clear();
    if (code) *code = "E_VERSION_BEFORE";
    if (usedManaged) *usedManaged = false;
    if (states) states->clear();
    InstallState managed;
    std::string managedStatus, managedError;
    const bool managedValid = HasInstallState(stateRoot) &&
                              ReadStateFile(InstallStatePath(stateRoot), managed, managedStatus, managedError, stateRoot) &&
                              IsSamePath(managed.gameRoot, plan.gameDir);
    const bool cdnMatches = CdnRevisionMatches(plan);
    bool allAfter = true;
    for (const ResolvedFile& file : plan.files) {
        const std::wstring name = BaseName(file.targetPath);
        if (!FileExists(file.targetPath)) {
            if (states) states->push_back(TargetState::Unknown);
            std::uint64_t repairSize = 0;
            if (HasRemoteRepair(plan, file, repairSize, cdnMatches)) {
                if (code) *code = "E_VERSION_BEFORE_REPAIRABLE";
                detail = msg::GateDetailMissingRepairable(name);
                return GateResult::NeedsRestore;
            }
            detail = msg::GateDetailMissing(name);
            return GateResult::Missing;
        }
        const std::uint64_t size = FileSize(file.targetPath);
        std::string current;
        const bool hashed = Sha256File(file.targetPath, current);
        // Already this patch's exact output: leave the file alone and do not make a backup for it.
        if (hashed && size == file.size && current == file.sha256) {
            if (states) states->push_back(TargetState::After);
            continue;
        }
        allAfter = false;
        if (hashed && size == file.beforeSize && current == file.beforeSha256) {
            if (states) states->push_back(TargetState::Before);
            continue;
        }
        bool reused = false;
        bool installedOutput = false;
        bool previousOutput = false;
        if (managedValid) {
            for (const ResolvedFile& entry : managed.files) {
                if (entry.target != file.target) continue;
                installedOutput = hashed && current == entry.sha256;
                if (installedOutput) {
                    std::wstring slot;
                    std::string slotError;
                    const bool haveSlot =
                        !entry.backupRel.empty() && ResolveOriginalsRelative(stateRoot, entry.backupRel, slot, slotError);
                    // The disk holds the installed translation and its vanilla original is still in
                    // the state folder: the supported managed update path, not an unknown file.
                    reused = (haveSlot && BackupMatches(slot, file.beforeSize, file.beforeSha256)) ||
                             BackupMatches(BackupPathFor(file.targetPath), file.beforeSize, file.beforeSha256);
                }
                break;
            }
            for (const PreviousFile& entry : managed.previous.files) {
                if (_stricmp(entry.target.c_str(), file.target.c_str()) == 0 && hashed && current == entry.sha256)
                    previousOutput = true;
            }
        }
        if (reused) {
            if (states) states->push_back(TargetState::Before);
            if (usedManaged) *usedManaged = true;
            continue;
        }
        if (installedOutput || previousOutput) {
            if (states) states->push_back(TargetState::Previous);
            detail = msg::GateDetailPrevious(name);
            return GateResult::NeedsRestore;
        }
        if (states) states->push_back(TargetState::Unknown);
        std::uint64_t repairSize = 0;
        if (HasRemoteRepair(plan, file, repairSize, cdnMatches)) {
            if (code) *code = "E_VERSION_BEFORE_REPAIRABLE";
            detail = msg::GateDetailRepairable(name);
        } else {
            if (code) *code = "E_VERSION_BEFORE";
            detail = msg::GateDetailForeign(name);
        }
        return GateResult::NeedsRestore;
    }
    if (code) code->clear();
    return allAfter ? GateResult::AlreadyInstalled : GateResult::Ok;
}

namespace {

bool FindLocalOriginal(const InstallPlan& plan, const ResolvedFile& file, const std::wstring& stateRoot,
                       const std::vector<OriginalEntry>& originalsIndex, std::wstring& outSource) {
    outSource.clear();
    std::wstring slot;
    std::string slotError;
    if (OriginalsPath(stateRoot, plan.resourceRevision, file.target, slot, slotError) &&
        BackupMatches(slot, file.beforeSize, file.beforeSha256)) {
        outSource = slot;
        return true;
    }
    const std::wstring sibling = BackupPathFor(file.targetPath);
    if (BackupMatches(sibling, file.beforeSize, file.beforeSha256)) {
        outSource = sibling;
        return true;
    }
    const std::string wantHash = LowerAscii(file.beforeSha256);
    for (const OriginalEntry& entry : originalsIndex) {
        if (entry.beforeSize != file.beforeSize || LowerAscii(entry.beforeSha256) != wantHash) continue;
        std::wstring cand;
        std::string relErr;
        if (ResolveOriginalsRelative(stateRoot, entry.stored, cand, relErr) &&
            BackupMatches(cand, file.beforeSize, file.beforeSha256)) {
            outSource = cand;
            return true;
        }
    }
    return false;
}

}  // namespace

GateSummary CheckBeforeDetailed(const InstallPlan& plan, const std::wstring& stateRoot) {
    GateSummary summary;
    summary.total = static_cast<int>(plan.files.size());
    if (plan.files.empty()) {
        summary.result = GateResult::Missing;
        summary.code = "E_MANIFEST";
        summary.detail = L"В патче нет ни одного файла.";
        return summary;
    }

    InstallState state;
    std::string stateStatus, stateError;
    const bool hasState =
        HasInstallState(stateRoot) && ReadStateFile(InstallStatePath(stateRoot), state, stateStatus, stateError, stateRoot) &&
        IsSamePath(state.gameRoot, plan.gameDir);
    std::vector<OriginalEntry> originalsIndex;
    ReadOriginalsIndex(stateRoot, originalsIndex);

    const bool cdnMatches = CdnRevisionMatches(plan);
    bool allAfter = true;
    bool hasMissing = false;
    std::string firstCode;
    std::wstring firstDetail;
    std::string firstUnfixableCode;
    std::wstring firstUnfixableDetail;
    std::wstring firstUnfixableName;

    for (std::size_t i = 0; i < plan.files.size(); ++i) {
        const ResolvedFile& file = plan.files[i];
        const std::wstring name = BaseName(file.targetPath.empty() ? Widen(file.target) : file.targetPath);
        if (!FileExists(file.targetPath)) {
            summary.states.push_back(TargetState::Unknown);
            ++summary.missingCount;
            hasMissing = true;
            allAfter = false;
            std::wstring localSrc;
            std::uint64_t repairSize = 0;
            if (FindLocalOriginal(plan, file, stateRoot, originalsIndex, localSrc)) {
                summary.localBackupIndices.push_back(i);
                ++summary.localBackupCount;
                if (firstDetail.empty()) {
                    firstCode = "E_VERSION_BEFORE_REPAIRABLE";
                    firstDetail = msg::GateDetailMissingRepairable(name);
                }
            } else if (HasRemoteRepair(plan, file, repairSize, cdnMatches)) {
                summary.remoteRepairIndices.push_back(i);
                ++summary.remoteRepairableCount;
                summary.remoteRepairBytes += repairSize;
                if (firstDetail.empty()) {
                    firstCode = "E_VERSION_BEFORE_REPAIRABLE";
                    firstDetail = msg::GateDetailMissingRepairable(name);
                }
            } else {
                summary.unfixableMissingIndices.push_back(i);
                ++summary.unfixableMissingCount;
                if (firstUnfixableName.empty()) firstUnfixableName = name;
                if (firstUnfixableDetail.empty()) {
                    firstUnfixableCode = "E_TARGET";
                    firstUnfixableDetail = msg::GateDetailMissing(name);
                }
                if (firstDetail.empty()) {
                    firstCode = "E_TARGET";
                    firstDetail = msg::GateDetailMissing(name);
                }
            }
            continue;
        }
        const std::uint64_t sz = FileSize(file.targetPath);
        std::string current;
        const bool hashed = Sha256File(file.targetPath, current);
        if (hashed && sz == file.beforeSize && current == file.beforeSha256) {
            summary.states.push_back(TargetState::Before);
            ++summary.beforeCount;
            allAfter = false;
            continue;
        }
        if (hashed && sz == file.size && current == file.sha256) {
            summary.states.push_back(TargetState::After);
            ++summary.afterCount;
            continue;
        }
        allAfter = false;

        bool installedOutput = false;
        bool previousOutput = false;
        bool fileReusedBackup = false;
        if (hasState) {
            for (const ResolvedFile& entry : state.files) {
                if (LowerAscii(entry.target) != LowerAscii(file.target)) continue;
                installedOutput = hashed && sz == entry.size && current == entry.sha256;
                if (installedOutput && BackupMatches(BackupPathFor(file.targetPath), file.beforeSize, file.beforeSha256)) {
                    fileReusedBackup = true;
                } else if (installedOutput && !entry.backupRel.empty()) {
                    std::wstring slot;
                    std::string err;
                    if (ResolveOriginalsRelative(stateRoot, entry.backupRel, slot, err) &&
                        BackupMatches(slot, file.beforeSize, file.beforeSha256)) {
                        fileReusedBackup = true;
                    }
                }
                if (fileReusedBackup) summary.usedManaged = true;
                break;
            }
            if (!installedOutput && state.previous.present) {
                for (const PreviousFile& prev : state.previous.files) {
                    if (LowerAscii(prev.target) == LowerAscii(file.target) && hashed && sz == prev.size && current == prev.sha256) {
                        previousOutput = true;
                        break;
                    }
                }
            }
        }
        if (installedOutput && fileReusedBackup) {
            summary.states.push_back(TargetState::Previous);
            ++summary.previousCount;
            continue;
        }

        const bool isPrev = installedOutput || previousOutput;
        summary.states.push_back(isPrev ? TargetState::Previous : TargetState::Unknown);
        if (isPrev) ++summary.previousCount;
        else ++summary.unknownCount;

        std::wstring localSrc;
        std::uint64_t repairSize = 0;
        if (FindLocalOriginal(plan, file, stateRoot, originalsIndex, localSrc)) {
            summary.localBackupIndices.push_back(i);
            ++summary.localBackupCount;
            if (firstDetail.empty()) {
                firstCode = "E_VERSION_BEFORE_REPAIRABLE";
                firstDetail = isPrev ? msg::GateDetailPrevious(name) : msg::GateDetailRepairable(name);
            }
        } else if (HasRemoteRepair(plan, file, repairSize, cdnMatches)) {
            summary.remoteRepairIndices.push_back(i);
            ++summary.remoteRepairableCount;
            summary.remoteRepairBytes += repairSize;
            if (firstDetail.empty()) {
                firstCode = "E_VERSION_BEFORE_REPAIRABLE";
                firstDetail = msg::GateDetailRepairable(name);
            }
        } else {
            summary.nonRepairableIndices.push_back(i);
            ++summary.nonRepairableCount;
            if (firstUnfixableName.empty()) firstUnfixableName = name;
            if (firstUnfixableDetail.empty()) {
                firstUnfixableCode = "E_VERSION_BEFORE";
                firstUnfixableDetail = isPrev ? msg::GateDetailPrevious(name) : msg::GateDetailForeign(name);
            }
            if (firstDetail.empty()) {
                firstCode = "E_VERSION_BEFORE";
                firstDetail = isPrev ? msg::GateDetailPrevious(name) : msg::GateDetailForeign(name);
            }
        }
    }

    const int fixable = summary.localBackupCount + summary.remoteRepairableCount;
    const int unfixable = summary.nonRepairableCount + summary.unfixableMissingCount;
    if (hasMissing && fixable == 0 && summary.nonRepairableCount == 0) {
        summary.result = GateResult::Missing;
        summary.code = firstUnfixableCode.empty() ? (firstCode.empty() ? "E_TARGET" : firstCode) : firstUnfixableCode;
        summary.detail = firstUnfixableDetail.empty() ? firstDetail : firstUnfixableDetail;
        return summary;
    }

    if (hasMissing || fixable > 0 || unfixable > 0) {
        summary.result = GateResult::NeedsRestore;
        if (unfixable == 0) {
            summary.code = "E_VERSION_BEFORE_REPAIRABLE";
            if (fixable > 1 || summary.localBackupCount > 0) {
                summary.detail = msg::GateDetailBatchRepair(fixable, summary.localBackupCount,
                                                            summary.remoteRepairableCount, summary.remoteRepairBytes);
            } else {
                summary.detail = firstDetail;
            }
        } else {
            summary.code = firstUnfixableCode.empty() ? (firstCode.empty() ? "E_VERSION_BEFORE" : firstCode)
                                                       : firstUnfixableCode;
            if (unfixable > 1 || (unfixable > 0 && fixable > 0)) {
                std::wstring badName = firstUnfixableName;
                if (!summary.nonRepairableIndices.empty()) badName = BaseName(plan.files[summary.nonRepairableIndices.front()].targetPath);
                summary.detail = msg::GateDetailPartialUnfixable(unfixable, fixable, badName);
            } else {
                summary.detail = firstUnfixableDetail.empty() ? firstDetail : firstUnfixableDetail;
            }
        }
        return summary;
    }

    summary.code.clear();
    summary.result = allAfter ? GateResult::AlreadyInstalled : GateResult::Ok;
    return summary;
}

bool CheckAfter(const InstallPlan& plan) {
    for (const ResolvedFile& file : plan.files) {
        std::string hash;
        if (!FileExists(file.targetPath) || FileSize(file.targetPath) != file.size || !Sha256File(file.targetPath, hash) || hash != file.sha256)
            return false;
    }
    return true;
}

bool UnpackAndVerify(const InstallPlan& plan, const std::wstring& zipPath, const std::wstring& stagingDir, std::string& error,
                     std::string* code) {
    error.clear();
    if (code) code->clear();
    std::vector<std::string> allowed;
    allowed.reserve(plan.files.size());
    for (const ResolvedFile& file : plan.files) allowed.push_back(file.source);
    if (!ExtractAllowed(zipPath, allowed, stagingDir, error)) {
        if (code) *code = "E_ZIP_EXTRACT";
        return false;
    }
    for (const ResolvedFile& file : plan.files) {
        const std::wstring path = stagingDir + L"\\" + Widen(file.source);
        const bool delta = plan.deltaArchive && file.hasDelta;
        const std::uint64_t expectedSize = delta ? file.deltaSize : file.size;
        const std::string& expectedHash = delta ? file.deltaSha256 : file.sha256;
        if (FileSize(path) != expectedSize) {
            error = std::string(delta ? "delta size does not match the manifest: " : "payload size does not match the manifest: ") +
                    file.source;
            if (code) *code = delta ? "E_DELTA_SIZE" : "E_PAYLOAD_SIZE";
            return false;
        }
        std::string hash;
        if (!Sha256File(path, hash) || hash != expectedHash) {
            error = std::string(delta ? "delta SHA-256 does not match the manifest: " : "payload SHA-256 does not match the manifest: ") +
                    file.source;
            if (code) *code = delta ? "E_DELTA_HASH" : "E_PAYLOAD_HASH";
            return false;
        }
    }
    return true;
}

bool ApplyInstall(const InstallPlan& plan, const std::wstring& zipPath, const std::wstring& stagingDir, const std::wstring& stateRoot,
                  const std::wstring& backupsRoot, const InstallOptions& options, InstallReport& report, std::wstring& message) {
    report = {};
    report.patchVersion = plan.patchVersion;
    report.resourceRevision = plan.resourceRevision;
    message.clear();
    const RunningProbe running =
        options.gameRunning ? options.gameRunning : RunningProbe([] { return GameProcessesRunning(IsProcessRunning); });
    const PhaseFn phase = options.phase ? options.phase : PhaseFn([](InstallPhase) {});
    auto cancelled = [&] { return options.cancel && options.cancel->load(); };
    auto fail = [&](const char* code, std::wstring text) {
        report.code = code;
        message = std::move(text);
        return false;
    };

    phase(InstallPhase::Checking);
    if (!IsGameDir(plan.gameDir)) return fail("E_GAME_INVALID", L"Папка игры не найдена. Выберите папку с AzurPromiliaJP.exe.");
    std::wstring localMessage;
    if (!CheckGameVersion(plan, ReadGameVersion(plan.gameDir), localMessage)) return fail("E_GAME_VERSION", localMessage);
    if (!CheckGameRevision(plan, localMessage, &report.code)) {
        const std::string revisionCode = report.code;
        return fail(revisionCode.c_str(), localMessage);
    }

    // The tree may already be exactly this patch: a repeated press of «Обновить перевод», or a
    // state folder that was lost while the game kept the installed files. This is not an error and
    // does not need install.json; nothing is written.
    if (CheckAfter(plan)) {
        report.alreadyCurrent = true;
        report.installed = static_cast<int>(plan.files.size());
        message = msg::FromUtf8(msg::kAlreadyInstalled);
        phase(InstallPhase::Done);
        return true;
    }

    InstallState existing;
    bool haveExisting = false;
    if (HasInstallState(stateRoot)) {
        std::string status, readError;
        if (ReadStateFile(InstallStatePath(stateRoot), existing, status, readError, stateRoot) &&
            IsSamePath(existing.gameRoot, plan.gameDir)) {
            haveExisting = true;
        }
    }
    // Installing over a different translation version keeps the one being replaced: its files are
    // copied to originals\prev\<version>\ before the journal and before the first game write.
    std::string snapshotRel, snapshotError;
    const bool snapshotPlanned = haveExisting && !existing.patchVersion.empty() &&
                                 existing.patchVersion != plan.patchVersion &&
                                 SnapshotDirRelative(existing.patchVersion, snapshotRel, snapshotError);

    auto failsRunning = [&](std::wstring& text, std::string& code) {
        if (options.gameRunning) {
            // An injected probe (tests) reports "the game", never a real process on this machine.
            text = msg::FromUtf8(msg::kGameRunning);
            code = "E_GAME_RUNNING";
            return false;
        }
        const bool launcher = IsProcessRunning(kGameLauncherExe);
        text = msg::FromUtf8(launcher ? msg::kLauncherRunning : msg::kGameRunning);
        code = launcher ? "E_LAUNCHER_RUNNING" : "E_GAME_RUNNING";
        return false;
    };

    std::wstring detail;
    bool managed = false;
    std::vector<TargetState> states;
    const GateResult gate = CheckBefore(plan, stateRoot, detail, &report.code, &managed, &states);
    if (gate == GateResult::AlreadyInstalled) {
        report.alreadyCurrent = true;
        report.installed = static_cast<int>(plan.files.size());
        message = msg::FromUtf8(msg::kAlreadyInstalled);
        phase(InstallPhase::Done);
        return true;
    }
    if (gate == GateResult::NeedsRestore) {
        const std::string gateCode = report.code.empty() ? "E_VERSION_BEFORE" : report.code;
        return fail(gateCode.c_str(), detail);
    }
    if (gate == GateResult::Missing) {
        // A missing file on the expected revision is a damaged tree; only a real revision
        // mismatch adds the "update the game" sentence.
        return fail("E_VERSION_BEFORE", RevisionMismatch(plan) ? GateText(Widen(plan.resourceRevision), detail) : detail);
    }
    if (gate != GateResult::Ok) return fail("E_VERSION_BEFORE", GateText(Widen(plan.resourceRevision), detail));
    if (plan.deltaArchive && managed) return fail("E_DELTA_BASE", msg::FromUtf8(msg::kDeltaNeedsFull));
    if (running()) {
        failsRunning(message, report.code);
        return false;
    }
    if (FileSize(zipPath) != plan.zipSize) return fail("E_DOWNLOAD_SIZE", L"Архив перевода повреждён: размер не совпадает с манифестом.");
    {
        std::string zipHash;
        if (!Sha256File(zipPath, zipHash) || zipHash != plan.zipSha256)
            return fail("E_DOWNLOAD_HASH", L"Архив перевода повреждён: SHA-256 не совпадает с манифестом.");
    }
    if (!CheckGameRevision(plan, localMessage, &report.code)) {
        const std::string revisionCode = report.code;
        return fail(revisionCode.c_str(), localMessage);
    }
    if (cancelled()) return fail("", L"Установка отменена.");

    std::uint64_t payloadSum = 0;
    for (const ResolvedFile& file : plan.files) payloadSum += file.size;
    const std::uint64_t snapshotCost = snapshotPlanned ? payloadSum : 0;
    if (!EnoughSpace(plan.gameDir, payloadSum + kHeadroom) ||
        (!IsSamePath(stateRoot, plan.gameDir) && !EnoughSpace(stateRoot, plan.zipSize + payloadSum + snapshotCost + kHeadroom)))
        return fail("E_DISK_SPACE", L"Недостаточно места на диске: нужно " +
                                      std::to_wstring((payloadSum + kHeadroom) >> 20) + L" МиБ для файлов игры и " +
                                      std::to_wstring((plan.zipSize + payloadSum + snapshotCost + kHeadroom) >> 20) +
                                      L" МиБ для состояния.");

    GameLock gameLock;
    std::string lockError;
    if (!gameLock.Acquire(plan.gameDir, lockError)) return fail("E_INSTANCE_BUSY", L"Другая копия BLUEWARD уже устанавливает перевод. Подождите.");

    phase(InstallPhase::Extracting);
    {
        std::string unpackError;
        if (!UnpackAndVerify(plan, zipPath, stagingDir, unpackError, &report.code)) {
            const std::string unpackCode = report.code;
            DeleteTree(stagingDir);
            return fail(unpackCode.c_str(), L"Не удалось распаковать архив: " + Widen(unpackError));
        }
    }
    if (cancelled()) {
        DeleteTree(stagingDir);
        return fail("", L"Установка отменена.");
    }
    if (running()) {
        DeleteTree(stagingDir);
        RemoveFile(zipPath);
        failsRunning(message, report.code);
        return false;
    }
    // The tree may have changed during download. Re-run the managed gate before any backup.
    {
        std::wstring changedDetail;
        bool changedManaged = false;
        std::vector<TargetState> changedStates;
        const GateResult changed = CheckBefore(plan, stateRoot, changedDetail, &report.code, &changedManaged, &changedStates);
        if (changed == GateResult::AlreadyInstalled) {
            DeleteTree(stagingDir);
            RemoveFile(zipPath);
            report.alreadyCurrent = true;
            report.installed = static_cast<int>(plan.files.size());
            message = msg::FromUtf8(msg::kAlreadyInstalled);
            phase(InstallPhase::Done);
            return true;
        }
        if (changed != GateResult::Ok) {
            DeleteTree(stagingDir);
            RemoveFile(zipPath);
            const std::string gateCode = changed == GateResult::NeedsRestore && !report.code.empty()
                                             ? report.code
                                             : "E_VERSION_BEFORE";
            const bool detailOnly = changed == GateResult::NeedsRestore ||
                                    (changed == GateResult::Missing && !RevisionMismatch(plan));
            return fail(gateCode.c_str(), detailOnly ? changedDetail
                                                     : GateText(Widen(plan.resourceRevision), changedDetail));
        }
        states = std::move(changedStates);
        if (plan.deltaArchive && changedManaged) {
            DeleteTree(stagingDir);
            RemoveFile(zipPath);
            return fail("E_DELTA_BASE", msg::FromUtf8(msg::kDeltaNeedsFull));
        }
    }

    phase(InstallPhase::Installing);
    PreviousVersion previous;
    if (haveExisting) previous = existing.previous;
    const std::wstring carriedSnapshot = previous.present ? Widen(previous.version) : std::wstring();
    std::wstring snapshotDir;
    bool snapshotCreated = false;
    if (snapshotPlanned) {
        std::vector<SnapshotItem> items;
        bool complete = true;
        for (const ResolvedFile& file : plan.files) {
            const ResolvedFile* entry = nullptr;
            for (const ResolvedFile& candidate : existing.files)
                if (_stricmp(candidate.target.c_str(), file.target.c_str()) == 0) entry = &candidate;
            if (!entry || entry->size == 0 || !IsSha256Hex(entry->sha256)) {
                complete = false;
                break;
            }
            SnapshotItem item;
            item.source = file.targetPath;
            item.target = file.target;
            item.sha256 = entry->sha256;
            item.size = entry->size;
            item.attributes = entry->attributes;
            items.push_back(std::move(item));
        }
        if (complete && items.size() == existing.files.size() &&
            ResolveSnapshotDir(stateRoot, snapshotRel, snapshotDir, snapshotError)) {
            PreviousVersion built;
            std::wstring failing;
            const SnapshotOutcome outcome =
                WriteSnapshot(stateRoot, existing.patchVersion, existing.resourceRevision, items, built, failing, snapshotError);
            if (outcome == SnapshotOutcome::Ok) {
                previous = std::move(built);
                snapshotCreated = true;
                LogInfo(L"снимок предыдущего перевода создан: " + Widen(existing.patchVersion));
            } else if (outcome == SnapshotOutcome::Mismatch) {
                LogWarn(L"снимок предыдущего перевода не создан, файл не совпадает: " + failing);
            } else {
                return fail("E_PREVIOUS_CREATE",
                            L"Не удалось сохранить текущую версию перевода: " + Widen(snapshotError) + L". Файлы не изменены.");
            }
        } else {
            LogWarn(L"снимок предыдущего перевода не создан: дерево не совпадает с install.json");
        }
    }
    SnapshotGuard snapshotGuard(snapshotCreated ? snapshotDir : std::wstring());
    InstallState state;
    state.gameRoot = plan.gameDir;
    state.patchVersion = plan.patchVersion;
    state.gameVersion = plan.gameVersion;
    state.resourceRevision = plan.resourceRevision;
    state.manifestSha256 = plan.manifestSha256;
    state.installedAt = IsoTimestamp();
    state.files = plan.files;
    state.previous = previous;
    for (std::size_t i = 0; i < state.files.size(); ++i) {
        ResolvedFile& file = state.files[i];
        file.skipped = i < states.size() && states[i] == TargetState::After;
        std::wstring slot;
        std::string slotError;
        if (file.skipped) {
            // The file is already this patch's output. Keep the existing vanilla original when it
            // is there; never copy the patched file into a backup slot as if it were the original.
            if (!OriginalsPath(stateRoot, plan.resourceRevision, file.target, slot, slotError) ||
                !BackupMatches(slot, file.beforeSize, file.beforeSha256)) {
                file.backupPath.clear();
                file.backupRel.clear();
                continue;
            }
            file.backupPath = slot;
            file.backupRel.clear();
            if (!OriginalsRelative(plan.resourceRevision, file.target, file.backupRel, slotError))
                return fail("E_MANIFEST_TARGET", L"Недопустимое имя файла для резервной копии: " + BaseName(file.targetPath) + L".");
            file.backupReused = true;
            continue;
        }
        if (!OriginalsPath(stateRoot, plan.resourceRevision, file.target, slot, slotError) ||
            !OriginalsRelative(plan.resourceRevision, file.target, file.backupRel, slotError))
            return fail("E_MANIFEST_TARGET", L"Недопустимое имя файла для резервной копии: " + BaseName(file.targetPath) + L".");
        file.backupPath = slot;
    }

    const std::wstring journalDir = JournalName(backupsRoot);
    if (!MakeDirs(journalDir)) return fail("E_STATE_WRITE", L"Не удалось создать папку журнала установки.");
    std::string writeError;
    if (!WriteJournal(journalDir, state, "backing_up", writeError)) {
        DeleteTree(journalDir);
        return fail("E_STATE_WRITE", L"Не удалось записать журнал установки: " + Widen(writeError));
    }
    report.journalDir = journalDir;

    std::vector<std::wstring> createdBackups;
    std::vector<std::string> createdTargets;
    auto discardCreated = [&] {
        RemoveCreatedBackups(stateRoot, createdBackups, createdTargets);
        createdBackups.clear();
        createdTargets.clear();
    };
    for (ResolvedFile& file : state.files) {
        if (file.skipped) continue;
        if (FileExists(file.backupPath)) {
            if (!BackupMatches(file.backupPath, file.beforeSize, file.beforeSha256)) {
                bool complete = false;
                std::vector<std::wstring> failed;
                Rollback(state, stateRoot, journalDir, complete, failed);
                discardCreated();
                return fail("E_BACKUP_CONFLICT", L"Резервная копия " + BaseName(file.backupPath) + L" не совпадает с оригиналом. Удалите её и повторите.");
            }
            file.backupReused = true;
        } else {
            bool created = false;
            std::string backupError;
            if (!BackupOnce(file.targetPath, file.backupPath, created, backupError)) {
                bool complete = false;
                std::vector<std::wstring> failed;
                Rollback(state, stateRoot, journalDir, complete, failed);
                discardCreated();
                return fail("E_BACKUP_CREATE", L"Не удалось сохранить резервную копию " + BaseName(file.targetPath) + L": " + Widen(backupError));
            }
            if (created) {
                createdBackups.push_back(file.backupPath);
                createdTargets.push_back(file.target);
            }
            if (!BackupMatches(file.backupPath, file.beforeSize, file.beforeSha256)) {
                bool complete = false;
                std::vector<std::wstring> failed;
                Rollback(state, stateRoot, journalDir, complete, failed);
                discardCreated();
                return fail("E_BACKUP_CREATE", L"Резервная копия " + BaseName(file.backupPath) + L" не прошла проверку.");
            }
        }
        OriginalEntry original;
        original.target = file.target;
        original.stored = file.backupRel;
        original.beforeSha256 = file.beforeSha256;
        original.beforeSize = file.beforeSize;
        original.revision = plan.resourceRevision;
        original.patchVersion = plan.patchVersion;
        original.storedAt = IsoTimestamp();
        original.origin = file.backupReused ? "adopted" : "install";
        std::string indexError;
        if (!UpsertOriginal(stateRoot, original, indexError)) LogWarn(L"не удалось записать index.json: " + Widen(indexError));
        WriteJournal(journalDir, state, "backing_up", writeError);
    }
    WriteJournal(journalDir, state, "applying", writeError);

    std::wstring failure;
    std::string failureCode = "E_APPLY_COPY";
    for (std::size_t i = 0; i < state.files.size(); ++i) {
        ResolvedFile& file = state.files[i];
        if (file.skipped) continue;
        if (running()) {
            failsRunning(message, report.code);
            failure = message;
            failureCode = report.code;
            break;
        }
        if (options.failCommit && options.failCommit(static_cast<int>(i))) {
            failure = L"Не удалось заменить " + BaseName(file.targetPath) + L".";
            break;
        }
        std::string replaceError;
        std::string replaceCode;
        const std::wstring staged = stagingDir + L"\\" + Widen(file.source);
        const bool replaced = plan.deltaArchive && file.hasDelta
                                  ? ReplaceWithPatched(file.targetPath, staged, file, replaceError, replaceCode)
                                  : ReplaceWithNew(file.targetPath, staged, file.sha256, file.attributes, replaceError);
        if (!replaced) {
            if (!replaceCode.empty()) failureCode = replaceCode;
            failure = L"Не удалось заменить " + BaseName(file.targetPath) + L": " + Widen(replaceError);
            break;
        }
        file.committed = true;
        WriteJournal(journalDir, state, "applying", writeError);
    }
    if (failure.empty()) {
        // Final identity check after every replacement.
        for (const ResolvedFile& file : state.files) {
            std::string hash;
            if (!FileExists(file.targetPath) || FileSize(file.targetPath) != file.size || !Sha256File(file.targetPath, hash) ||
                hash != file.sha256) {
                failure = L"Файл не прошёл проверку после замены: " + BaseName(file.targetPath) + L".";
                break;
            }
        }
    }
    if (!failure.empty()) {
        phase(InstallPhase::Installing);
        bool complete = false;
        std::vector<std::wstring> failed;
        Rollback(state, stateRoot, journalDir, complete, failed);
        report.journalDir = journalDir;
        if (!complete) {
            WriteJournal(journalDir, state, "rollback_failed", writeError);
            return fail("E_ROLLBACK_INCOMPLETE",
                        L"Откат выполнен не полностью. Не восстановлены: " + JoinErrors(failed) + L". Журнал: " + journalDir);
        }
        discardCreated();
        return fail(failureCode.c_str(), failure + L" Все изменённые файлы возвращены к оригиналу.");
    }

    if (!WriteState(InstallStatePath(stateRoot), state, writeError)) {
        bool complete = false;
        std::vector<std::wstring> failed;
        Rollback(state, stateRoot, journalDir, complete, failed);
        if (complete) discardCreated();
        return fail("E_STATE_WRITE", L"Не удалось записать состояние установки: " + Widen(writeError));
    }
    WriteJournal(journalDir, state, "committed", writeError);
    DeleteTree(journalDir);
    DeleteTree(stagingDir);
    RemoveFile(zipPath);
    snapshotGuard.Keep();
    {
        std::vector<std::wstring> keep;
        if (state.previous.present) keep.push_back(Widen(state.previous.version));
        if (!carriedSnapshot.empty() && (keep.empty() || _wcsicmp(keep[0].c_str(), carriedSnapshot.c_str()) != 0))
            keep.push_back(carriedSnapshot);
        PruneSnapshots(stateRoot, keep);
    }
    report.installed = static_cast<int>(state.files.size());
    message = msg::Installed(Widen(plan.patchVersion), Widen(state.installedAt));
    LogInfo(L"перевод установлен: " + Widen(plan.patchVersion) + L", файлов: " + std::to_wstring(report.installed));
    phase(InstallPhase::Done);
    return true;
}

bool RepairFile(const InstallPlan& plan, const ResolvedFile& file, const std::wstring& stateRoot,
                const std::wstring& backupsRoot, HttpClient& http, const ProgressFn& progress,
                std::atomic<bool>& cancel, std::wstring& message, std::string* code,
                const RunningProbe& gameRunning) {
    (void)backupsRoot;  // repairs never touch the journal; the state folder keeps the original
    message.clear();
    if (code) code->clear();
    const std::wstring name = BaseName(file.targetPath.empty() ? Widen(file.target) : file.targetPath);
    const std::vector<RepairEntry> candidates = RepairCandidates(plan, file);
    if (candidates.empty()) {
        if (code) *code = "E_REPAIR_NONE";
        message = msg::RepairNone(name);
        return false;
    }
    const RunningProbe running =
        gameRunning ? gameRunning : RunningProbe([] { return GameProcessesRunning(IsProcessRunning); });
    auto refuseRunning = [&] {
        if (code) *code = gameRunning ? "E_GAME_RUNNING" : RunningFailureCode();
        message = gameRunning ? msg::FromUtf8(msg::kGameRunning) : RunningFailureMessage();
        return false;
    };
    if (running()) return refuseRunning();

    std::wstring part;
    bool usedCdn = false;
    std::string lastCode;
    std::wstring lastMessage;
    for (const RepairEntry& entry : candidates) {
        if (cancel.load()) {
            if (code) code->clear();
            message = msg::RepairCancelled();
            return false;
        }
        std::string urlWhy;
        if (!RepairUrlAllowedForFile(plan, file, entry.url, urlWhy)) {
            lastCode = "E_REPAIR_URL";
            lastMessage = msg::RepairUrl(name);
            continue;
        }
        const std::wstring candidatePart = UniqueRepairTemp(stateRoot, "repair-" + file.source);
        std::string downloadCode;
        std::wstring downloadMessage;
        if (DownloadRepair(entry, candidatePart, name, http, progress, cancel, downloadMessage, downloadCode)) {
            part = candidatePart;
            std::string cdnWhy;
            usedCdn = IsAllowedCdnRepairUrl(entry.url, cdnWhy);
            break;
        }
        RemoveFile(candidatePart);
        if (downloadCode.empty()) {
            if (code) code->clear();
            message = downloadMessage;
            return false;
        }
        lastCode = downloadCode;
        lastMessage = downloadMessage;
    }
    if (part.empty()) {
        if (code) *code = lastCode.empty() ? "E_REPAIR_NONE" : lastCode;
        message = lastMessage.empty() ? msg::RepairNone(name) : lastMessage;
        return false;
    }
    if (cancel.load()) {
        RemoveFile(part);
        if (code) code->clear();
        message = msg::RepairCancelled();
        return false;
    }
    if (running()) {
        RemoveFile(part);
        return refuseRunning();
    }
    if (usedCdn && !CdnRevisionMatches(plan)) {
        RemoveFile(part);
        if (code) *code = "E_VERSION_REVISION";
        message = msg::RevisionUpdate(Widen(plan.resourceRevision));
        return false;
    }

    std::wstring slot;
    std::string relative, pathError;
    if (!OriginalsPath(stateRoot, plan.resourceRevision, file.target, slot, pathError) ||
        !OriginalsRelative(plan.resourceRevision, file.target, relative, pathError)) {
        RemoveFile(part);
        if (code) *code = "E_REPAIR_WRITE";
        message = msg::RepairWrite(name);
        return false;
    }
    GameLock gameLock;
    std::string lockError;
    if (!gameLock.Acquire(plan.gameDir, lockError)) {
        RemoveFile(part);
        if (code) *code = "E_INSTANCE_BUSY";
        message = L"Другая копия BLUEWARD уже работает с файлами игры. Подождите.";
        return false;
    }
    if (running()) {
        RemoveFile(part);
        return refuseRunning();
    }
    const bool hadValidSlot = BackupMatches(slot, file.beforeSize, file.beforeSha256);
    // The backup is the verified downloaded original, never the unknown bytes that were on disk.
    if (!CopyFileAtomic(part, slot, pathError)) {
        RemoveFile(part);
        if (!hadValidSlot) RemoveFile(slot);
        if (code) *code = "E_REPAIR_WRITE";
        message = msg::RepairWrite(name) + L" " + Widen(pathError);
        return false;
    }
    if (!BackupMatches(slot, file.beforeSize, file.beforeSha256)) {
        RemoveFile(part);
        if (!hadValidSlot) RemoveFile(slot);
        if (code) *code = "E_REPAIR_HASH";
        message = msg::RepairHash(name);
        return false;
    }
    OriginalEntry original;
    original.target = file.target;
    original.stored = relative;
    original.beforeSha256 = file.beforeSha256;
    original.beforeSize = file.beforeSize;
    original.revision = plan.resourceRevision;
    original.patchVersion = plan.patchVersion;
    original.storedAt = IsoTimestamp();
    original.origin = "repair";
    std::string indexError;
    if (!UpsertOriginal(stateRoot, original, indexError)) {
        RemoveFile(part);
        if (!hadValidSlot) RemoveFile(slot);
        if (code) *code = "E_REPAIR_WRITE";
        message = msg::RepairWrite(name) + L" " + Widen(indexError);
        return false;
    }

    std::string replaceError;
    const bool replaced = ReplaceWithNew(file.targetPath, part, file.beforeSha256, file.attributes, replaceError);
    RemoveFile(part);
    if (!replaced) {
        if (!hadValidSlot) {
            RemoveFile(slot);
            std::string removeError;
            RemoveOriginals(stateRoot, {file.target}, removeError);
        }
        if (code) *code = "E_REPAIR_WRITE";
        message = msg::RepairWrite(name) + L" " + Widen(replaceError);
        return false;
    }
    if (code) code->clear();
    message = msg::Repaired(name);
    LogInfo(L"оригинал восстановлен из манифеста: " + name + (usedCdn ? L" (CDN)" : L""));
    return true;
}

bool RepairBatch(const InstallPlan& plan, const GateSummary& summary, const std::wstring& stateRoot,
                 const std::wstring& backupsRoot, HttpClient& http, const BatchRepairProgressFn& progress,
                 std::atomic<bool>& cancel, BatchRepairReport& report, std::wstring& message, std::string* code,
                 const RunningProbe& gameRunning) {
    report = {};
    message.clear();
    if (code) code->clear();
    const RunningProbe running =
        gameRunning ? gameRunning : RunningProbe([] { return GameProcessesRunning(IsProcessRunning); });
    auto refuseRunning = [&] {
        if (code) *code = gameRunning ? "E_GAME_RUNNING" : RunningFailureCode();
        message = gameRunning ? msg::FromUtf8(msg::kGameRunning) : RunningFailureMessage();
        return false;
    };
    if (running()) return refuseRunning();

    const int totalFixable = static_cast<int>(summary.localBackupIndices.size() + summary.remoteRepairIndices.size());
    report.unfixable = summary.nonRepairableCount + summary.unfixableMissingCount;
    if (totalFixable == 0) {
        if (report.unfixable > 0) {
            if (code) *code = summary.code.empty() ? "E_VERSION_BEFORE" : summary.code;
            message = summary.detail;
            return false;
        }
        message = L"Файлы игры не требуют восстановления.";
        return true;
    }

    std::vector<OriginalEntry> originalsIndex;
    ReadOriginalsIndex(stateRoot, originalsIndex);
    int step = 0;

    for (std::size_t idx : summary.localBackupIndices) {
        if (cancel.load()) {
            if (code) *code = "E_CANCELLED";
            message = msg::RepairCancelled();
            return false;
        }
        if (running()) return refuseRunning();
        if (idx >= plan.files.size()) continue;
        const ResolvedFile& file = plan.files[idx];
        const std::wstring name = BaseName(file.targetPath.empty() ? Widen(file.target) : file.targetPath);
        ++step;
        if (progress && !progress(step, totalFixable, name, true, "verifying", 0, file.beforeSize)) {
            if (code) *code = "E_CANCELLED";
            message = msg::RepairCancelled();
            return false;
        }
        if (BackupMatches(file.targetPath, file.beforeSize, file.beforeSha256)) {
            ++report.skipped;
            continue;
        }
        std::wstring localSrc;
        if (!FindLocalOriginal(plan, file, stateRoot, originalsIndex, localSrc)) {
            // Backup disappeared or mismatched; fallback to remote if available
            std::uint64_t repairSize = 0;
            if (!HasRemoteRepair(plan, file, repairSize, CdnRevisionMatches(plan))) {
                if (code) *code = "E_REPAIR_NONE";
                message = msg::RepairNone(name);
                return false;
            }
            std::string subCode;
            const ProgressFn subProg = [&](const char* ph, std::uint64_t done, std::uint64_t tot) {
                return !progress || progress(step, totalFixable, name, false, ph, done, tot);
            };
            if (!RepairFile(plan, file, stateRoot, backupsRoot, http, subProg, cancel, message, &subCode, gameRunning)) {
                if (code) *code = subCode;
                return false;
            }
            ++report.remoteRepaired;
            continue;
        }

        std::wstring slot;
        std::string relative, pathError;
        if (!OriginalsPath(stateRoot, plan.resourceRevision, file.target, slot, pathError) ||
            !OriginalsRelative(plan.resourceRevision, file.target, relative, pathError)) {
            if (code) *code = "E_REPAIR_WRITE";
            message = msg::RepairWrite(name);
            return false;
        }
        if (!IsSamePath(localSrc, slot)) {
            if (!CopyFileAtomic(localSrc, slot, pathError) || !BackupMatches(slot, file.beforeSize, file.beforeSha256)) {
                RemoveFile(slot);
                if (code) *code = "E_REPAIR_WRITE";
                message = msg::RepairWrite(name) + L" " + Widen(pathError);
                return false;
            }
            OriginalEntry original;
            original.target = file.target;
            original.stored = relative;
            original.beforeSha256 = file.beforeSha256;
            original.beforeSize = file.beforeSize;
            original.revision = plan.resourceRevision;
            original.patchVersion = plan.patchVersion;
            original.storedAt = IsoTimestamp();
            original.origin = "local-reuse";
            std::string indexErr;
            UpsertOriginal(stateRoot, original, indexErr);
        }

        const std::wstring tmpStage = UniqueRepairTemp(stateRoot, "repair-local-" + file.source);
        std::string copyErr, replaceErr;
        if (!CopyFileAtomic(slot, tmpStage, copyErr) ||
            !ReplaceWithNew(file.targetPath, tmpStage, file.beforeSha256, file.attributes, replaceErr)) {
            RemoveFile(tmpStage);
            if (code) *code = "E_REPAIR_WRITE";
            message = msg::RepairWrite(name) + L" " + Widen(replaceErr.empty() ? copyErr : replaceErr);
            return false;
        }
        RemoveFile(tmpStage);
        ++report.localRestored;
        LogInfo(L"оригинал восстановлен из локальной копии: " + name);
    }

    std::uint64_t remoteDoneBase = 0;
    const std::uint64_t totalRemote = summary.remoteRepairBytes;
    for (std::size_t idx : summary.remoteRepairIndices) {
        if (cancel.load()) {
            if (code) *code = "E_CANCELLED";
            message = msg::RepairCancelled();
            return false;
        }
        if (running()) return refuseRunning();
        if (idx >= plan.files.size()) continue;
        const ResolvedFile& file = plan.files[idx];
        const std::wstring name = BaseName(file.targetPath.empty() ? Widen(file.target) : file.targetPath);
        ++step;
        if (BackupMatches(file.targetPath, file.beforeSize, file.beforeSha256)) {
            ++report.skipped;
            remoteDoneBase += file.beforeSize;
            continue;
        }
        std::string subCode;
        const ProgressFn subProg = [&](const char* ph, std::uint64_t done, std::uint64_t tot) {
            if (!progress) return true;
            if (totalRemote > 0) {
                if (std::strcmp(ph, "verifying") == 0) {
                    return progress(step, totalFixable, name, false, ph,
                                    (std::min)(remoteDoneBase + file.beforeSize, totalRemote), totalRemote);
                }
                return progress(step, totalFixable, name, false, ph,
                                (std::min)(remoteDoneBase + done, totalRemote), totalRemote);
            }
            return progress(step, totalFixable, name, false, ph, done, tot);
        };
        if (!RepairFile(plan, file, stateRoot, backupsRoot, http, subProg, cancel, message, &subCode, gameRunning)) {
            if (code) *code = subCode;
            return false;
        }
        remoteDoneBase += file.beforeSize;
        ++report.remoteRepaired;
    }

    if (report.unfixable > 0) {
        if (code) *code = "E_VERSION_BEFORE";
        std::wstring badName;
        if (!summary.nonRepairableIndices.empty() && summary.nonRepairableIndices.front() < plan.files.size()) {
            badName = BaseName(plan.files[summary.nonRepairableIndices.front()].targetPath);
        } else if (!summary.unfixableMissingIndices.empty() && summary.unfixableMissingIndices.front() < plan.files.size()) {
            badName = BaseName(plan.files[summary.unfixableMissingIndices.front()].targetPath);
        }
        message = msg::GateDetailPartialUnfixable(report.unfixable, report.localRestored + report.remoteRepaired, badName);
        return false;
    }

    if (code) code->clear();
    message = msg::BatchRepaired(report.localRestored + report.remoteRepaired, report.localRestored, report.remoteRepaired);
    return true;
}

bool RestoreInstall(const std::wstring& gameDir, const std::wstring& stateRoot, const std::wstring& backupsRoot, const RunningProbe& gameRunning,
                    std::wstring& message, std::string* code) {
    message.clear();
    if (code) code->clear();
    if (gameRunning && gameRunning()) {
        if (code) *code = "E_GAME_RUNNING";
        message = msg::FromUtf8(msg::kGameRunning);
        return false;
    }
    const std::wstring path = InstallStatePath(stateRoot);
    if (!FileExists(path)) {
        if (code) *code = "E_RESTORE_NONE";
        message = msg::FromUtf8(msg::kRestoreNone);
        return true;
    }
    InstallState state;
    std::string status, readError;
    if (!ReadStateFile(path, state, status, readError, stateRoot)) {
        if (code) *code = "E_STATE_READ";
        message = L"Состояние установки повреждено: " + Widen(readError);
        return false;
    }
    if (!IsSamePath(state.gameRoot, gameDir)) {
        if (code) *code = "E_RESTORE_GAME_MISMATCH";
        message = L"Сохранённое состояние относится к другой папке игры: " + state.gameRoot;
        return false;
    }
    std::vector<ResolvedFile> failed;
    std::vector<std::wstring> errors;
    bool backupFailure = false;
    for (ResolvedFile& file : state.files) {
        const std::wstring recorded = file.targetPath;
        std::wstring target;
        std::string targetWhy;
        if (!SafeJoin(gameDir, file.target, target) || !IsAllowedPatchTarget(file.target, targetWhy)) {
            failed.push_back(file);
            errors.push_back(L"недопустимый путь в состоянии: " + Widen(file.target));
            if (code) *code = "E_RESTORE_TARGET";
            continue;
        }
        file.targetPath = target;
        std::string hash;
        if (FileExists(target) && Sha256File(target, hash) && hash == file.beforeSha256) continue;
        if (!FileExists(target) && !DirExists(ParentDir(target))) {
            failed.push_back(file);
            errors.push_back(L"папка файла удалена: " + BaseName(target));
            if (code) *code = "E_RESTORE_TARGET";
            continue;
        }
        std::wstring slot;
        std::string slotError;
        const bool haveSlot = !file.backupRel.empty() && ResolveOriginalsRelative(stateRoot, file.backupRel, slot, slotError);
        const std::wstring sibling = BackupPathFor(target);
        std::wstring legacy = BackupPathFor(recorded);
        if (!UnderDir(gameDir, legacy) || IsSamePath(legacy, sibling)) legacy.clear();
        const bool slotPresent = haveSlot && FileExists(slot);
        const bool siblingPresent = FileExists(sibling) || (!legacy.empty() && FileExists(legacy));
        bool restored = false;
        std::string copyError;
        std::wstring copyFailure;
        auto failedCopy = [&] {
            if (copyFailure.empty())
                copyFailure = L"не удалось вернуть " + BaseName(target) + L": " +
                              (copyError.empty() ? std::wstring(L"проверка не прошла") : Widen(copyError));
        };
        if (haveSlot && BackupMatches(slot, file.beforeSize, file.beforeSha256)) {
            if (CopyFileAtomic(slot, target, copyError) && Sha256File(target, hash) && hash == file.beforeSha256) restored = true;
            else failedCopy();
        } else {
            std::wstring source;
            if (BackupMatches(sibling, file.beforeSize, file.beforeSha256)) source = sibling;
            else if (!legacy.empty() && BackupMatches(legacy, file.beforeSize, file.beforeSha256)) source = legacy;
            if (!source.empty()) {
                if (haveSlot && MakeDirs(ParentDir(slot)) && CopyFileAtomic(source, slot, copyError) &&
                    BackupMatches(slot, file.beforeSize, file.beforeSha256)) {
                    OriginalEntry healed;
                    healed.target = file.target;
                    healed.stored = file.backupRel;
                    healed.beforeSha256 = file.beforeSha256;
                    healed.beforeSize = file.beforeSize;
                    healed.revision = state.resourceRevision;
                    healed.patchVersion = state.patchVersion;
                    healed.storedAt = IsoTimestamp();
                    healed.origin = "migrated-sibling";
                    std::string indexError;
                    if (!UpsertOriginal(stateRoot, healed, indexError)) LogWarn(L"не удалось записать index.json: " + Widen(indexError));
                    source = slot;
                }
                copyError.clear();
                if (CopyFileAtomic(source, target, copyError) && Sha256File(target, hash) && hash == file.beforeSha256) restored = true;
                else failedCopy();
            }
        }
        if (!restored) {
            failed.push_back(file);
            if (!copyFailure.empty()) {
                errors.push_back(copyFailure);
                if (code) *code = "E_RESTORE_TARGET";
                backupFailure = true;
                continue;
            }
            const bool patched = FileExists(target) && Sha256File(target, hash) && hash == file.sha256;
            if (patched && !slotPresent && !siblingPresent) {
                errors.push_back(L"оригинал утерян, файлы игры нужно скачать заново: " + BaseName(target));
                if (code) *code = "E_RESTORE_NO_ORIGINAL";
            } else {
                errors.push_back(L"резервная копия не найдена или повреждена: " + BaseName(target));
                if (code) *code = "E_RESTORE_BACKUP";
                backupFailure = true;
            }
            continue;
        }
        if (file.attributes != INVALID_FILE_ATTRIBUTES) SetFileAttributesW(target.c_str(), file.attributes);
    }
    if (!failed.empty()) {
        InstallState partial = state;
        partial.files = failed;
        std::string writeError;
        WriteState(path, partial, writeError);
        if (code) *code = backupFailure ? "E_RESTORE_PARTIAL" : "E_RESTORE_NO_ORIGINAL";
        message = msg::FromUtf8(msg::kRestorePartial) + L"\n" + JoinErrors(errors);
        return false;
    }
    RemoveFile(path);
    if (code) code->clear();
    message = msg::FromUtf8(msg::kRestored);
    LogInfo(L"оригинал возвращён, патч: " + Widen(state.patchVersion));
    (void)backupsRoot;
    return true;
}

bool PreviousAvailable(const std::wstring& gameDir, const std::wstring& stateRoot, std::string* version) {
    if (version) version->clear();
    if (!HasInstallState(stateRoot)) return false;
    InstallState state;
    std::string status, error;
    if (!ReadStateFile(InstallStatePath(stateRoot), state, status, error, stateRoot)) return false;
    if (!IsSamePath(state.gameRoot, gameDir)) return false;
    if (!state.previous.present || state.previous.version.empty() || state.previous.version == state.patchVersion) return false;
    if (state.previous.revision != state.resourceRevision) return false;
    if (!SameTargetSet(state.files, state.previous.files)) return false;
    std::wstring dir;
    if (!ResolveSnapshotDir(stateRoot, state.previous.snapshotRel, dir, error)) return false;
    for (const PreviousFile& file : state.previous.files) {
        std::wstring path;
        if (!SnapshotFileFor(stateRoot, state.previous.snapshotRel, file.target, path)) return false;
        if (!FileExists(path) || FileSize(path) != file.size) return false;
    }
    if (version) *version = state.previous.version;
    return true;
}

bool RestorePreviousVersion(const std::wstring& gameDir, const std::wstring& stateRoot, const std::wstring& backupsRoot,
                            const InstallOptions& options, std::wstring& message, std::string* code) {
    message.clear();
    if (code) code->clear();
    const RunningProbe running =
        options.gameRunning ? options.gameRunning : RunningProbe([] { return GameProcessesRunning(IsProcessRunning); });
    auto fail = [&](const char* text, std::wstring detail) {
        if (code) *code = text;
        message = std::move(detail);
        return false;
    };

    if (running()) return fail("E_GAME_RUNNING", msg::FromUtf8(msg::kGameRunning));
    if (!IsGameDir(gameDir)) return fail("E_GAME_INVALID", msg::FromUtf8(msg::kGameInvalid));
    const std::wstring path = InstallStatePath(stateRoot);
    if (!FileExists(path)) return fail("E_PREVIOUS_NONE", msg::FromUtf8(msg::kPreviousNone));

    InstallState state;
    std::string status, readError;
    if (!ReadStateFile(path, state, status, readError, stateRoot))
        return fail("E_STATE_READ", L"Состояние установки повреждено: " + Widen(readError));
    if (!IsSamePath(state.gameRoot, gameDir))
        return fail("E_PREVIOUS_GAME", L"Сохранённое состояние относится к другой папке игры: " + state.gameRoot);
    const PreviousVersion target = state.previous;
    if (!target.present || target.version.empty()) return fail("E_PREVIOUS_NONE", msg::FromUtf8(msg::kPreviousNone));
    if (target.version == state.patchVersion || target.revision != state.resourceRevision || !SameTargetSet(state.files, target.files))
        return fail("E_PREVIOUS_TARGET", msg::FromUtf8(msg::kPreviousUnusable));

    std::wstring snapshotRoot;
    std::string pathError;
    if (!ResolveSnapshotDir(stateRoot, target.snapshotRel, snapshotRoot, pathError))
        return fail("E_PREVIOUS_TARGET", msg::FromUtf8(msg::kPreviousUnusable));

    struct Swap {
        ResolvedFile current;  // the installed identity, and the rollback target
        PreviousFile previous;
        std::wstring targetPath, snapshotPath;
    };
    std::vector<Swap> swaps;
    for (const ResolvedFile& file : state.files) {
        const PreviousFile* match = FindPreviousFile(target.files, file.target);
        if (!match) return fail("E_PREVIOUS_TARGET", msg::FromUtf8(msg::kPreviousUnusable));
        std::wstring targetPath;
        std::string why;
        if (!SafeJoin(gameDir, file.target, targetPath) || !IsAllowedPatchTarget(file.target, why))
            return fail("E_PREVIOUS_TARGET", L"Недопустимый путь в состоянии: " + Widen(file.target));
        std::wstring snapshotPath;
        if (!SnapshotFileFor(stateRoot, target.snapshotRel, match->target, snapshotPath))
            return fail("E_PREVIOUS_SNAPSHOT", msg::PreviousSnapshotBroken(BaseName(targetPath)));
        Swap swap;
        swap.current = file;
        swap.current.targetPath = targetPath;
        swap.previous = *match;
        swap.targetPath = targetPath;
        swap.snapshotPath = snapshotPath;
        swaps.push_back(std::move(swap));
    }

    // Every snapshot file is verified by size and SHA-256 before the first write.
    for (const Swap& swap : swaps) {
        std::string hash;
        if (!FileExists(swap.snapshotPath) || FileSize(swap.snapshotPath) != swap.previous.size ||
            !Sha256File(swap.snapshotPath, hash) || hash != swap.previous.sha256)
            return fail("E_PREVIOUS_SNAPSHOT", msg::PreviousSnapshotBroken(BaseName(swap.targetPath)));
    }
    // The tree must still be exactly what install.json recorded, or the two versions would mix and
    // restore-to-vanilla could no longer describe the result.
    for (const Swap& swap : swaps) {
        std::string hash;
        if (!FileExists(swap.targetPath) || FileSize(swap.targetPath) != swap.current.size ||
            !Sha256File(swap.targetPath, hash) || hash != swap.current.sha256)
            return fail("E_PREVIOUS_TARGET", msg::PreviousTargetChanged(BaseName(swap.targetPath)));
    }

    std::uint64_t payloadSum = 0;
    for (const Swap& swap : swaps) payloadSum += swap.current.size;
    if (!IsSamePath(stateRoot, gameDir) && !EnoughSpace(stateRoot, payloadSum + kHeadroom))
        return fail("E_DISK_SPACE", L"Недостаточно места на диске для снимка текущей версии.");

    GameLock gameLock;
    std::string lockError;
    if (!gameLock.Acquire(gameDir, lockError))
        return fail("E_INSTANCE_BUSY", L"Другая копия BLUEWARD уже работает с файлами игры. Подождите.");

    // The version being left is snapshotted first: it is both the undo source and the new
    // `previous` once the swap commits.
    PreviousVersion undo;
    undo.version = state.patchVersion;
    undo.revision = state.resourceRevision;
    std::vector<SnapshotItem> undoSources;
    for (const Swap& swap : swaps) {
        SnapshotItem item;
        item.source = swap.targetPath;
        item.target = swap.current.target;
        item.sha256 = swap.current.sha256;
        item.size = swap.current.size;
        item.attributes = swap.current.attributes;
        undoSources.push_back(std::move(item));
    }
    std::wstring failing;
    std::string snapshotError;
    const SnapshotOutcome outcome =
        WriteSnapshot(stateRoot, state.patchVersion, state.resourceRevision, undoSources, undo, failing, snapshotError);
    if (outcome == SnapshotOutcome::Mismatch) return fail("E_PREVIOUS_TARGET", msg::PreviousTargetChanged(failing));
    if (outcome != SnapshotOutcome::Ok)
        return fail("E_PREVIOUS_CREATE", L"Не удалось сохранить текущую версию перевода: " + Widen(snapshotError) + L". Файлы не изменены.");
    std::wstring undoDir;
    if (!ResolveSnapshotDir(stateRoot, undo.snapshotRel, undoDir, pathError))
        return fail("E_PREVIOUS_CREATE", msg::FromUtf8(msg::kPreviousUnusable));
    SnapshotGuard guard(undoDir);

    InstallState journal;
    journal.gameRoot = gameDir;
    journal.patchVersion = target.version;
    journal.gameVersion = state.gameVersion;
    journal.resourceRevision = target.revision;
    for (const Swap& swap : swaps) {
        ResolvedFile entry = swap.current;
        entry.targetPath = swap.targetPath;
        // Rollback returns to the version being left, so its identity is the journal's `before_*`,
        // and its snapshot, not a vanilla original, is the `backup`.
        entry.beforeSha256 = swap.current.sha256;
        entry.beforeSize = swap.current.size;
        entry.sha256 = swap.previous.sha256;
        entry.size = swap.previous.size;
        entry.backupRel.clear();
        entry.backupIndexed = false;
        entry.committed = false;
        if (!SnapshotFileFor(stateRoot, undo.snapshotRel, entry.target, entry.backupPath))
            return fail("E_PREVIOUS_CREATE", L"Недопустимое имя файла для резервной копии: " + BaseName(swap.targetPath) + L".");
        journal.files.push_back(std::move(entry));
    }

    const std::wstring journalDir = JournalName(backupsRoot);
    if (!MakeDirs(journalDir)) return fail("E_STATE_WRITE", L"Не удалось создать папку журнала установки.");
    std::string writeError;
    if (!WriteJournal(journalDir, journal, "backing_up", writeError)) {
        DeleteTree(journalDir);
        return fail("E_STATE_WRITE", L"Не удалось записать журнал установки: " + Widen(writeError));
    }
    WriteJournal(journalDir, journal, "applying", writeError);

    std::wstring failure;
    std::string failureCode = "E_PREVIOUS_WRITE";
    for (std::size_t i = 0; i < swaps.size(); ++i) {
        if (running()) {
            failure = msg::FromUtf8(msg::kGameRunning);
            failureCode = "E_GAME_RUNNING";
            break;
        }
        if (options.failCommit && options.failCommit(static_cast<int>(i))) {
            failure = msg::PreviousWriteFailed(BaseName(swaps[i].targetPath));
            break;
        }
        std::string replaceError;
        if (!ReplaceWithNew(swaps[i].targetPath, swaps[i].snapshotPath, swaps[i].previous.sha256, swaps[i].previous.attributes, replaceError)) {
            failure = L"Не удалось вернуть " + BaseName(swaps[i].targetPath) + L": " + Widen(replaceError) + L".";
            break;
        }
        journal.files[i].committed = true;
        WriteJournal(journalDir, journal, "applying", writeError);
    }
    if (failure.empty()) {
        for (const Swap& swap : swaps) {
            std::string hash;
            if (!FileExists(swap.targetPath) || FileSize(swap.targetPath) != swap.previous.size ||
                !Sha256File(swap.targetPath, hash) || hash != swap.previous.sha256) {
                failure = L"Файл не прошёл проверку после замены: " + BaseName(swap.targetPath) + L".";
                break;
            }
        }
    }
    if (!failure.empty()) {
        bool complete = false;
        std::vector<std::wstring> failed;
        Rollback(journal, stateRoot, journalDir, complete, failed);
        if (!complete) {
            guard.Keep();
            WriteJournal(journalDir, journal, "rollback_failed", writeError);
            return fail("E_ROLLBACK_INCOMPLETE",
                        L"Откат выполнен не полностью. Не восстановлены: " + JoinErrors(failed) + L". Журнал: " + journalDir);
        }
        return fail(failureCode.c_str(), failure + L" Все изменённые файлы возвращены к текущей версии.");
    }

    InstallState next;
    next.gameRoot = gameDir;
    next.patchVersion = target.version;
    next.gameVersion = state.gameVersion;
    next.resourceRevision = target.revision;
    next.installedAt = IsoTimestamp();
    for (const Swap& swap : swaps) {
        ResolvedFile file = swap.current;
        file.targetPath = swap.targetPath;
        file.sha256 = swap.previous.sha256;
        file.size = swap.previous.size;
        const DWORD attributes = GetFileAttributesW(swap.targetPath.c_str());
        file.attributes = attributes == INVALID_FILE_ATTRIBUTES ? swap.previous.attributes : attributes;
        file.committed = false;
        next.files.push_back(std::move(file));
    }
    next.previous.present = true;
    next.previous.version = state.patchVersion;
    next.previous.revision = state.resourceRevision;
    next.previous.snapshotRel = undo.snapshotRel;
    for (const Swap& swap : swaps) {
        PreviousFile file;
        file.target = swap.current.target;
        file.sha256 = swap.current.sha256;
        file.size = swap.current.size;
        file.attributes = swap.current.attributes;
        next.previous.files.push_back(std::move(file));
    }
    if (!WriteState(path, next, writeError)) {
        bool complete = false;
        std::vector<std::wstring> failed;
        Rollback(journal, stateRoot, journalDir, complete, failed);
        if (!complete) {
            guard.Keep();
            WriteJournal(journalDir, journal, "rollback_failed", writeError);
            return fail("E_ROLLBACK_INCOMPLETE",
                        L"Откат выполнен не полностью. Не восстановлены: " + JoinErrors(failed) + L". Журнал: " + journalDir);
        }
        return fail("E_STATE_WRITE", L"Не удалось записать состояние установки: " + Widen(writeError));
    }
    guard.Keep();
    WriteJournal(journalDir, journal, "committed", writeError);
    DeleteTree(journalDir);
    if (_wcsicmp(snapshotRoot.c_str(), undoDir.c_str()) != 0) DeleteTree(snapshotRoot);
    PruneSnapshots(stateRoot, {Widen(next.previous.version)});
    LogInfo(L"перевод возвращён к версии " + Widen(next.patchVersion));
    if (code) code->clear();
    message = msg::PreviousRestored(Widen(next.patchVersion));
    return true;
}

bool FindUnfinishedJournal(const std::wstring& gameDir, const std::wstring& stateRoot, const std::wstring& backupsRoot,
                           std::wstring& journalDir) {
    journalDir.clear();
    int checked = 0;
    for (const std::wstring& dir : JournalDirs(backupsRoot)) {
        if (++checked > 20) break;
        InstallState state;
        std::string status, error;
        if (!ReadStateFile(dir + L"\\journal.json", state, status, error, stateRoot)) continue;
        if (!IsSamePath(state.gameRoot, gameDir)) continue;
        if (status == "backing_up" || status == "applying" || status == "rollback_failed") {
            journalDir = dir;
            return true;
        }
    }
    return false;
}

int MigrateOriginals(const std::wstring& gameDir, const std::wstring& stateRoot) {
    if (!HasInstallState(stateRoot)) return 0;
    InstallState state;
    std::string status, error;
    if (!ReadStateFile(InstallStatePath(stateRoot), state, status, error, stateRoot) || !IsSamePath(state.gameRoot, gameDir)) return 0;
    std::vector<OriginalEntry> index;
    ReadOriginalsIndex(stateRoot, index);
    auto indexed = [&](const std::string& target) {
        const std::string lower = LowerAscii(target);
        return std::any_of(index.begin(), index.end(),
                           [&](const OriginalEntry& entry) { return LowerAscii(entry.target) == lower; });
    };
    int migrated = 0;
    for (const ResolvedFile& file : state.files) {
        std::wstring slot;
        std::string why;
        if (!OriginalsPath(stateRoot, state.resourceRevision, file.target, slot, why)) {
            LogWarn(L"резервная копия не перенесена: " + Widen(why));
            continue;
        }
        if (FileExists(slot)) {
            if (!indexed(file.target) && BackupMatches(slot, file.beforeSize, file.beforeSha256)) {
                OriginalEntry adopted;
                adopted.target = file.target;
                adopted.stored = file.backupRel;
                adopted.beforeSha256 = file.beforeSha256;
                adopted.beforeSize = file.beforeSize;
                adopted.revision = state.resourceRevision;
                adopted.patchVersion = state.patchVersion;
                adopted.storedAt = IsoTimestamp();
                adopted.origin = "adopted";
                std::string indexError;
                if (!UpsertOriginal(stateRoot, adopted, indexError)) LogWarn(L"не удалось записать index.json: " + Widen(indexError));
            }
            continue;
        }
        std::wstring target;
        if (!SafeJoin(gameDir, file.target, target)) continue;
        const std::wstring canonical = BackupPathFor(target);
        std::wstring recorded = BackupPathFor(file.targetPath);
        if (!UnderDir(gameDir, recorded) || IsSamePath(recorded, canonical)) recorded.clear();
        std::wstring source;
        if (BackupMatches(canonical, file.beforeSize, file.beforeSha256)) source = canonical;
        else if (!recorded.empty() && BackupMatches(recorded, file.beforeSize, file.beforeSha256)) source = recorded;
        if (source.empty()) continue;
        std::string copyError;
        if (!MakeDirs(ParentDir(slot)) || !CopyFileAtomic(source, slot, copyError) ||
            !BackupMatches(slot, file.beforeSize, file.beforeSha256)) {
            LogWarn(L"не удалось перенести резервную копию " + BaseName(target) + L": " + Widen(copyError));
            RemoveFile(slot);
            continue;
        }
        OriginalEntry entry;
        entry.target = file.target;
        entry.stored = file.backupRel;
        entry.beforeSha256 = file.beforeSha256;
        entry.beforeSize = file.beforeSize;
        entry.revision = state.resourceRevision;
        entry.patchVersion = state.patchVersion;
        entry.storedAt = IsoTimestamp();
        entry.origin = "migrated-sibling";
        if (!UpsertOriginal(stateRoot, entry, copyError)) {
            LogWarn(L"не удалось записать index.json: " + Widen(copyError));
            RemoveFile(slot);
            continue;
        }
        LogInfo(L"резервная копия перенесена в состояние: " + BaseName(target));
        ++migrated;
    }
    return migrated;
}

bool RecoverJournal(const std::wstring& gameDir, const std::wstring& stateRoot, const std::wstring& backupsRoot,
                    const RunningProbe& gameRunning, std::wstring& message, std::string* code) {
    message.clear();
    if (code) code->clear();
    if (gameRunning && gameRunning()) {
        if (code) *code = "E_GAME_RUNNING";
        message = msg::FromUtf8(msg::kGameRunning);
        return false;
    }
    std::wstring dir;
    if (!FindUnfinishedJournal(gameDir, stateRoot, backupsRoot, dir)) {
        if (code) *code = "E_RESTORE_NONE";
        message = msg::FromUtf8(msg::kRestoreNone);
        return true;
    }
    InstallState state;
    std::string status, error;
    if (!ReadStateFile(dir + L"\\journal.json", state, status, error, stateRoot)) {
        if (code) *code = "E_STATE_READ";
        message = L"Журнал установки повреждён: " + Widen(error);
        return false;
    }
    bool complete = false;
    std::vector<std::wstring> failed;
    Rollback(state, stateRoot, dir, complete, failed);
    if (!complete) {
        if (code) *code = "E_ROLLBACK_INCOMPLETE";
        message = L"Завершить откат не удалось: " + JoinErrors(failed) + L". Журнал: " + dir;
        return false;
    }
    if (code) code->clear();
    message = msg::FromUtf8(msg::kRolledBack);
    return true;
}

LocalGate EvaluateLocalState(const std::wstring& gameDir, const std::wstring& stateRoot) {
    LocalGate gate;
    if (!IsGameDir(gameDir)) {
        gate.state = LocalState::NoGame;
        gate.code = "E_GAME_INVALID";
        gate.detail = L"Игра не найдена";
        return gate;
    }
    InstallState state;
    std::string status, error;
    if (HasInstallState(stateRoot) && ReadStateFile(InstallStatePath(stateRoot), state, status, error, stateRoot) &&
        IsSamePath(state.gameRoot, gameDir)) {
        gate.state = LocalState::Installed;
        gate.canInstall = true;
        gate.detail = L"перевод " + Widen(state.patchVersion) + L" установлен";
        return gate;
    }
    const RevisionInfo revision = DetectLocalRevision(gameDir);
    if (!revision.valid || revision.revision.empty()) {
        gate.state = LocalState::NeedsGameUpdate;
        gate.code = "E_VERSION_REVISION";
        gate.detail = L"ревизия ресурсов не найдена";
        return gate;
    }
    gate.state = LocalState::Ready;
    gate.canInstall = true;
    return gate;
}

}  // namespace blueward
