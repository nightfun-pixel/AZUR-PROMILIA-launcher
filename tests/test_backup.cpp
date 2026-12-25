#include "check.h"
#include "helpers.h"

#include <string>
#include <vector>

#include "core/backup.h"
#include "core/fileio.h"

void RunBackupTests() {
    {
        const std::wstring target = testutil::Path(L"backup-one\\target.bin");
        const std::wstring backup = testutil::Path(L"backup-one\\target.bin.apbak");
        CHECK(testutil::Write(target, "original bytes"));
        std::string error;
        bool created = false;
        CHECK(blueward::BackupOnce(target, backup, created, error));
        CHECK(created);
        CHECK(testutil::Read(backup) == "original bytes");
        bool createdAgain = true;
        CHECK(blueward::BackupOnce(target, backup, createdAgain, error));
        CHECK(!createdAgain);
        CHECK(testutil::Read(backup) == "original bytes");
        // The second call must not adopt a changed target.
        CHECK(testutil::Write(target, "changed bytes"));
        bool third = true;
        CHECK(blueward::BackupOnce(target, backup, third, error));
        CHECK(!third);
        CHECK(testutil::Read(backup) == "original bytes");
    }
    {
        const std::wstring target = testutil::Path(L"restore-one\\target.bin");
        const std::wstring backup = testutil::Path(L"restore-one\\target.bin.apbak");
        CHECK(testutil::Write(target, "patched"));
        CHECK(testutil::Write(backup, "original"));
        std::string error;
        CHECK(blueward::RestoreOne(backup, target, error));
        CHECK(testutil::Read(target) == "original");
        CHECK(testutil::Exists(backup));
    }
    {
        const std::wstring target = testutil::Path(L"restore-readonly\\target.bin");
        const std::wstring backup = testutil::Path(L"restore-readonly\\target.bin.apbak");
        CHECK(testutil::Write(target, "original"));
        CHECK(SetFileAttributesW(target.c_str(), FILE_ATTRIBUTE_READONLY) != FALSE);
        std::string error;
        CHECK(!blueward::RestoreOne(backup, target, error));  // backup missing: must fail, not throw
        CHECK(!error.empty());
        CHECK(SetFileAttributesW(target.c_str(), FILE_ATTRIBUTE_NORMAL) != FALSE);
        CHECK(testutil::Write(backup, "original"));
        CHECK(testutil::Write(target, "patched"));
        CHECK(SetFileAttributesW(target.c_str(), FILE_ATTRIBUTE_READONLY) != FALSE);
        error.clear();
        CHECK_MSG(blueward::RestoreOne(backup, target, error), error);
        CHECK(testutil::Read(target) == "original");
        const DWORD attributes = GetFileAttributesW(target.c_str());
        CHECK(attributes != INVALID_FILE_ATTRIBUTES);
        CHECK((attributes & FILE_ATTRIBUTE_READONLY) != 0);
        SetFileAttributesW(target.c_str(), FILE_ATTRIBUTE_NORMAL);
    }
    {
        const std::wstring target = testutil::Path(L"backup-missing\\nope.bin");
        const std::wstring backup = blueward::BackupPathFor(target);
        CHECK(backup == target + L".apbak");
        std::string error;
        bool created = false;
        CHECK(!blueward::BackupOnce(target, backup, created, error));
        CHECK(!error.empty());
    }
    {
        // Originals live at <state>\originals\<revision>\<basename>.apbak, never in the game tree.
        const std::wstring state = testutil::Path(L"originals-path");
        std::wstring slot;
        std::string error;
        CHECK(blueward::OriginalsPath(state, "3283940", "AzurPromiliaJP_Data/.res/raw_base_package/BundleFiles/heq.r", slot, error));
        CHECK(slot == state + L"\\originals\\3283940\\heq.r.apbak");
        std::string relative;
        CHECK(blueward::OriginalsRelative("3283940", "AzurPromiliaJP_Data/.res/x/y.r", relative, error));
        CHECK(relative == "3283940\\y.r.apbak");
        CHECK(!blueward::OriginalsPath(state, "../x", "AzurPromiliaJP_Data/.res/y.r", slot, error));
        CHECK(!blueward::OriginalsPath(state, "3283940", "AzurPromiliaJP_Data/.res/..", slot, error));
        CHECK(!blueward::OriginalsPath(state, "3283940", "AzurPromiliaJP_Data/.res/a:b", slot, error));
        CHECK(!blueward::OriginalsRelative("", "AzurPromiliaJP_Data/.res/y.r", relative, error));
        CHECK(!blueward::ResolveOriginalsRelative(state, "..\\..\\evil.apbak", slot, error));
        CHECK(!blueward::ResolveOriginalsRelative(state, "3283940\\..\\evil.apbak", slot, error));
        CHECK(!blueward::ResolveOriginalsRelative(state, "C:\\evil.apbak", slot, error));
        CHECK(!blueward::ResolveOriginalsRelative(state, "3283940/evil.apbak", slot, error));
        CHECK(!blueward::ResolveOriginalsRelative(state, "3283940\\evil", slot, error));
        CHECK(!blueward::ResolveOriginalsRelative(state, "x\\3283940\\y.r.apbak", slot, error));
        CHECK(blueward::ResolveOriginalsRelative(state, "3283940\\y.r.apbak", slot, error));
        CHECK(slot == state + L"\\originals\\3283940\\y.r.apbak");
    }
    {
        // Previous-version snapshots: prev\<version>\<basename>, separate from the vanilla set.
        const std::wstring state = testutil::Path(L"previous-path");
        std::wstring path;
        std::string error;
        std::string relative;
        CHECK(blueward::SnapshotDirRelative("2026.11.27-1", relative, error));
        CHECK(relative == "prev\\2026.11.27-1");
        CHECK(blueward::ResolveSnapshotDir(state, relative, path, error));
        CHECK(path == state + L"\\originals\\prev\\2026.11.27-1");
        CHECK(blueward::PreviousRoot(state) == state + L"\\originals\\prev");

        CHECK(!blueward::SnapshotDirRelative("..", relative, error));
        CHECK(!blueward::SnapshotDirRelative("2026/11", relative, error));
        CHECK(!blueward::SnapshotDirRelative("2026.11.27-1.", relative, error));
        CHECK(!blueward::SnapshotDirRelative(std::string(65, '1'), relative, error));
        CHECK(!blueward::SnapshotDirRelative("", relative, error));
        CHECK(!blueward::ResolveSnapshotDir(state, "..\\..\\evil", path, error));
        CHECK(!blueward::ResolveSnapshotDir(state, "3283940\\2026.11.27-1", path, error));
        CHECK(!blueward::ResolveSnapshotDir(state, "prev\\..\\evil", path, error));
        CHECK(!blueward::ResolveSnapshotDir(state, "prev", path, error));
        CHECK(!blueward::ResolveSnapshotDir(state, "prev\\2026.11.27-1\\y.r", path, error));
        CHECK(!blueward::ResolveSnapshotDir(state, "prev/2026.11.27-1", path, error));
        CHECK(!blueward::ResolveSnapshotDir(state, "C:\\prev\\2026.11.27-1", path, error));
    }
    {
        // index.json round trip, case-insensitive replacement and removal.
        const std::wstring state = testutil::Path(L"originals-index");
        blueward::OriginalEntry entry;
        entry.target = "AzurPromiliaJP_Data/.res/x/y.r";
        entry.stored = "3283940\\y.r.apbak";
        entry.beforeSha256 = std::string(64, 'a');
        entry.beforeSize = 1234;
        entry.revision = "3283940";
        entry.patchVersion = "2026.11.30-1";
        entry.storedAt = "2026-11-30T01:02:03Z";
        entry.origin = "install";
        std::string error;
        CHECK_MSG(blueward::UpsertOriginal(state, entry, error), error);
        std::vector<blueward::OriginalEntry> entries;
        blueward::ReadOriginalsIndex(state, entries);
        CHECK(entries.size() == 1);
        if (!entries.empty()) {
            CHECK(entries[0].origin == "install");
            CHECK(entries[0].beforeSize == 1234);
            CHECK(entries[0].stored == "3283940\\y.r.apbak");
        }
        entry.target = "AZURPROMILIAJP_DATA/.res/x/y.r";
        entry.origin = "adopted";
        CHECK(blueward::UpsertOriginal(state, entry, error));
        blueward::ReadOriginalsIndex(state, entries);
        CHECK(entries.size() == 1);
        if (!entries.empty()) CHECK(entries[0].origin == "adopted");
        // Different revision for the same target must coexist cleanly.
        blueward::OriginalEntry second = entry;
        second.revision = "35381908";
        second.stored = "35381908\\y.r.apbak";
        second.origin = "install";
        CHECK(blueward::UpsertOriginal(state, second, error));
        blueward::ReadOriginalsIndex(state, entries);
        CHECK(entries.size() == 2);
        CHECK(blueward::RemoveOriginals(state, {"azurpromiliajp_data/.res/x/y.r"}, error, "3283940"));
        blueward::ReadOriginalsIndex(state, entries);
        CHECK(entries.size() == 1 && entries[0].revision == "35381908");
        CHECK(blueward::RemoveOriginals(state, {"azurpromiliajp_data/.res/x/y.r"}, error));
        blueward::ReadOriginalsIndex(state, entries);
        CHECK(entries.empty());
        entry.stored = "..\\evil.apbak";
        CHECK(!blueward::UpsertOriginal(state, entry, error));
        CHECK(!error.empty());
    }
}
