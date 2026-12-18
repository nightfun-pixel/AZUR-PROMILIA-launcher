#pragma once
// Azur Promilia JP locations: the game folder, the .res root, the local resource revision and the
// two game processes the launcher must not run over.

#include <functional>
#include <map>
#include <string>
#include <vector>

namespace blueward {

inline constexpr const wchar_t* kGameExe = L"AzurPromiliaJP.exe";
inline constexpr const wchar_t* kGameLauncherExe = L"AZUPRO_JP_Gamelauncher.exe";
inline constexpr const wchar_t* kDataDir = L"AzurPromiliaJP_Data";
inline constexpr const wchar_t* kResDir = L"StreamingAssets\\.res";
inline constexpr const wchar_t* kDeltaResDir = L".res";

// Requires AzurPromiliaJP.exe (a file) and AzurPromiliaJP_Data\StreamingAssets\.res (a folder).
// The delta folder AzurPromiliaJP_Data\.res is optional.
bool IsGameDir(const std::wstring& dir);

// Absolute, backslashes, no trailing separator, no \\?\ prefix. Accepts the game folder, its
// parent when the child AZUPRO_JP is the game, or AzurPromiliaJP.exe itself. Empty when unusable.
std::wstring NormalizeGameDir(const std::wstring& chosen);

// The .res root: <game>\AzurPromiliaJP_Data\StreamingAssets\.res
std::wstring ResRoot(const std::wstring& gameDir);
// The game's own version from <game>\manifest.json (`version`), empty when unreadable.
std::wstring ReadGameVersion(const std::wstring& gameDir);

enum class RevisionSource { None, Builtin, Delta };

// The highest local resource revision and where it came from. Both trees are scanned, every
// package in them: the `.version` markers of StreamingAssets\.res\<pkg> and the
// 0release_<pkg>_<rev>.bytes manifests of \<root>\<pkg> and \<root>\<pkg>\ManifestFiles. A package
// may hold several manifests (the game keeps the superseded one for a while) and a package may
// exist in one tree only; the highest valid revision wins regardless of which package carries it.
// Each candidate must agree with its file name and with the YooAsset header inside the `.bytes`;
// the `.hash` sibling is checked when present and tolerated when missing. A candidate that fails
// is skipped unless the revision its name claims could outrank the winner, in which case the whole
// result is invalid rather than silently falling back to an older revision.
struct RevisionInfo {
    std::wstring revision;
    RevisionSource source = RevisionSource::None;
    std::vector<std::wstring> packages;
    std::map<std::wstring, std::wstring> packageRevisions;
    // True when the delta tree carries at least one manifest: the client has downloaded resources.
    // A builtin-only tree means the game has never finished that download, which is not the same
    // as "no patch for this revision".
    bool resourcesDownloaded = false;
    bool valid = false;
};

RevisionInfo DetectLocalRevision(const std::wstring& gameDir);

// Package revisions parsed from <res>\<package>\0release_<package>_<revision>.version.
// Key: package name, value: revision digits.
bool ReadResVersions(const std::wstring& resRoot, std::map<std::wstring, std::wstring>& versions);
// DetectLocalRevision(...).revision, or empty when unknown/malformed.
std::wstring LocalResourceRevision(const std::wstring& gameDir);

// A case-insensitive search of the process list by executable name.
bool IsProcessRunning(const std::wstring& exeName);
bool GameProcessesRunning(const std::function<bool(const std::wstring&)>& probe);

// Places worth probing on this machine: <exeDir>\.., every drive's YostarGames/AZUPRO_JP,
// Program Files\YostarGames. The caller appends the usual AZUPRO_JP child.
std::vector<std::wstring> CommonGameRoots(const std::wstring& exeDir);
std::wstring AutoDetectGameDir(const std::vector<std::wstring>& roots);

}  // namespace blueward
