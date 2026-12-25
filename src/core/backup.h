#pragma once
// Originals live outside the game tree: <state>\originals\<revision>\<basename>.apbak, described by
// <state>\originals\index.json. The legacy sibling `<target>.apbak` is no longer written; it is only
// read by the first-run migration and as a restore fallback.
// The previous translation versions live beside them: <state>\originals\prev\<version>\<basename>,
// one folder per patch version that was replaced. They are not vanilla originals and carry no
// `.apbak` suffix, so the two sets can never be confused.

#include <cstdint>
#include <string>
#include <vector>

namespace blueward {

inline constexpr const wchar_t* kBackupSuffix = L".apbak";
inline constexpr int kOriginalsIndexSchema = 1;

// The legacy sibling path, kept for migration and restore fallback only.
std::wstring BackupPathFor(const std::wstring& target);
std::wstring OriginalsRoot(const std::wstring& stateRoot);
std::wstring OriginalsIndexPath(const std::wstring& stateRoot);
// `<state>\originals\prev`, the parent of every per-version snapshot.
std::wstring PreviousRoot(const std::wstring& stateRoot);

// The target's file name, validated as a single Windows-safe name.
bool BackupBasename(const std::string& target, std::string& out, std::string& error);
// `prev\<version>`: the version is one Windows-safe folder name of at most 64 characters, not
// `.` or `..`. The snapshot file is that folder plus the target's basename, with no `.apbak`
// suffix.
bool SnapshotDirRelative(const std::string& version, std::string& out, std::string& error);
// Resolve a stored snapshot folder below `originals\`; `..`, a drive letter, a forward slash and a
// wrong segment count are refused.
bool ResolveSnapshotDir(const std::wstring& stateRoot, const std::string& relative, std::wstring& out, std::string& error);

// `<revision>\<basename>.apbak`, the relative form stored in install.json and the journal.
// The revision must be 1..12 digits and the basename must be a single Windows-safe name.
bool OriginalsRelative(const std::string& revision, const std::string& target, std::string& out, std::string& error);
// The absolute slot below the state root. Anything that would escape `originals\` is refused.
bool OriginalsPath(const std::wstring& stateRoot, const std::string& revision, const std::string& target, std::wstring& out,
                   std::string& error);
// Resolves a stored relative path; `..`, an absolute path, a drive letter, a forward slash and a
// third path segment are refused.
bool ResolveOriginalsRelative(const std::wstring& stateRoot, const std::string& relative, std::wstring& out, std::string& error);

struct OriginalEntry {
    std::string target, stored, beforeSha256, revision, patchVersion, storedAt, origin;
    std::uint64_t beforeSize = 0;
};

struct OriginalsCacheStats {
    std::size_t fileCount = 0;
    std::size_t revisionCount = 0;
    std::uint64_t totalBytes = 0;
};

// A missing or damaged index reads as an empty list; the files themselves stay authoritative.
void ReadOriginalsIndex(const std::wstring& stateRoot, std::vector<OriginalEntry>& entries);
// Replaces the entry with the same (revision, target) (case-insensitive) or appends it, then writes
// atomically so originals from multiple revisions coexist cleanly in schema 1.
bool UpsertOriginal(const std::wstring& stateRoot, const OriginalEntry& entry, std::string& error);
// Removes the entries of the given targets (optionally restricted to `revision`); a missing index
// is not an error.
bool RemoveOriginals(const std::wstring& stateRoot, const std::vector<std::string>& targets, std::string& error,
                     std::string_view revision = {});

// Smart cache maintenance: keeps `keepCurrentRev` plus up to `maxRevisions - 1` most recent
// previous revision folders, dropping the oldest non-current revision folders when count >
// `maxRevisions` or total bytes > `maxTotalBytes`. Never touches `originals\prev\`.
bool PruneOriginalsCache(const std::wstring& stateRoot, const std::string& keepCurrentRev,
                         std::size_t maxRevisions = 2, std::uint64_t maxTotalBytes = 2ull << 30);
OriginalsCacheStats GetOriginalsCacheStats(const std::wstring& stateRoot);
// Deletes cached numeric revision folders except `excludeActiveRev` (never deletes the active
// installed translation's originals or `originals\prev\`) and updates `index.json`.
bool ClearOriginalsCache(const std::wstring& stateRoot, const std::wstring& excludeActiveRev, std::string& error);

// Copies target -> backup when the backup does not exist yet. `created` is false when an existing
// backup was kept. An existing backup is never overwritten.
bool BackupOnce(const std::wstring& target, const std::wstring& backup, bool& created, std::string& error);

// Atomic backup -> target copy (sibling temporary + MoveFileEx). Keeps the backup file.
bool RestoreOne(const std::wstring& backup, const std::wstring& target, std::string& error);

}  // namespace blueward
