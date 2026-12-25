#pragma once
// The patch installer: plan, gate, backup, journal, atomic commit, rollback and restore.
// SPEC §5–§7 are normative. Every original is stored outside the game tree in
// <state>\originals\<revision>\<basename>.apbak with an index.json; the durable state is
// %LOCALAPPDATA%\BLUEWARD\install.json (schema 2); the crash journal is under backups\<timestamp>\.

#include <windows.h>

#include <atomic>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "core/baseline_state.h"
#include "core/download.h"
#include "core/manifest.h"

namespace blueward {

struct ResolvedFile {
    std::string source, target;
    std::wstring targetPath;  // resolved absolute path (exact or fallback)
    std::wstring exactPath;   // canonical exact path named by the manifest
    std::wstring backupPath;  // state-folder slot, or the legacy sibling during recovery
    std::string backupRel;    // <revision>\<basename>.apbak, as stored in install.json and the journal
    std::string resolvedVia;  // exact, fallback-a, fallback-b, missing
    std::string beforeSha256, sha256;
    std::uint64_t beforeSize = 0, size = 0;
    bool hasDelta = false;      // the manifest carries a zstd patch for this file
    std::string deltaSha256;    // identity of the extracted frame
    std::uint64_t deltaSize = 0;
    bool missing = false;
    bool backupReused = false;
    // Journal only: the rollback source is a vanilla original listed in originals\index.json. A
    // previous-version restore journals the snapshot of the version being left instead, which must
    // never be removed from that index.
    bool backupIndexed = true;
    DWORD attributes = FILE_ATTRIBUTE_NORMAL;
    bool committed = false;
    // Gate B found this patch's exact output on disk before the transaction started: the file is
    // left untouched, no backup is made for it, and a rollback must not try to restore it.
    bool skipped = false;
};

// One payload of the translation that was on disk when the current one was installed.
struct PreviousFile {
    std::string target;  // game-relative target, as in files[].target
    std::string sha256;  // identity the snapshot must match after a restore
    std::uint64_t size = 0;
    DWORD attributes = FILE_ATTRIBUTE_NORMAL;
};

// The previous translation version: <state>\originals\prev\<version>\<basename>, recorded in
// install.json as `previous`. A snapshot is never a vanilla original and is never duplicated.
struct PreviousVersion {
    bool present = false;  // the state file carries a complete, well-formed block
    std::string version, revision;
    std::string snapshotRel;  // prev\<version>, relative to the originals root
    std::vector<PreviousFile> files;
};

struct InstallPlan {
    std::string patchVersion, gameVersion, resourceRevision, manifestSha256;
    std::uint64_t zipSize = 0;
    std::string zipSha256;
    std::string archiveUrl;  // the archive the UI downloads: delta when offered, else the full one
    int schema = 0;          // the manifest schema this plan was built from
    bool deltaArchive = false;
    bool hasFallback = false;
    std::string fallbackUrl, fallbackSha256;
    std::uint64_t fallbackSize = 0;
    std::wstring gameDir, resRoot;
    std::vector<ResolvedFile> files;
    std::vector<RepairEntry> repair;     // patch.repair, copied from the manifest
    // Schema-2 official JP CDN repair entries for delta BundleFiles targets, derived from the
    // target's validated basename only when the installed revision matches. Preferred over
    // `repair`; a failed CDN attempt falls back to the existing GitHub repair entry.
    std::vector<RepairEntry> cdnRepair;
    std::string errorCode;
};

// The repair entry for `source`, or nullptr. Exact by payload source, as the manifest requires.
const RepairEntry* FindRepair(const InstallPlan& plan, std::string_view source);

struct InstallState {
    int schema = 1;
    std::wstring gameRoot;
    std::string patchVersion, gameVersion, resourceRevision, manifestSha256, installedAt;
    std::vector<ResolvedFile> files;
    PreviousVersion previous;
};

enum class InstallPhase { Checking, Downloading, Verifying, Extracting, Installing, Done };
using PhaseFn = std::function<void(InstallPhase)>;
using RunningProbe = std::function<bool()>;

struct InstallOptions {
    RunningProbe gameRunning;
    PhaseFn phase;
    ProgressFn progress;
    std::atomic<bool>* cancel = nullptr;
    // Test hook, null in production: returning true for index `i` simulates a commit failure before
    // that entry is replaced. The normal rollback path then has to restore everything.
    std::function<bool(int)> failCommit;
};

struct InstallReport {
    std::string patchVersion, resourceRevision, code;
    std::wstring journalDir;
    int installed = 0;
    bool alreadyCurrent = false;
};

// Resolves every target: exact path first, then the unique basename fallback under Res root A and
// B. Missing files are carried to Gate B; ambiguity/reparse/search limits fail with a code.
bool BuildPlan(const Manifest& manifest, const std::wstring& gameDir, InstallPlan& plan, std::string& error);

// Switches a schema-2 plan to `patch.fallback`, the full archive. Used when the disk holds a
// previous translation's output, which is not the base a delta was built against. A schema-1 plan
// is already full and is left unchanged; a schema-2 plan without a fallback fails with
// E_MANIFEST_SCHEMA.
bool SelectFullPatch(InstallPlan& plan, std::string& error);

// Gate A: local revision must be known and equal plan.resourceRevision. Unknown skips the gate.
bool CheckGameRevision(const InstallPlan& plan, std::wstring& message, std::string* code = nullptr);
// FR-15: when both are known, patch.game_version must equal the local client version.
bool CheckGameVersion(const InstallPlan& plan, const std::wstring& localVersion, std::wstring& message);
enum class GateResult { Ok, Missing, AlreadyInstalled, NeedsRestore };

// Gate B's per-target classification. Before must be written; After already carries this patch's
// output and is skipped; Previous matches a translation recorded in install.json and needs the
// vanilla file back; Unknown matches neither identity and is never overwritten.
enum class TargetState { Before, After, Previous, Unknown };

struct GateSummary {
    GateResult result = GateResult::Ok;
    std::string code;
    std::wstring detail;
    bool usedManaged = false;
    int total = 0;
    int beforeCount = 0;
    int afterCount = 0;
    int previousCount = 0;
    int unknownCount = 0;
    int missingCount = 0;
    int unfixableMissingCount = 0;
    int localBackupCount = 0;
    int remoteRepairableCount = 0;
    int nonRepairableCount = 0;
    std::uint64_t remoteRepairBytes = 0;
    std::vector<TargetState> states;
    std::vector<std::size_t> localBackupIndices;
    std::vector<std::size_t> remoteRepairIndices;
    std::vector<std::size_t> nonRepairableIndices;
    std::vector<std::size_t> unfixableMissingIndices;
};

struct BatchRepairReport {
    int localRestored = 0;
    int remoteRepaired = 0;
    int skipped = 0;
    int unfixable = 0;
};

using BatchRepairProgressFn = std::function<bool(int fileIndex, int totalFiles, const std::wstring& basename,
                                                 bool fromLocal, const char* phase, std::uint64_t doneBytes,
                                                 std::uint64_t totalBytes)>;

// Gate B: size then SHA-256 for every target in manifest order, with the managed re-install rule.
// `states`, when given, receives one classification per plan file. AlreadyInstalled means every
// target is this patch's output; NeedsRestore means `detail` is the complete user-facing sentence
// naming the file and the restore action.
GateResult CheckBefore(const InstallPlan& plan, const std::wstring& stateRoot, std::wstring& detail, std::string* code = nullptr,
                       bool* usedManaged = nullptr, std::vector<TargetState>* states = nullptr);
GateSummary CheckBeforeDetailed(const InstallPlan& plan, const std::wstring& stateRoot);
bool CheckAfter(const InstallPlan& plan);

bool UnpackAndVerify(const InstallPlan& plan, const std::wstring& zipPath, const std::wstring& stagingDir, std::string& error,
                     std::string* code = nullptr);

bool ApplyInstall(const InstallPlan& plan, const std::wstring& zipPath, const std::wstring& stagingDir, const std::wstring& stateRoot,
                  const std::wstring& backupsRoot, const InstallOptions& options, InstallReport& report, std::wstring& message);

// Repair one Unknown or missing target from the preferred repair source: the official JP CDN for
// schema-2 delta BundleFiles matching the installed revision, then the manifest's existing
// GitHub repair entry as fallback. Download pristine bytes, verify size and SHA-256 against the
// before identity, keep the verified file as the original (.apbak plus index.json), then replace
// the target through the same `.blueward-new` path as an install. The unknown bytes are never
// copied into the backup. Codes: E_REPAIR_NONE, E_REPAIR_URL, E_REPAIR_DOWNLOAD, E_REPAIR_SIZE,
// E_REPAIR_HASH, E_REPAIR_WRITE, E_GAME_RUNNING, E_LAUNCHER_RUNNING.
bool RepairFile(const InstallPlan& plan, const ResolvedFile& file, const std::wstring& stateRoot,
                const std::wstring& backupsRoot, HttpClient& http, const ProgressFn& progress,
                std::atomic<bool>& cancel, std::wstring& message, std::string* code = nullptr,
                const RunningProbe& gameRunning = {});
bool RepairBatch(const InstallPlan& plan, const GateSummary& summary, const std::wstring& stateRoot,
                 const std::wstring& backupsRoot, HttpClient& http, const BatchRepairProgressFn& progress,
                 std::atomic<bool>& cancel, BatchRepairReport& report, std::wstring& message, std::string* code = nullptr,
                 const RunningProbe& gameRunning = {});

bool RestoreInstall(const std::wstring& gameDir, const std::wstring& stateRoot, const std::wstring& backupsRoot, const RunningProbe& gameRunning,
                    std::wstring& message, std::string* code = nullptr);
// Informational success with code E_RESTORE_NONE when nothing is installed.

// Swaps the five to sixteen targets back to the translation recorded as `previous`: every snapshot
// file is verified by size and SHA-256 before the first write, the version being left is copied to
// its own snapshot first, and the operation uses the same journal, `.blueward-new`, ReplaceFileW and
// rollback path as an install. The vanilla originals stay untouched; the version being left becomes
// the new `previous`, so the action can be undone.
bool RestorePreviousVersion(const std::wstring& gameDir, const std::wstring& stateRoot, const std::wstring& backupsRoot,
                            const InstallOptions& options, std::wstring& message, std::string* code = nullptr);

// True when install.json holds a previous version whose target list matches the installed one, whose
// revision matches, and whose snapshot files are present with the recorded sizes. Size only: the
// transaction re-hashes every file before the first write.
bool PreviousAvailable(const std::wstring& gameDir, const std::wstring& stateRoot, std::string* version = nullptr);

// Copies legacy sibling `<target>.apbak` files into the state folder and records them in
// index.json. Read-only with respect to the game; the sibling is never deleted. Idempotent;
// returns the number of originals copied.
int MigrateOriginals(const std::wstring& gameDir, const std::wstring& stateRoot);

bool InstalledVersion(const std::wstring& stateRoot, std::string& version, std::wstring* installedAt = nullptr,
                      std::string* revision = nullptr);
bool HasInstallState(const std::wstring& stateRoot);

bool FindUnfinishedJournal(const std::wstring& gameDir, const std::wstring& stateRoot, const std::wstring& backupsRoot,
                           std::wstring& journalDir);
bool RecoverJournal(const std::wstring& gameDir, const std::wstring& stateRoot, const std::wstring& backupsRoot,
                    const RunningProbe& gameRunning, std::wstring& message, std::string* code = nullptr);

std::wstring InstallStatePath(const std::wstring& stateRoot);
std::wstring JournalDir(const std::wstring& backupsRoot);  // unique backups\<timestamp>

// The offline idle gate: NoGame, Installed (valid install.json for this GR), NeedsGameUpdate (the
// local revision is unknown or malformed), or Ready. Target identities come only from the fetched
// manifest; this gate never carries a compiled path or hash.
LocalGate EvaluateLocalState(const std::wstring& gameDir, const std::wstring& stateRoot);

}  // namespace blueward
