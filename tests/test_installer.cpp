#include "check.h"
#include "helpers.h"
#include "synthetic.h"

#include <string>
#include <vector>

#include "core/backup.h"
#include "core/fileio.h"
#include "core/installer.h"
#include "core/json.h"
#include "core/messages.h"
#include "core/text.h"

namespace {

blueward::InstallOptions Options(bool running = false) {
    blueward::InstallOptions options;
    options.gameRunning = [running] { return running; };
    return options;
}

struct Fixture {
    testgame::Synthetic patch;
    blueward::InstallPlan plan;
    std::wstring root, state, backups, staging;
    std::string error;

    bool Build(const std::wstring& name, const std::wstring& revision = L"3219598", std::size_t payloadCount = 5) {
        root = testutil::Path(name);
        if (!testgame::Build(root, revision, patch, error, payloadCount)) return false;
        state = root + L"\\state";
        backups = root + L"\\backups";
        staging = root + L"\\staging";
        blueward::MakeDirs(state);
        blueward::MakeDirs(backups);
        return blueward::BuildPlan(patch.manifest, patch.gameDir, plan, error);
    }

    // A schema-2 delta release over the same synthetic tree; the full archive stays as fallback.
    bool BuildDelta(const std::wstring& name, const std::wstring& revision = L"3273853", std::size_t payloadCount = 5) {
        root = testutil::Path(name);
        if (!testgame::BuildDelta(root, revision, patch, error, payloadCount)) return false;
        state = root + L"\\state";
        backups = root + L"\\backups";
        staging = root + L"\\staging";
        blueward::MakeDirs(state);
        blueward::MakeDirs(backups);
        return blueward::BuildPlan(patch.manifest, patch.gameDir, plan, error);
    }

    const std::string& Target(std::size_t index) const { return patch.manifest.patch.files[index].target; }
    std::wstring Sibling(std::size_t index) const { return patch.TargetPath(index) + L".apbak"; }

    // The state-folder slot for one payload, derived exactly as the installer derives it.
    std::wstring Slot(std::size_t index) const {
        std::wstring slot;
        std::string slotError;
        blueward::OriginalsPath(state, patch.manifest.patch.resourceRevision, Target(index), slot, slotError);
        return slot;
    }

    bool Install() {
        blueward::InstallReport report;
        std::wstring message;
        return blueward::ApplyInstall(plan, patch.zipPath, staging, state, backups, Options(), report, message);
    }
};

struct Version {
    blueward::Manifest manifest;
    std::wstring zip;
    std::vector<std::string> after;
};

// A later schema-1 release over the same targets: new bytes and a new patch version. `before_*`
// stays the vanilla identity, exactly as a published manifest carries it; the managed gate matches
// the installed translation through install.json instead.
bool MakeVersion(const Fixture& fixture, const std::string& version, char fill, Version& out, std::string& error) {
    out = {};
    blueward::Manifest manifest = fixture.patch.manifest;
    manifest.patch.version = version;
    std::vector<testzip::Item> items;
    for (std::size_t i = 0; i < manifest.patch.files.size(); ++i) {
        blueward::PatchFile& file = manifest.patch.files[i];
        std::string body = "version-" + version + "-" + std::to_string(i) + "-" + std::string(3000 + i * 41, fill);
        std::string hash;
        blueward::Sha256String(body, hash);
        file.sha256 = hash;
        file.size = body.size();
        testzip::Item item;
        item.name = file.source;
        item.data = body;
        item.deflate = (i % 2) == 1;
        items.push_back(std::move(item));
        out.after.push_back(std::move(body));
    }
    out.zip = fixture.root + L"\\patch-" + blueward::Widen(version) + L".zip";
    if (!testzip::Write(out.zip, items, error)) return false;
    manifest.patch.size = blueward::FileSize(out.zip);
    blueward::Sha256File(out.zip, manifest.patch.sha256);
    out.manifest = manifest;
    return true;
}

bool InstallVersion(const Fixture& fixture, Version& version, std::wstring& message, std::string* code = nullptr) {
    blueward::InstallPlan plan;
    std::string error;
    if (!blueward::BuildPlan(version.manifest, fixture.patch.gameDir, plan, error)) return false;
    blueward::InstallReport report;
    const bool ok =
        blueward::ApplyInstall(plan, version.zip, fixture.staging, fixture.state, fixture.backups, Options(), report, message);
    if (code) *code = report.code;
    return ok;
}

std::wstring RevisionMessage(const std::wstring& revision) { return blueward::msg::RevisionUpdate(revision); }

std::size_t IndexEntries(const std::wstring& state) {
    std::vector<blueward::OriginalEntry> entries;
    blueward::ReadOriginalsIndex(state, entries);
    return entries.size();
}

std::string IndexOrigin(const std::wstring& state, const std::string& target) {
    std::vector<blueward::OriginalEntry> entries;
    blueward::ReadOriginalsIndex(state, entries);
    for (const blueward::OriginalEntry& entry : entries)
        if (entry.target == target) return entry.origin;
    return {};
}

// Rewrites install.json the way 0.1.7 wrote it: schema 1, no originals_root, no backup_rel.
bool DowngradeState(const std::wstring& path) {
    std::string bytes;
    if (!blueward::ReadFileBytes(path, bytes)) return false;
    blueward::Json document;
    std::string error;
    if (!blueward::ParseJson(bytes, document, error) || !document.isObject()) return false;
    document.Set("schema", blueward::Json::Int(1));
    document.Erase("originals_root");
    const blueward::Json* files = document.Find("files");
    if (!files || !files->isArray()) return false;
    blueward::Json rewritten = blueward::Json::Array();
    for (const blueward::Json& entry : files->items()) {
        blueward::Json copy = entry;
        copy.Erase("backup_rel");
        rewritten.Push(std::move(copy));
    }
    document.Set("files", std::move(rewritten));
    return blueward::WriteFileAtomic(path, blueward::DumpJson(document), error);
}

bool ReplaceBackupRel(const std::wstring& path, std::size_t index, const std::string& value) {
    std::string bytes;
    if (!blueward::ReadFileBytes(path, bytes)) return false;
    blueward::Json document;
    std::string error;
    if (!blueward::ParseJson(bytes, document, error) || !document.isObject()) return false;
    const blueward::Json* files = document.Find("files");
    if (!files || !files->isArray() || index >= files->items().size()) return false;
    blueward::Json rewritten = blueward::Json::Array();
    for (std::size_t i = 0; i < files->items().size(); ++i) {
        blueward::Json copy = files->items()[i];
        if (i == index) copy.Set("backup_rel", blueward::Json::String(value));
        rewritten.Push(std::move(copy));
    }
    document.Set("files", std::move(rewritten));
    return blueward::WriteFileAtomic(path, blueward::DumpJson(document), error);
}

}  // namespace

void RunInstallerTests() {
    {
        // T-065, T-094, T-096, T-102: clean install, then the same install is a no-op.
        Fixture fixture;
        CHECK_MSG(fixture.Build(L"install-ok"), fixture.error);
        CHECK(fixture.plan.files.size() == 5);
        CHECK(fixture.plan.resRoot == testgame::ResRootOf(fixture.patch.gameDir));
        std::wstring message;
        CHECK(blueward::CheckGameRevision(fixture.plan, message));
        std::string code;
        bool managed = false;
        CHECK(blueward::CheckBefore(fixture.plan, fixture.state, message, &code, &managed) == blueward::GateResult::Ok);
        CHECK(!managed);
        CHECK(!blueward::CheckAfter(fixture.plan));

        blueward::InstallReport report;
        CHECK_MSG(blueward::ApplyInstall(fixture.plan, fixture.patch.zipPath, fixture.staging, fixture.state, fixture.backups,
                                         Options(), report, message),
                  blueward::Narrow(message));
        CHECK(report.installed == 5);
        CHECK(report.code.empty());
        CHECK(blueward::HasInstallState(fixture.state));
        {
            std::wstring journal;
            CHECK(!blueward::FindUnfinishedJournal(fixture.patch.gameDir, fixture.state, fixture.backups, journal));
        }
        for (std::size_t i = 0; i < 5; ++i) {
            const std::wstring target = fixture.patch.TargetPath(i);
            CHECK(testutil::Read(target) == fixture.patch.after[i]);
            CHECK(testutil::Read(fixture.Slot(i)) == fixture.patch.before[i]);
            CHECK(!testutil::Exists(fixture.Sibling(i)));
            CHECK(testutil::HashFile(target) == fixture.patch.manifest.patch.files[i].sha256);
        }
        CHECK(IndexEntries(fixture.state) == 5);
        CHECK(IndexOrigin(fixture.state, fixture.Target(0)) == "install");
        // Schema-2 round trip: originals_root and one backup_rel per entry.
        {
            std::string stateBytes;
            blueward::Json document;
            std::string jsonError;
            CHECK(blueward::ReadFileBytes(blueward::InstallStatePath(fixture.state), stateBytes));
            CHECK(blueward::ParseJson(stateBytes, document, jsonError));
            const blueward::Json* schema = document.Find("schema");
            CHECK(schema && schema->asInt() == 2);
            const blueward::Json* root = document.Find("originals_root");
            CHECK(root && root->isString() && root->asString() == "originals");
            const blueward::Json* files = document.Find("files");
            CHECK(files && files->isArray() && files->items().size() == 5);
            if (files && files->isArray()) {
                for (const blueward::Json& entry : files->items()) {
                    const blueward::Json* rel = entry.Find("backup_rel");
                    CHECK(rel && rel->isString() && rel->asString().size() > 6);
                    if (rel && rel->isString()) {
                        CHECK(rel->asString().rfind("3219598\\", 0) == 0);
                        CHECK(rel->asString().size() >= 6 &&
                              rel->asString().compare(rel->asString().size() - 6, 6, ".apbak") == 0);
                        CHECK(testutil::Exists(fixture.state + L"\\originals\\" + blueward::Widen(rel->asString())));
                    }
                }
            }
        }
        CHECK(blueward::CheckAfter(fixture.plan));
        // A complete tree is reported as already installed, not as a gate failure; there is
        // nothing to write and no managed update is needed.
        message.clear();
        managed = false;
        CHECK(blueward::CheckBefore(fixture.plan, fixture.state, message, &code, &managed) ==
              blueward::GateResult::AlreadyInstalled);
        CHECK(!managed);

        blueward::InstallReport again;
        message.clear();
        CHECK(blueward::ApplyInstall(fixture.plan, fixture.patch.zipPath, fixture.staging, fixture.state, fixture.backups, Options(),
                                     again, message));
        CHECK(again.alreadyCurrent);
        CHECK(message == blueward::msg::FromUtf8(blueward::msg::kAlreadyInstalled));

        // T-108, T-115: restore keeps every original in the state folder (FR-58) and no sibling.
        message.clear();
        CHECK_MSG(blueward::RestoreInstall(fixture.patch.gameDir, fixture.state, fixture.backups, [] { return false; }, message, &code),
                  blueward::Narrow(message));
        CHECK(code.empty());
        for (std::size_t i = 0; i < 5; ++i) {
            const std::wstring target = fixture.patch.TargetPath(i);
            CHECK(testutil::Read(target) == fixture.patch.before[i]);
            CHECK(testutil::Exists(fixture.Slot(i)));
            CHECK(!testutil::Exists(fixture.Sibling(i)));
        }
        CHECK(!blueward::HasInstallState(fixture.state));
        CHECK(IndexEntries(fixture.state) == 5);
        // T-109: a second restore is an informational no-op.
        message.clear();
        code.clear();
        CHECK(blueward::RestoreInstall(fixture.patch.gameDir, fixture.state, fixture.backups, [] { return false; }, message, &code));
        CHECK(code == "E_RESTORE_NONE");
        CHECK(message == blueward::msg::FromUtf8(blueward::msg::kRestoreNone));
    }
    {
        // A user who already installed this patch and presses «Обновить перевод» again: every
        // target is the patch's own output, but the state folder is gone. The gate reports
        // «Перевод уже установлен» and ApplyInstall writes nothing.
        Fixture fixture;
        CHECK_MSG(fixture.Build(L"install-after-no-state"), fixture.error);
        CHECK(fixture.Install());
        CHECK(blueward::RemoveFile(blueward::InstallStatePath(fixture.state)));
        std::wstring message;
        std::string code;
        bool managed = false;
        std::vector<blueward::TargetState> states;
        CHECK(blueward::CheckBefore(fixture.plan, fixture.state, message, &code, &managed, &states) ==
              blueward::GateResult::AlreadyInstalled);
        CHECK(message.empty());
        CHECK(!managed);
        CHECK(states.size() == 5);
        for (const blueward::TargetState state : states) CHECK(state == blueward::TargetState::After);

        blueward::InstallReport report;
        message.clear();
        CHECK_MSG(blueward::ApplyInstall(fixture.plan, fixture.patch.zipPath, fixture.staging, fixture.state, fixture.backups,
                                         Options(), report, message),
                  blueward::Narrow(message));
        CHECK(report.alreadyCurrent);
        CHECK(report.installed == 5);
        CHECK(report.code.empty());
        CHECK(message == blueward::msg::FromUtf8(blueward::msg::kAlreadyInstalled));
        CHECK(message == L"Перевод уже установлен");
        CHECK(!blueward::HasInstallState(fixture.state));
        CHECK(IndexEntries(fixture.state) == 5);  // the old index is untouched, no new backup was made
        for (std::size_t i = 0; i < 5; ++i) CHECK(testutil::Read(fixture.patch.TargetPath(i)) == fixture.patch.after[i]);
    }
    {
        // The same tree with install.json still present but every .apbak gone: the managed rule
        // cannot prove the vanilla base, yet the files are exactly this patch. Not a SHA error.
        Fixture fixture;
        CHECK_MSG(fixture.Build(L"install-after-no-originals"), fixture.error);
        CHECK(fixture.Install());
        for (std::size_t i = 0; i < 5; ++i) CHECK(blueward::RemoveFile(fixture.Slot(i)));
        std::wstring message;
        std::string code;
        bool managed = false;
        CHECK(blueward::CheckBefore(fixture.plan, fixture.state, message, &code, &managed) ==
              blueward::GateResult::AlreadyInstalled);
        blueward::InstallReport report;
        CHECK_MSG(blueward::ApplyInstall(fixture.plan, fixture.patch.zipPath, fixture.staging, fixture.state, fixture.backups,
                                         Options(), report, message),
                  blueward::Narrow(message));
        CHECK(report.alreadyCurrent);
        CHECK(message == blueward::msg::FromUtf8(blueward::msg::kAlreadyInstalled));
    }
    {
        // Mixed before/after: four files already carry this patch and one was put back to vanilla.
        // Only the vanilla one is written; the existing originals and the state stay valid.
        Fixture fixture;
        CHECK_MSG(fixture.Build(L"install-after-mixed"), fixture.error);
        const std::wstring keptZip = fixture.root + L"\\patch-kept.zip";
        CHECK(CopyFileW(fixture.patch.zipPath.c_str(), keptZip.c_str(), FALSE) != FALSE);
        CHECK(fixture.Install());
        CHECK(testutil::Write(fixture.patch.TargetPath(2), fixture.patch.before[2]));
        std::wstring message;
        std::string code;
        std::vector<blueward::TargetState> states;
        CHECK(blueward::CheckBefore(fixture.plan, fixture.state, message, &code, nullptr, &states) == blueward::GateResult::Ok);
        CHECK(states.size() == 5);
        CHECK(states[0] == blueward::TargetState::After);
        CHECK(states[1] == blueward::TargetState::After);
        CHECK(states[2] == blueward::TargetState::Before);
        CHECK(states[3] == blueward::TargetState::After);
        CHECK(states[4] == blueward::TargetState::After);
        CHECK(testutil::Read(fixture.Slot(2)) == fixture.patch.before[2]);

        blueward::InstallReport report;
        message.clear();
        CHECK_MSG(blueward::ApplyInstall(fixture.plan, keptZip, fixture.staging, fixture.state, fixture.backups,
                                         Options(), report, message),
                  blueward::Narrow(message));
        CHECK(!report.alreadyCurrent);
        CHECK(report.installed == 5);
        for (std::size_t i = 0; i < 5; ++i) {
            CHECK(testutil::Read(fixture.patch.TargetPath(i)) == fixture.patch.after[i]);
            CHECK(testutil::Read(fixture.Slot(i)) == fixture.patch.before[i]);
        }
        message.clear();
        code.clear();
        CHECK_MSG(blueward::RestoreInstall(fixture.patch.gameDir, fixture.state, fixture.backups, [] { return false; }, message, &code),
                  blueward::Narrow(message));
        for (std::size_t i = 0; i < 5; ++i) CHECK(testutil::Read(fixture.patch.TargetPath(i)) == fixture.patch.before[i]);
    }
    {
        // The target matches the translation recorded as `previous`: it is not the vanilla base.
        // The gate must name the file and ask for the original back, not print a raw hash.
        Fixture fixture;
        CHECK_MSG(fixture.Build(L"install-after-previous"), fixture.error);
        CHECK(fixture.Install());
        Version v2;
        std::string makeError;
        CHECK_MSG(MakeVersion(fixture, "2026.11.28-9", 'p', v2, makeError), makeError);
        std::wstring message;
        CHECK_MSG(InstallVersion(fixture, v2, message), blueward::Narrow(message));

        const std::wstring target = fixture.patch.TargetPath(1);
        CHECK(testutil::Write(target, fixture.patch.after[1]));  // the first version's output
        blueward::InstallPlan plan;
        std::string error;
        CHECK(blueward::BuildPlan(v2.manifest, fixture.patch.gameDir, plan, error));
        std::wstring detail;
        std::string code;
        std::vector<blueward::TargetState> states;
        CHECK(blueward::CheckBefore(plan, fixture.state, detail, &code, nullptr, &states) ==
              blueward::GateResult::NeedsRestore);
        const std::wstring name = blueward::BaseName(target);
        CHECK_MSG(detail == blueward::msg::GateDetailPrevious(name), blueward::Narrow(detail));
        CHECK(detail == L"Сначала верните оригинал: " + name + L" изменён другим переводом. Затем установите перевод заново.");
        CHECK(detail.find(L"Сначала верните оригинал") == 0);
        CHECK(detail.find(name) != std::wstring::npos);
        CHECK(detail.find(blueward::Widen(fixture.patch.manifest.patch.files[1].sha256.substr(0, 12))) == std::wstring::npos);
        CHECK(states.size() == 2);
        CHECK(states[0] == blueward::TargetState::After);
        CHECK(states[1] == blueward::TargetState::Previous);

        blueward::InstallReport report;
        message.clear();
        CHECK(!blueward::ApplyInstall(plan, v2.zip, fixture.staging, fixture.state, fixture.backups, Options(), report, message));
        CHECK(report.code == "E_VERSION_BEFORE");
        CHECK_MSG(message == blueward::msg::GateDetailPrevious(name), blueward::Narrow(message));
        CHECK(testutil::Read(target) == fixture.patch.after[1]);
    }
    {
        // T-066: a missing target produces the exact primary message and detail.
        Fixture fixture;
        CHECK(fixture.Build(L"install-gate-missing"));
        CHECK(blueward::RemoveFile(fixture.patch.TargetPath(2)));
        std::wstring message;
        std::string code;
        CHECK(blueward::CheckBefore(fixture.plan, fixture.state, message, &code) == blueward::GateResult::Missing);
        const std::wstring basename = blueward::BaseName(fixture.patch.TargetPath(2));
        CHECK_MSG(message == blueward::msg::GateDetailMissing(basename), blueward::Narrow(message));
        blueward::InstallReport report;
        CHECK(!blueward::ApplyInstall(fixture.plan, fixture.patch.zipPath, fixture.staging, fixture.state, fixture.backups, Options(), report,
                                      message));
        CHECK(report.code == "E_VERSION_BEFORE");
        // The local revision already equals the plan revision: no "update the game" sentence.
        CHECK_MSG(message == blueward::msg::GateDetailMissing(basename), blueward::Narrow(message));
        CHECK(message.find(L"обновите игру") == std::wstring::npos);
        CHECK(!blueward::HasInstallState(fixture.state));
        CHECK(IndexEntries(fixture.state) == 0);
    }
    {
        // [RULE] A missing target on an equal revision is a missing/damaged file report, not
        // a game-update instruction.
        Fixture fixture;
        CHECK(fixture.Build(L"install-gate-missing-equal-revision", L"3219598"));
        CHECK(fixture.plan.resourceRevision == "3219598");
        std::wstring message;
        std::string code;
        CHECK(blueward::CheckGameRevision(fixture.plan, message, &code));
        CHECK(code.empty());
        const std::wstring missing = fixture.patch.TargetPath(4);
        CHECK(blueward::RemoveFile(missing));
        blueward::InstallReport report;
        CHECK(!blueward::ApplyInstall(fixture.plan, fixture.patch.zipPath, fixture.staging, fixture.state, fixture.backups,
                                      Options(), report, message));
        CHECK(report.code == "E_VERSION_BEFORE");
        const std::wstring basename = blueward::BaseName(missing);
        CHECK_MSG(message == blueward::msg::GateDetailMissing(basename), blueward::Narrow(message));
        CHECK(message.find(L"Не найден файл") == 0);
        CHECK(message.find(L"обновите игру") == std::wstring::npos);
        CHECK(message.find(L"Сначала обновите") == std::wstring::npos);
        CHECK(!blueward::HasInstallState(fixture.state));
        CHECK(IndexEntries(fixture.state) == 0);
    }
    {
        // T-067, T-068: an unknown file is never overwritten; the gate names it and the action.
        Fixture fixture;
        CHECK(fixture.Build(L"install-gate-mismatch"));
        CHECK(testgame::Damage(fixture.patch.gameDir, 1, std::string(testgame::BeforeBody(1).size(), 'z')));
        std::wstring message;
        std::string code;
        CHECK(blueward::CheckBefore(fixture.plan, fixture.state, message, &code) == blueward::GateResult::NeedsRestore);
        const std::wstring basename = blueward::BaseName(fixture.patch.TargetPath(1));
        CHECK_MSG(message == blueward::msg::GateDetailForeign(basename), blueward::Narrow(message));
        CHECK(message == L"Файл " + basename + L" изменён неизвестным образом. Сначала верните оригинал, затем установите перевод заново.");
        CHECK(message.find(basename) != std::wstring::npos);
        CHECK(message.find(L"Сначала верните оригинал") != std::wstring::npos);

        Fixture sizeFixture;
        CHECK(sizeFixture.Build(L"install-gate-size"));
        const std::string original = testgame::BeforeBody(2);
        CHECK(testgame::Damage(sizeFixture.patch.gameDir, 2, original.substr(0, original.size() - 1)));
        message.clear();
        CHECK(blueward::CheckBefore(sizeFixture.plan, sizeFixture.state, message, &code) == blueward::GateResult::NeedsRestore);
        const std::wstring sizeBasename = blueward::BaseName(sizeFixture.patch.TargetPath(2));
        CHECK_MSG(message == blueward::msg::GateDetailForeign(sizeBasename), blueward::Narrow(message));
    }
    {
        // T-064, T-069: Gate A at 3075915 uses M_VERSION with no detail.
        Fixture fixture;
        CHECK(fixture.Build(L"install-version-mismatch", L"3075915"));
        fixture.patch.manifest.patch.resourceRevision = "3219598";
        CHECK(blueward::BuildPlan(fixture.patch.manifest, fixture.patch.gameDir, fixture.plan, fixture.error));
        std::wstring message;
        std::string code;
        CHECK(!blueward::CheckGameRevision(fixture.plan, message, &code));
        CHECK(code == "E_VERSION_REVISION");
        CHECK(message == RevisionMessage(L"3219598"));
        blueward::InstallReport report;
        CHECK(!blueward::ApplyInstall(fixture.plan, fixture.patch.zipPath, fixture.staging, fixture.state, fixture.backups, Options(),
                                      report, message));
        CHECK(report.code == "E_VERSION_REVISION");
        CHECK(report.installed == 0);
        CHECK(!blueward::HasInstallState(fixture.state));
        CHECK(IndexEntries(fixture.state) == 0);
    }
    {
        // T-090, T-091: a running game refuses before any write.
        Fixture fixture;
        CHECK(fixture.Build(L"install-running"));
        blueward::InstallReport report;
        std::wstring message;
        CHECK(!blueward::ApplyInstall(fixture.plan, fixture.patch.zipPath, fixture.staging, fixture.state, fixture.backups, Options(true),
                                      report, message));
        CHECK_MSG(report.code == "E_GAME_RUNNING", report.code);
        CHECK_MSG(message == blueward::msg::FromUtf8(blueward::msg::kGameRunning), blueward::Narrow(message));
        for (std::size_t i = 0; i < 5; ++i) CHECK(testutil::Read(fixture.patch.TargetPath(i)) == fixture.patch.before[i]);
        CHECK(!blueward::HasInstallState(fixture.state));
    }
    {
        // T-099: a mid-install failure rolls every committed target back and drops its original.
        Fixture fixture;
        CHECK(fixture.Build(L"install-rollback"));
        blueward::InstallOptions options = Options();
        options.failCommit = [](int index) { return index == 2; };
        blueward::InstallReport report;
        std::wstring message;
        CHECK(!blueward::ApplyInstall(fixture.plan, fixture.patch.zipPath, fixture.staging, fixture.state, fixture.backups, options, report,
                                      message));
        CHECK(!message.empty());
        for (std::size_t i = 0; i < 5; ++i) {
            CHECK(testutil::Read(fixture.patch.TargetPath(i)) == fixture.patch.before[i]);
            CHECK(!testutil::Exists(fixture.Sibling(i)));
            CHECK(!testutil::Exists(fixture.Slot(i)));
        }
        CHECK(!blueward::HasInstallState(fixture.state));
        CHECK(IndexEntries(fixture.state) == 0);
    }
    {
        // T-086: a payload that does not match the manifest fails before any game write.
        Fixture fixture;
        CHECK(fixture.Build(L"install-unpack"));
        std::string error;
        std::string code;
        CHECK(blueward::UnpackAndVerify(fixture.plan, fixture.patch.zipPath, fixture.staging, error, &code));
        fixture.plan.files[0].sha256 = std::string(64, '0');
        error.clear();
        CHECK(!blueward::UnpackAndVerify(fixture.plan, fixture.patch.zipPath, fixture.staging, error, &code));
        CHECK(code == "E_PAYLOAD_HASH");
        CHECK(!error.empty());
    }
    {
        // T-111, T-112: a corrupt original fails only that entry and the state keeps it for retry.
        Fixture fixture;
        CHECK(fixture.Build(L"install-restore-hash"));
        CHECK(fixture.Install());
        CHECK(testutil::Write(fixture.Slot(0), "corrupted backup"));
        std::string code;
        std::wstring message;
        CHECK(!blueward::RestoreInstall(fixture.patch.gameDir, fixture.state, fixture.backups, [] { return false; }, message, &code));
        CHECK(code == "E_RESTORE_PARTIAL");
        CHECK(message.find(L"резервная копия") != std::wstring::npos);
        CHECK(blueward::HasInstallState(fixture.state));
        // Fix the original and retry: only the failed entry remains in the state.
        CHECK(testutil::Write(fixture.Slot(0), fixture.patch.before[0]));
        message.clear();
        code.clear();
        CHECK(blueward::RestoreInstall(fixture.patch.gameDir, fixture.state, fixture.backups, [] { return false; }, message, &code));
        CHECK(!blueward::HasInstallState(fixture.state));
        for (std::size_t i = 0; i < 5; ++i) CHECK(testutil::Read(fixture.patch.TargetPath(i)) == fixture.patch.before[i]);
    }
    {
        // T-113: restore refuses while the game runs.
        Fixture fixture;
        CHECK(fixture.Build(L"install-restore-running"));
        CHECK(fixture.Install());
        std::string code;
        std::wstring message;
        CHECK(!blueward::RestoreInstall(fixture.patch.gameDir, fixture.state, fixture.backups, [] { return true; }, message, &code));
        CHECK(code == "E_GAME_RUNNING");
        CHECK(message == blueward::msg::FromUtf8(blueward::msg::kGameRunning));
        CHECK(blueward::HasInstallState(fixture.state));
    }
    {
        // T-019/T-031: the offline idle gate is revision-driven, with no compiled target baseline.
        Fixture old;
        CHECK(old.Build(L"local-gate-old", L"3075915"));
        blueward::LocalGate gate = blueward::EvaluateLocalState(old.patch.gameDir, old.state);
        CHECK(gate.state == blueward::LocalState::Ready);
        CHECK(gate.canInstall);
        CHECK(gate.detail.empty());

        Fixture unknown;
        CHECK(unknown.Build(L"local-gate-unknown", L"3075915"));
        for (const wchar_t* package : {L"default_package", L"raw_base_package", L"raw_streaming_package", L"static_package"})
            CHECK(blueward::RemoveFile(testgame::BuiltinVersionPath(unknown.patch.gameDir, package, L"3075915")));
        gate = blueward::EvaluateLocalState(unknown.patch.gameDir, unknown.state);
        CHECK(gate.state == blueward::LocalState::NeedsGameUpdate);
        CHECK(!gate.canInstall);
        CHECK(gate.detail.find(L"ревизи") != std::wstring::npos);

        Fixture fixture;
        CHECK(fixture.Build(L"local-gate-ready"));
        gate = blueward::EvaluateLocalState(fixture.patch.gameDir, fixture.state);
        CHECK(gate.state == blueward::LocalState::Ready);
        CHECK(gate.canInstall);
        CHECK(gate.detail.empty());

        CHECK(fixture.Install());
        gate = blueward::EvaluateLocalState(fixture.patch.gameDir, fixture.state);
        CHECK(gate.state == blueward::LocalState::Installed);
        CHECK(gate.canInstall);
    }
    {
        // The gate is driven by the synthetic 3273853 manifest, not by a compiled revision.
        Fixture fixture;
        CHECK(fixture.Build(L"install-3273853", L"3273853"));
        CHECK(fixture.plan.resourceRevision == "3273853");
        std::wstring message;
        std::string code;
        CHECK(blueward::CheckGameRevision(fixture.plan, message, &code));
        CHECK(blueward::CheckBefore(fixture.plan, fixture.state, message, &code) == blueward::GateResult::Ok);
        const blueward::LocalGate local = blueward::EvaluateLocalState(fixture.patch.gameDir, fixture.state);
        CHECK(local.state == blueward::LocalState::Ready);
        CHECK(local.canInstall);

        const std::wstring missing = fixture.patch.TargetPath(2);
        CHECK(blueward::RemoveFile(missing));
        blueward::InstallReport report;
        CHECK(!blueward::ApplyInstall(fixture.plan, fixture.patch.zipPath, fixture.staging, fixture.state, fixture.backups, Options(),
                                      report, message));
        CHECK(report.code == "E_VERSION_BEFORE");
        // Equal revision: the missing/damaged-file sentence stands alone, without a revision line.
        CHECK_MSG(message == blueward::msg::GateDetailMissing(blueward::BaseName(missing)),
                  blueward::Narrow(message));
        CHECK(message.find(L"обновите игру") == std::wstring::npos);
        for (std::size_t i = 0; i < fixture.patch.before.size(); ++i) {
            if (i == 2) continue;
            CHECK(testutil::Read(fixture.patch.TargetPath(i)) == fixture.patch.before[i]);
            CHECK(!testutil::Exists(fixture.Sibling(i)));
            CHECK(!testutil::Exists(fixture.Slot(i)));
        }
        CHECK(!blueward::HasInstallState(fixture.state));

        CHECK(testgame::RestoreOriginal(fixture.patch.gameDir, 2));
        CHECK(testgame::Damage(fixture.patch.gameDir, 1, std::string(testgame::BeforeBody(1).size(), 'z')));
        message.clear();
        CHECK(!blueward::ApplyInstall(fixture.plan, fixture.patch.zipPath, fixture.staging, fixture.state, fixture.backups, Options(),
                                      report, message));
        CHECK(report.code == "E_VERSION_BEFORE");
        CHECK_MSG(message == blueward::msg::GateDetailForeign(blueward::BaseName(fixture.patch.TargetPath(1))),
                  blueward::Narrow(message));
        CHECK(!blueward::HasInstallState(fixture.state));
        for (std::size_t i = 0; i < fixture.patch.before.size(); ++i) {
            if (i != 1) CHECK(testutil::Read(fixture.patch.TargetPath(i)) == fixture.patch.before[i]);
            CHECK(!testutil::Exists(fixture.Sibling(i)));
        }
    }
    {
        // Eleven payloads install end to end; every original lands in the state folder.
        Fixture fixture;
        CHECK_MSG(fixture.Build(L"install-eleven", L"3273853", 11), fixture.error);
        CHECK(fixture.plan.files.size() == 11);
        CHECK(fixture.Install());
        CHECK(IndexEntries(fixture.state) == 11);
        for (std::size_t i = 0; i < 11; ++i) {
            CHECK(testutil::Read(fixture.patch.TargetPath(i)) == fixture.patch.after[i]);
            CHECK(testutil::Read(fixture.Slot(i)) == fixture.patch.before[i]);
            CHECK(!testutil::Exists(fixture.Sibling(i)));
        }
        std::wstring message;
        std::string code;
        CHECK(blueward::RestoreInstall(fixture.patch.gameDir, fixture.state, fixture.backups, [] { return false; }, message, &code));
        for (std::size_t i = 0; i < 11; ++i) CHECK(testutil::Read(fixture.patch.TargetPath(i)) == fixture.patch.before[i]);
    }
    {
        // Sixteen payloads are the upper bound; seventeen are refused by the plan.
        Fixture fixture;
        CHECK_MSG(fixture.Build(L"install-sixteen", L"3273853", 16), fixture.error);
        CHECK(fixture.plan.files.size() == 16);
        CHECK(fixture.patch.manifest.patch.files.size() == 16);

        blueward::Manifest wide = fixture.patch.manifest;
        const std::size_t before = wide.patch.files.size();
        for (std::size_t i = before; i < blueward::kMaxPayloads + 1; ++i) wide.patch.files.push_back(wide.patch.files[0]);
        CHECK(wide.patch.files.size() == 17);
        blueward::InstallPlan plan;
        std::string error;
        CHECK(!blueward::BuildPlan(wide, fixture.patch.gameDir, plan, error));
        CHECK(plan.errorCode == "E_MANIFEST_SCHEMA");
    }
    {
        // The r16 wide set: 29 payloads travel only in schema 2, and the plan holds all of them.
        Fixture fixture;
        CHECK_MSG(fixture.BuildDelta(L"install-wide-29", L"3299100", 29), fixture.error);
        CHECK(fixture.error.empty());
        CHECK(fixture.patch.manifest.schema == 2);
        CHECK(fixture.patch.manifest.patch.files.size() == 29);
        CHECK(fixture.plan.files.size() == 29);
        CHECK(fixture.plan.errorCode.empty());
        CHECK(fixture.plan.deltaArchive);
        CHECK(fixture.plan.hasFallback);
    }
    {
        // The wide set's own tag `patch-<rev>-r16`: schema 2 parses it and the plan holds every
        // file.  The same document as schema 1 would be refused (checked in test_manifest.cpp).
        Fixture fixture;
        CHECK_MSG(fixture.BuildDelta(L"install-wide-suffix", L"3299100", 29), fixture.error);
        blueward::Manifest wide = fixture.patch.manifest;
        wide.patch.url =
            "https://github.com/nightfun-pixel/ap-launcher/releases/download/"
            "patch-3299100-r16/patch-3299100-r16-delta.zip";
        wide.patch.fallback.url =
            "https://github.com/nightfun-pixel/ap-launcher/releases/download/"
            "patch-3299100-r16/patch-3299100-r16.zip";
        const std::string text = testgame::SerializeManifest(wide);
        blueward::Manifest parsed;
        std::string error;
        CHECK_MSG(blueward::ParseManifest(text, parsed, error), error);
        blueward::InstallPlan plan;
        error.clear();
        CHECK_MSG(blueward::BuildPlan(parsed, fixture.patch.gameDir, plan, error), error);
        CHECK(plan.files.size() == 29);
        CHECK(plan.archiveUrl == wide.patch.url);
        CHECK(plan.fallbackUrl == wide.patch.fallback.url);
        CHECK(plan.deltaArchive);
    }
    {
        // Legacy sibling backups are copied into the state folder on first run; the sibling is kept
        // and the game files are never written by migration.
        Fixture fixture;
        CHECK(fixture.Build(L"originals-migrate"));
        CHECK(fixture.Install());
        CHECK(DowngradeState(blueward::InstallStatePath(fixture.state)));
        for (std::size_t i = 0; i < 5; ++i)
            CHECK(testutil::Write(fixture.Sibling(i), fixture.patch.before[i]));
        CHECK(blueward::DeleteTree(fixture.state + L"\\originals"));
        CHECK(IndexEntries(fixture.state) == 0);

        CHECK(blueward::MigrateOriginals(fixture.patch.gameDir, fixture.state) == 5);
        for (std::size_t i = 0; i < 5; ++i) {
            CHECK(testutil::Read(fixture.Slot(i)) == fixture.patch.before[i]);
            CHECK(testutil::Exists(fixture.Sibling(i)));
            CHECK(testutil::Read(fixture.patch.TargetPath(i)) == fixture.patch.after[i]);
        }
        CHECK(IndexEntries(fixture.state) == 5);
        CHECK(IndexOrigin(fixture.state, fixture.Target(0)) == "migrated-sibling");
        // Idempotent: a second run copies nothing.
        CHECK(blueward::MigrateOriginals(fixture.patch.gameDir, fixture.state) == 0);
        // The migrated state restores from the state folder.
        std::wstring message;
        std::string code;
        CHECK_MSG(blueward::RestoreInstall(fixture.patch.gameDir, fixture.state, fixture.backups, [] { return false; }, message, &code),
                  blueward::Narrow(message));
        for (std::size_t i = 0; i < 5; ++i) CHECK(testutil::Read(fixture.patch.TargetPath(i)) == fixture.patch.before[i]);
    }
    {
        // A missing state original falls back to the sibling, heals the state copy and records it.
        Fixture fixture;
        CHECK(fixture.Build(L"originals-fallback"));
        CHECK(fixture.Install());
        CHECK(blueward::RemoveFile(fixture.Slot(1)));
        CHECK(testutil::Write(fixture.Sibling(1), fixture.patch.before[1]));
        std::wstring message;
        std::string code;
        CHECK_MSG(blueward::RestoreInstall(fixture.patch.gameDir, fixture.state, fixture.backups, [] { return false; }, message, &code),
                  blueward::Narrow(message));
        for (std::size_t i = 0; i < 5; ++i) CHECK(testutil::Read(fixture.patch.TargetPath(i)) == fixture.patch.before[i]);
        CHECK(testutil::Read(fixture.Slot(1)) == fixture.patch.before[1]);
        CHECK(testutil::Exists(fixture.Sibling(1)));
        CHECK(IndexOrigin(fixture.state, fixture.Target(1)) == "migrated-sibling");
    }
    {
        // A lost original is a distinct error: the patched file cannot be reverted, and the entry
        // stays in install.json for a later retry.
        Fixture fixture;
        CHECK(fixture.Build(L"originals-missing"));
        CHECK(fixture.Install());
        CHECK(blueward::RemoveFile(fixture.Slot(2)));
        std::wstring message;
        std::string code;
        CHECK(!blueward::RestoreInstall(fixture.patch.gameDir, fixture.state, fixture.backups, [] { return false; }, message, &code));
        CHECK(code == "E_RESTORE_NO_ORIGINAL");
        CHECK(message.find(L"оригинал утерян") != std::wstring::npos);
        CHECK(blueward::HasInstallState(fixture.state));
        CHECK(testutil::Read(fixture.patch.TargetPath(2)) == fixture.patch.after[2]);
        for (std::size_t i = 0; i < 5; ++i)
            if (i != 2) CHECK(testutil::Read(fixture.patch.TargetPath(i)) == fixture.patch.before[i]);
    }
    {
        // A tampered backup_rel cannot escape the originals folder; the state is refused.
        Fixture fixture;
        CHECK(fixture.Build(L"originals-traversal"));
        CHECK(fixture.Install());
        CHECK(ReplaceBackupRel(blueward::InstallStatePath(fixture.state), 0, "..\\..\\evil.apbak"));
        std::wstring message;
        std::string code;
        CHECK(!blueward::RestoreInstall(fixture.patch.gameDir, fixture.state, fixture.backups, [] { return false; }, message, &code));
        CHECK(code == "E_STATE_READ");
        CHECK(blueward::HasInstallState(fixture.state));
        for (std::size_t i = 0; i < 5; ++i) CHECK(testutil::Read(fixture.patch.TargetPath(i)) == fixture.patch.after[i]);
    }
    {
        // Delta install: each archive entry is a zstd frame against the file already on disk, and
        // the result is verified by size and SHA-256 before the swap. Restore is unchanged.
        Fixture fixture;
        CHECK_MSG(fixture.BuildDelta(L"install-delta"), fixture.error);
        CHECK(fixture.plan.deltaArchive);
        CHECK(fixture.plan.hasFallback);
        CHECK(fixture.plan.files.size() == 5);
        CHECK(fixture.plan.files[0].hasDelta);
        CHECK(fixture.plan.archiveUrl.find("-delta.zip") != std::string::npos);
        CHECK(fixture.plan.archiveUrl != fixture.patch.manifest.patch.fallback.url);
        std::wstring message;
        std::string code;
        bool managed = false;
        CHECK(blueward::CheckBefore(fixture.plan, fixture.state, message, &code, &managed) == blueward::GateResult::Ok);
        CHECK(!managed);

        blueward::InstallReport report;
        CHECK_MSG(blueward::ApplyInstall(fixture.plan, fixture.patch.zipPath, fixture.staging, fixture.state, fixture.backups,
                                         Options(), report, message),
                  blueward::Narrow(message));
        CHECK(report.code.empty());
        CHECK(report.installed == 5);
        for (std::size_t i = 0; i < 5; ++i) {
            CHECK(testutil::Read(fixture.patch.TargetPath(i)) == fixture.patch.after[i]);
            CHECK(testutil::Read(fixture.Slot(i)) == fixture.patch.before[i]);
            CHECK(!testutil::Exists(fixture.Sibling(i)));
        }
        CHECK(blueward::CheckAfter(fixture.plan));

        message.clear();
        code.clear();
        CHECK_MSG(blueward::RestoreInstall(fixture.patch.gameDir, fixture.state, fixture.backups, [] { return false; }, message, &code),
                  blueward::Narrow(message));
        for (std::size_t i = 0; i < 5; ++i) CHECK(testutil::Read(fixture.patch.TargetPath(i)) == fixture.patch.before[i]);
    }
    {
        // A delta entry whose size or hash disagrees with the manifest is refused during unpack.
        Fixture fixture;
        CHECK_MSG(fixture.BuildDelta(L"install-delta-unpack"), fixture.error);
        blueward::InstallPlan broken = fixture.plan;
        broken.files[0].deltaSha256 = std::string(64, '0');
        std::string error;
        std::string code;
        CHECK(!blueward::UnpackAndVerify(broken, fixture.patch.zipPath, fixture.staging, error, &code));
        CHECK_MSG(code == "E_DELTA_HASH", code);
        broken = fixture.plan;
        broken.files[1].deltaSize += 1;
        error.clear();
        code.clear();
        CHECK(!blueward::UnpackAndVerify(broken, fixture.patch.zipPath, fixture.staging, error, &code));
        CHECK_MSG(code == "E_DELTA_SIZE", code);
        for (std::size_t i = 0; i < 5; ++i) CHECK(testutil::Read(fixture.patch.TargetPath(i)) == fixture.patch.before[i]);
    }
    {
        // A mid-install failure rolls a delta install back exactly like a full one.
        Fixture fixture;
        CHECK_MSG(fixture.BuildDelta(L"install-delta-rollback"), fixture.error);
        blueward::InstallOptions options = Options();
        options.failCommit = [](int index) { return index == 2; };
        blueward::InstallReport report;
        std::wstring message;
        CHECK(!blueward::ApplyInstall(fixture.plan, fixture.patch.zipPath, fixture.staging, fixture.state, fixture.backups, options,
                                      report, message));
        CHECK(!message.empty());
        for (std::size_t i = 0; i < 5; ++i) {
            CHECK(testutil::Read(fixture.patch.TargetPath(i)) == fixture.patch.before[i]);
            CHECK(!testutil::Exists(fixture.Sibling(i)));
            CHECK(!testutil::Exists(fixture.Slot(i)));
        }
        CHECK(!blueward::HasInstallState(fixture.state));
        CHECK(IndexEntries(fixture.state) == 0);
    }
    {
        // A managed install holds the previous translation's output, which is not the delta base:
        // the plan switches to patch.fallback, and the delta path itself refuses with E_DELTA_BASE.
        Fixture fixture;
        CHECK_MSG(fixture.BuildDelta(L"install-delta-managed"), fixture.error);
        CHECK(fixture.Install());

        blueward::InstallPlan plan;
        CHECK(blueward::BuildPlan(fixture.patch.manifest, fixture.patch.gameDir, plan, fixture.error));
        for (blueward::ResolvedFile& file : plan.files) file.sha256 = std::string(64, 'f');
        std::wstring detail;
        std::string code;
        bool managed = false;
        CHECK(blueward::CheckBefore(plan, fixture.state, detail, &code, &managed) == blueward::GateResult::Ok);
        CHECK(managed);
        blueward::InstallReport report;
        std::wstring message;
        CHECK(!blueward::ApplyInstall(plan, fixture.patch.zipPath, fixture.staging, fixture.state, fixture.backups, Options(), report,
                                      message));
        CHECK_MSG(report.code == "E_DELTA_BASE", report.code);
        CHECK(message == blueward::msg::FromUtf8(blueward::msg::kDeltaNeedsFull));
        for (std::size_t i = 0; i < 5; ++i) CHECK(testutil::Read(fixture.patch.TargetPath(i)) == fixture.patch.after[i]);

        std::string selectError;
        CHECK(blueward::SelectFullPatch(plan, selectError));
        CHECK(!plan.deltaArchive);
        CHECK(plan.archiveUrl == fixture.patch.manifest.patch.fallback.url);
        CHECK(plan.zipSha256 == fixture.patch.manifest.patch.fallback.sha256);
        CHECK(plan.zipSize == fixture.patch.manifest.patch.fallback.size);
        selectError.clear();
        CHECK(blueward::SelectFullPatch(plan, selectError));  // already full: a no-op
        CHECK(plan.zipSha256 == fixture.patch.manifest.patch.fallback.sha256);
    }
    {
        // The fallback archive installs the same patch whole, even though the entries carry delta
        // metadata. This is the path a managed re-install takes.
        Fixture fixture;
        CHECK_MSG(fixture.BuildDelta(L"install-delta-fallback"), fixture.error);
        std::string selectError;
        CHECK(blueward::SelectFullPatch(fixture.plan, selectError));
        CHECK(fixture.plan.archiveUrl == fixture.patch.manifest.patch.fallback.url);
        CHECK(fixture.plan.zipSize == fixture.patch.manifest.patch.fallback.size);
        CHECK(fixture.plan.zipSha256 == fixture.patch.manifest.patch.fallback.sha256);
        blueward::InstallReport report;
        std::wstring message;
        CHECK_MSG(blueward::ApplyInstall(fixture.plan, fixture.patch.fullZipPath, fixture.staging, fixture.state, fixture.backups,
                                         Options(), report, message),
                  blueward::Narrow(message));
        for (std::size_t i = 0; i < 5; ++i) CHECK(testutil::Read(fixture.patch.TargetPath(i)) == fixture.patch.after[i]);
    }
    {
        // Without a fallback a schema-2 plan cannot be switched; the caller gets a typed failure.
        blueward::InstallPlan plan;
        plan.deltaArchive = true;
        std::string error;
        CHECK(!blueward::SelectFullPatch(plan, error));
        CHECK(plan.errorCode == "E_MANIFEST_SCHEMA");
        CHECK(!error.empty());
    }
    {
        // Item 9: installing over a previous translation snapshots that version into
        // originals\prev\<version> and records it as `previous`; the vanilla set is not duplicated.
        Fixture fixture;
        CHECK_MSG(fixture.Build(L"previous-snapshot"), fixture.error);
        CHECK(fixture.Install());
        CHECK(!blueward::PreviousAvailable(fixture.patch.gameDir, fixture.state));

        Version v2;
        std::string makeError;
        CHECK_MSG(MakeVersion(fixture, "2026.11.28-1", 'b', v2, makeError), makeError);
        std::wstring message;
        std::string code;
        CHECK_MSG(InstallVersion(fixture, v2, message, &code), blueward::Narrow(message));
        CHECK(code.empty());

        std::string installed;
        CHECK(blueward::InstalledVersion(fixture.state, installed));
        CHECK(installed == "2026.11.28-1");
        {
            std::string bytes;
            blueward::Json document;
            std::string jsonError;
            CHECK(blueward::ReadFileBytes(blueward::InstallStatePath(fixture.state), bytes));
            CHECK(blueward::ParseJson(bytes, document, jsonError));
            const blueward::Json* previous = document.Find("previous");
            CHECK(previous && previous->isObject());
            if (previous && previous->isObject()) {
                const blueward::Json* version = previous->Find("version");
                const blueward::Json* revision = previous->Find("revision");
                const blueward::Json* dir = previous->Find("snapshot_dir");
                const blueward::Json* files = previous->Find("files");
                CHECK(version && version->isString() && version->asString() == "2026.11.27-1");
                CHECK(revision && revision->isString() && revision->asString() == "3219598");
                CHECK(dir && dir->isString() && dir->asString() == "prev\\2026.11.27-1");
                CHECK(files && files->isArray() && files->items().size() == 5);
                if (files && files->isArray() && files->items().size() == 5) {
                    const blueward::Json* first = files->items()[0].Find("sha256");
                    const blueward::Json* firstSize = files->items()[0].Find("size");
                    CHECK(first && first->isString() && first->asString() == testutil::Hash(testgame::AfterBody(0)));
                    CHECK(firstSize && firstSize->isInteger() &&
                          static_cast<std::uint64_t>(firstSize->asInt()) == testgame::AfterBody(0).size());
                }
            }
        }
        const std::wstring snapshot = fixture.state + L"\\originals\\prev\\2026.11.27-1";
        for (std::size_t i = 0; i < 5; ++i) {
            const std::wstring file = snapshot + L"\\" + blueward::BaseName(fixture.patch.TargetPath(i));
            CHECK(testutil::Exists(file));
            CHECK(testutil::Read(file) == testgame::AfterBody(i));
            CHECK(testutil::Read(fixture.Slot(i)) == fixture.patch.before[i]);
            CHECK(testutil::Read(fixture.patch.TargetPath(i)) == v2.after[i]);
        }
        CHECK(IndexEntries(fixture.state) == 5);
        std::string previousVersion;
        CHECK(blueward::PreviousAvailable(fixture.patch.gameDir, fixture.state, &previousVersion));
        CHECK(previousVersion == "2026.11.27-1");
    }
    {
        // Item 9: the previous version comes back by hash, the left version becomes the new
        // `previous` so the action can be undone, and vanilla still restores through its own path.
        Fixture fixture;
        CHECK_MSG(fixture.Build(L"previous-restore"), fixture.error);
        CHECK(fixture.Install());
        Version v2;
        std::string makeError;
        CHECK_MSG(MakeVersion(fixture, "2026.11.28-1", 'b', v2, makeError), makeError);
        std::wstring message;
        CHECK_MSG(InstallVersion(fixture, v2, message), blueward::Narrow(message));

        blueward::InstallOptions options = Options();
        std::string code;
        message.clear();
        CHECK_MSG(blueward::RestorePreviousVersion(fixture.patch.gameDir, fixture.state, fixture.backups, options, message, &code),
                  blueward::Narrow(message));
        CHECK(code.empty());
        CHECK(message == blueward::msg::PreviousRestored(L"2026.11.27-1"));
        for (std::size_t i = 0; i < 5; ++i) CHECK(testutil::Read(fixture.patch.TargetPath(i)) == testgame::AfterBody(i));
        std::string installed;
        CHECK(blueward::InstalledVersion(fixture.state, installed));
        CHECK(installed == "2026.11.27-1");
        std::string previousVersion;
        CHECK(blueward::PreviousAvailable(fixture.patch.gameDir, fixture.state, &previousVersion));
        CHECK(previousVersion == "2026.11.28-1");
        for (std::size_t i = 0; i < 5; ++i) {
            const std::wstring file = fixture.state + L"\\originals\\prev\\2026.11.28-1\\" +
                                      blueward::BaseName(fixture.patch.TargetPath(i));
            CHECK(testutil::Read(file) == v2.after[i]);
        }

        // Undo: back to the version that was just left.
        message.clear();
        code.clear();
        CHECK_MSG(blueward::RestorePreviousVersion(fixture.patch.gameDir, fixture.state, fixture.backups, options, message, &code),
                  blueward::Narrow(message));
        CHECK(code.empty());
        CHECK(message == blueward::msg::PreviousRestored(L"2026.11.28-1"));
        for (std::size_t i = 0; i < 5; ++i) CHECK(testutil::Read(fixture.patch.TargetPath(i)) == v2.after[i]);
        CHECK(blueward::InstalledVersion(fixture.state, installed));
        CHECK(installed == "2026.11.28-1");

        // Restoring the vanilla originals is unchanged and still uses the original index.
        message.clear();
        code.clear();
        CHECK_MSG(blueward::RestoreInstall(fixture.patch.gameDir, fixture.state, fixture.backups, [] { return false; }, message, &code),
                  blueward::Narrow(message));
        CHECK(code.empty());
        for (std::size_t i = 0; i < 5; ++i) CHECK(testutil::Read(fixture.patch.TargetPath(i)) == fixture.patch.before[i]);
        CHECK(IndexEntries(fixture.state) == 5);
    }
    {
        // Item 9: at most two snapshots stay on disk; the third install rotates the oldest out.
        Fixture fixture;
        CHECK_MSG(fixture.Build(L"previous-rotation"), fixture.error);
        CHECK(fixture.Install());
        const char* versions[] = {"2026.11.28-1", "2026.11.29-1", "2026.11.30-1"};
        const char fills[] = {'b', 'c', 'd'};
        for (int index = 0; index < 3; ++index) {
            Version version;
            std::string makeError;
            CHECK_MSG(MakeVersion(fixture, versions[index], fills[index], version, makeError), makeError);
            std::wstring message;
            CHECK_MSG(InstallVersion(fixture, version, message), blueward::Narrow(message));
            // The version installed by this operation is the translation that is now on disk.
            for (std::size_t i = 0; i < 5; ++i) CHECK(testutil::Read(fixture.patch.TargetPath(i)) == version.after[i]);
        }
        const std::wstring prev = fixture.state + L"\\originals\\prev";
        CHECK(blueward::DirExists(prev + L"\\2026.11.29-1"));
        CHECK(blueward::DirExists(prev + L"\\2026.11.28-1"));
        CHECK(!blueward::DirExists(prev + L"\\2026.11.27-1"));
        std::string previousVersion;
        CHECK(blueward::PreviousAvailable(fixture.patch.gameDir, fixture.state, &previousVersion));
        CHECK(previousVersion == "2026.11.29-1");
    }
    {
        // Item 9: a short snapshot is not offered; a same-size corruption is refused before the
        // first write, and the installed version is untouched.
        Fixture fixture;
        CHECK_MSG(fixture.Build(L"previous-corrupt"), fixture.error);
        CHECK(fixture.Install());
        Version v2;
        std::string makeError;
        CHECK_MSG(MakeVersion(fixture, "2026.11.28-1", 'b', v2, makeError), makeError);
        std::wstring message;
        CHECK_MSG(InstallVersion(fixture, v2, message), blueward::Narrow(message));

        const std::wstring broken = fixture.state + L"\\originals\\prev\\2026.11.27-1\\" +
                                    blueward::BaseName(fixture.patch.TargetPath(0));
        CHECK(testutil::Write(broken, testgame::AfterBody(0).substr(0, 100)));
        std::string previousVersion;
        CHECK(!blueward::PreviousAvailable(fixture.patch.gameDir, fixture.state, &previousVersion));
        CHECK(previousVersion.empty());
        CHECK(testutil::Write(broken, std::string(testgame::AfterBody(0).size(), 'x')));
        CHECK(blueward::PreviousAvailable(fixture.patch.gameDir, fixture.state));

        std::string code;
        message.clear();
        CHECK(!blueward::RestorePreviousVersion(fixture.patch.gameDir, fixture.state, fixture.backups, Options(), message, &code));
        CHECK_MSG(code == "E_PREVIOUS_SNAPSHOT", code);
        CHECK(message == blueward::msg::PreviousSnapshotBroken(blueward::BaseName(fixture.patch.TargetPath(0))));
        for (std::size_t i = 0; i < 5; ++i) CHECK(testutil::Read(fixture.patch.TargetPath(i)) == v2.after[i]);
        std::string installed;
        CHECK(blueward::InstalledVersion(fixture.state, installed));
        CHECK(installed == "2026.11.28-1");
        std::wstring journal;
        CHECK(!blueward::FindUnfinishedJournal(fixture.patch.gameDir, fixture.state, fixture.backups, journal));
        // Nothing was written, so the version being left was not snapshotted either.
        CHECK(!blueward::DirExists(fixture.state + L"\\originals\\prev\\2026.11.28-1"));
    }
    {
        // Item 9: a running game refuses the rollback before any write.
        Fixture fixture;
        CHECK_MSG(fixture.Build(L"previous-running"), fixture.error);
        CHECK(fixture.Install());
        Version v2;
        std::string makeError;
        CHECK_MSG(MakeVersion(fixture, "2026.11.28-1", 'b', v2, makeError), makeError);
        std::wstring message;
        CHECK_MSG(InstallVersion(fixture, v2, message), blueward::Narrow(message));

        std::string code;
        message.clear();
        CHECK(!blueward::RestorePreviousVersion(fixture.patch.gameDir, fixture.state, fixture.backups, Options(true), message, &code));
        CHECK(code == "E_GAME_RUNNING");
        CHECK(message == blueward::msg::FromUtf8(blueward::msg::kGameRunning));
        for (std::size_t i = 0; i < 5; ++i) CHECK(testutil::Read(fixture.patch.TargetPath(i)) == v2.after[i]);
        std::string installed;
        CHECK(blueward::InstalledVersion(fixture.state, installed));
        CHECK(installed == "2026.11.28-1");
    }
    {
        // Item 9: a failure mid-swap rolls every target back to the version being left and drops
        // the undo snapshot; the older snapshot and install.json stay untouched and a retry works.
        Fixture fixture;
        CHECK_MSG(fixture.Build(L"previous-rollback"), fixture.error);
        CHECK(fixture.Install());
        Version v2;
        std::string makeError;
        CHECK_MSG(MakeVersion(fixture, "2026.11.28-1", 'b', v2, makeError), makeError);
        std::wstring message;
        CHECK_MSG(InstallVersion(fixture, v2, message), blueward::Narrow(message));

        blueward::InstallOptions options = Options();
        options.failCommit = [](int index) { return index == 2; };
        std::string code;
        message.clear();
        CHECK(!blueward::RestorePreviousVersion(fixture.patch.gameDir, fixture.state, fixture.backups, options, message, &code));
        CHECK_MSG(code == "E_PREVIOUS_WRITE", code);
        for (std::size_t i = 0; i < 5; ++i) CHECK(testutil::Read(fixture.patch.TargetPath(i)) == v2.after[i]);
        std::string installed;
        CHECK(blueward::InstalledVersion(fixture.state, installed));
        CHECK(installed == "2026.11.28-1");
        CHECK(!blueward::DirExists(fixture.state + L"\\originals\\prev\\2026.11.28-1"));
        std::wstring journal;
        CHECK(!blueward::FindUnfinishedJournal(fixture.patch.gameDir, fixture.state, fixture.backups, journal));
        std::string previousVersion;
        CHECK(blueward::PreviousAvailable(fixture.patch.gameDir, fixture.state, &previousVersion));
        CHECK(previousVersion == "2026.11.27-1");

        message.clear();
        code.clear();
        CHECK_MSG(blueward::RestorePreviousVersion(fixture.patch.gameDir, fixture.state, fixture.backups, Options(), message, &code),
                  blueward::Narrow(message));
        CHECK(code.empty());
        for (std::size_t i = 0; i < 5; ++i) CHECK(testutil::Read(fixture.patch.TargetPath(i)) == testgame::AfterBody(i));
    }
    {
        // Regression for cross-revision upgrade (E_BACKUP_CREATE): after installing rev A, a game
        // update moves the local revision to rev B while a built-in/unchanged file still carries
        // rev A's translated bytes on disk and its vanilla original sits in originals\<revA>\.
        // Installing rev B's full patch must adopt the verified vanilla original into
        // originals\<revB>\ instead of copying the translated bytes from disk.
        Fixture fixture;
        CHECK_MSG(fixture.Build(L"cross-revision-adopt", L"3219598"), fixture.error);
        CHECK(fixture.Install());

        const std::wstring revB = L"3273853";
        const std::wstring oldManifest =
            fixture.patch.gameDir + L"\\AzurPromiliaJP_Data\\.res\\default_package\\ManifestFiles\\0release_default_package_3219598.bytes";
        const std::wstring oldHash =
            fixture.patch.gameDir + L"\\AzurPromiliaJP_Data\\.res\\default_package\\ManifestFiles\\0release_default_package_3219598.hash";
        const std::wstring newManifest =
            fixture.patch.gameDir + L"\\AzurPromiliaJP_Data\\.res\\default_package\\ManifestFiles\\0release_default_package_3273853.bytes";
        const std::wstring newHash =
            fixture.patch.gameDir + L"\\AzurPromiliaJP_Data\\.res\\default_package\\ManifestFiles\\0release_default_package_3273853.hash";
        blueward::RemoveFile(oldManifest);
        blueward::RemoveFile(oldHash);
        const std::string manifestBytes = testgame::DeltaManifestBytes("default_package", "3273853");
        std::string manifestMd5;
        CHECK(blueward::Md5String(manifestBytes, manifestMd5));
        CHECK(testutil::Write(newManifest, manifestBytes));
        CHECK(testutil::Write(newHash, manifestMd5));

        Version vB;
        std::string makeError;
        CHECK_MSG(MakeVersion(fixture, "2026.12.25-1", 'c', vB, makeError), makeError);
        vB.manifest.patch.resourceRevision = "3273853";

        // Confirm target 0 still holds rev A's translated bytes on disk, not vanilla.
        CHECK(testutil::Read(fixture.patch.TargetPath(0)) == testgame::AfterBody(0));

        std::wstring message;
        std::string code;
        CHECK_MSG(InstallVersion(fixture, vB, message, &code), blueward::Narrow(message));
        CHECK_MSG(code.empty(), code);

        // Verify rev B's backup slot holds the vanilla original, not rev A's translated bytes.
        std::wstring revBSlot;
        std::string slotErr;
        CHECK(blueward::OriginalsPath(fixture.state, "3273853", fixture.Target(0), revBSlot, slotErr));
        CHECK(testutil::Read(revBSlot) == testgame::BeforeBody(0));
        for (std::size_t i = 0; i < 5; ++i) CHECK(testutil::Read(fixture.patch.TargetPath(i)) == vB.after[i]);

        // Restore must bring back the exact vanilla originals.
        message.clear();
        code.clear();
        CHECK_MSG(blueward::RestoreInstall(fixture.patch.gameDir, fixture.state, fixture.backups, [] { return false; }, message, &code),
                  blueward::Narrow(message));
        CHECK(code.empty());
        for (std::size_t i = 0; i < 5; ++i) CHECK(testutil::Read(fixture.patch.TargetPath(i)) == testgame::BeforeBody(i));
    }
}
