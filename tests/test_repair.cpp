// Repair mode for an unknown payload, fixed by docs/CONTRACT-0.1.14.md:
// PatchInfo::repair, InstallPlan::repair, FindRepair, CheckBefore's repairable-Unknown code, and
// RepairFile. Every block is labelled:
//   [CONTRACT] - the rule is in docs/CONTRACT-0.1.14.md.
//   [DETAIL]   - regression or fixture sanity, not a new 0.1.14 contract rule.
//
// Real files live under %TEMP%. HTTP uses loopback::Server: real sockets, real Content-Length and
// Range handling. Atomic replacement is exercised through the real '.blueward-new' + ReplaceFileW
// path; the write-failure case holds a real file handle open with FILE_SHARE_READ and no delete
// sharing, so the replacement itself is refused by Windows.
//
// Multi-unknown is sequential by contract: CheckBefore stops at the first Unknown, RepairFile
// repairs one file, and the next CheckBefore sees the next blocker. There is no batch API; the
// multi-unknown block below asserts that one-by-one behaviour and that no install writes happen
// before a valid plan.

#include "check.h"
#include "helpers.h"
#include "loopback.h"
#include "synthetic.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <string>
#include <vector>

#include "app/headless.h"
#include "core/backup.h"
#include "core/fileio.h"
#include "core/http.h"
#include "core/installer.h"
#include "core/manifest.h"
#include "core/messages.h"
#include "core/text.h"
#include "core/zip.h"

namespace {

std::string RepairEntryJson(const blueward::PatchFile& file, const std::string& url) {
    return "{\"source\":\"" + file.source + "\",\"url\":\"" + url + "\",\"sha256\":\"" + file.beforeSha256 +
           "\",\"size\":" + std::to_string(file.beforeSize) + "}";
}

// testgame::SerializeManifest writes a pretty JSON object. The repair array is inserted under
// `patch`, immediately before `"files"`, exactly where the contract puts it.
std::string WithPatchRepair(const std::string& document, const std::string& array) {
    const std::string anchor = "    \"files\": [";
    const std::size_t at = document.find(anchor);
    if (at == std::string::npos) return {};
    std::string out = document;
    out.insert(at, "    \"repair\": [" + array + "],\n");
    return out;
}

struct Fixture {
    testgame::Synthetic patch;
    blueward::InstallPlan plan;
    std::wstring root, state, backups, staging;
    std::string error;

    bool Build(const std::wstring& name, const std::wstring& revision, bool withRepair,
               const std::string& urlBase, const std::vector<std::string>& repairSources = {}, std::size_t payloadCount = 5) {
        root = testutil::Path(name);
        if (!testgame::Build(root, revision, patch, error, payloadCount)) return false;
        state = root + L"\\state";
        backups = root + L"\\backups";
        staging = root + L"\\staging";
        blueward::MakeDirs(state);
        blueward::MakeDirs(backups);
        if (withRepair) {
            const std::string document = testutil::Read(root + L"\\manifest.json");
            std::string array;
            for (std::size_t i = 0; i < patch.manifest.patch.files.size(); ++i) {
                const blueward::PatchFile& file = patch.manifest.patch.files[i];
                if (!repairSources.empty() && std::find(repairSources.begin(), repairSources.end(), file.source) == repairSources.end())
                    continue;
                if (!array.empty()) array += ",";
                array += RepairEntryJson(file, urlBase + "/" + std::to_string(i) + ".r");
            }
            const std::string documentWithRepair = WithPatchRepair(document, array);
            if (documentWithRepair.empty()) {
                error = "the synthetic manifest has no files array";
                return false;
            }
            blueward::Manifest parsed;
            if (!blueward::ParseManifest(documentWithRepair, parsed, error)) return false;
            patch.manifest = parsed;
        }
        return blueward::BuildPlan(patch.manifest, patch.gameDir, plan, error);
    }

    const std::string& Target(std::size_t index) const { return patch.manifest.patch.files[index].target; }
    std::wstring TargetPath(std::size_t index) const { return patch.TargetPath(index); }
    std::wstring Slot(std::size_t index) const {
        std::wstring slot;
        std::string why;
        blueward::OriginalsPath(state, patch.manifest.patch.resourceRevision, Target(index), slot, why);
        return slot;
    }
    std::wstring Temp(std::size_t index) const { return patch.TargetPath(index) + L".blueward-new"; }
    std::wstring SiblingApbak(std::size_t index) const { return patch.TargetPath(index) + L".apbak"; }

    std::string Foreign(std::size_t index) const {
        std::string bytes = patch.before[index];
        bytes[bytes.size() / 2] = static_cast<char>(bytes[bytes.size() / 2] ^ 0x5A);
        return bytes;
    }
    bool Damage(std::size_t index, const std::string& bytes) { return testgame::Damage(patch.gameDir, index, bytes); }
};

bool IndexHas(const std::wstring& state, const std::string& target) {
    std::vector<blueward::OriginalEntry> entries;
    blueward::ReadOriginalsIndex(state, entries);
    for (const blueward::OriginalEntry& entry : entries)
        if (_stricmp(entry.target.c_str(), target.c_str()) == 0) return true;
    return false;
}

bool HasSuffix(const std::wstring& dir, const std::wstring& suffix) {
    WIN32_FIND_DATAW data{};
    HANDLE find = FindFirstFileW((dir + L"\\*").c_str(), &data);
    if (find == INVALID_HANDLE_VALUE) return false;
    bool found = false;
    do {
        const std::wstring name = data.cFileName;
        if (name == L"." || name == L"..") continue;
        const std::wstring path = dir + L"\\" + name;
        if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            if (HasSuffix(path, suffix)) found = true;
        } else if (name.size() >= suffix.size() &&
                   _wcsicmp(name.substr(name.size() - suffix.size()).c_str(), suffix.c_str()) == 0) {
            found = true;
        }
        if (found) break;
    } while (FindNextFileW(find, &data));
    FindClose(find);
    return found;
}

bool HasAnyFile(const std::wstring& dir) {
    WIN32_FIND_DATAW data{};
    HANDLE find = FindFirstFileW((dir + L"\\*").c_str(), &data);
    if (find == INVALID_HANDLE_VALUE) return false;
    bool found = false;
    do {
        const std::wstring name = data.cFileName;
        if (name == L"." || name == L"..") continue;
        const std::wstring path = dir + L"\\" + name;
        if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            if (HasAnyFile(path)) found = true;
        } else {
            found = true;
        }
        if (found) break;
    } while (FindNextFileW(find, &data));
    FindClose(find);
    return found;
}

blueward::InstallOptions NotRunning() {
    blueward::InstallOptions options;
    options.gameRunning = [] { return false; };
    return options;
}

// Serves the pristine bytes for the source index in the path, or a damaged variant.
enum class ServeMode { Pristine, CorruptSameSize, Short, Missing };

loopback::Reply ServeRepair(const loopback::Request& request, const Fixture& fixture, ServeMode mode) {
    for (std::size_t i = 0; i < fixture.patch.before.size(); ++i) {
        if (request.Path() != "/repair/" + std::to_string(i) + ".r") continue;
        if (mode == ServeMode::Missing) {
            loopback::Reply reply;
            reply.status = 404;
            return reply;
        }
        std::string body = fixture.patch.before[i];
        if (mode == ServeMode::CorruptSameSize) {
            body[body.size() / 2] = static_cast<char>(body[body.size() / 2] ^ 0x5A);
        } else if (mode == ServeMode::Short && !body.empty()) {
            body.resize(body.size() - 1);
        }
        return loopback::ServeBytes(request, body);
    }
    loopback::Reply reply;
    reply.status = 404;
    return reply;
}

// A valid gzip member with stored DEFLATE blocks; corruptCrc/corruptSize poison the trailer.
std::string GzipStoredBytes(const std::string& data, bool corruptCrc = false, bool corruptSize = false) {
    std::string out;
    out.push_back('\x1f');
    out.push_back('\x8b');
    out.push_back('\x08');
    out.push_back('\x00');
    out.append(4, '\0');
    out.push_back('\x00');
    out.push_back('\x03');
    if (data.empty()) {
        out.push_back('\x01');
        out.append(4, '\0');
        out[out.size() - 1] = '\xff';
        out[out.size() - 2] = '\xff';
        out.push_back('\xff');
        out.push_back('\xff');
    }
    for (std::size_t at = 0; at < data.size();) {
        const std::size_t chunk = std::min<std::size_t>(65535, data.size() - at);
        const bool final = at + chunk >= data.size();
        out.push_back(static_cast<char>(final ? 0x01 : 0x00));
        const std::uint16_t len = static_cast<std::uint16_t>(chunk);
        const std::uint16_t nlen = static_cast<std::uint16_t>(~len);
        out.push_back(static_cast<char>(len & 0xFF));
        out.push_back(static_cast<char>((len >> 8) & 0xFF));
        out.push_back(static_cast<char>(nlen & 0xFF));
        out.push_back(static_cast<char>((nlen >> 8) & 0xFF));
        out.append(data, at, chunk);
        at += chunk;
    }
    std::uint32_t crc = blueward::Crc32(data.data(), data.size());
    if (corruptCrc) crc ^= 1u;
    std::uint32_t size = static_cast<std::uint32_t>(data.size());
    if (corruptSize) size ^= 1u;
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<char>((crc >> (8 * i)) & 0xFF));
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<char>((size >> (8 * i)) & 0xFF));
    return out;
}

}  // namespace

void RunRepairTests() {
    {
        // [CONTRACT] PatchInfo::repair reaches InstallPlan::repair; FindRepair is exact by
        // source and returns nullptr for a source that is not in the plan.
        loopback::Server server([](const loopback::Request&) {
            loopback::Reply reply;
            reply.status = 404;
            return reply;
        });
        Fixture fixture;
        const std::vector<std::string> all = {testgame::SourceName(0), testgame::SourceName(1), testgame::SourceName(2),
                                              testgame::SourceName(3), testgame::SourceName(4)};
        CHECK_MSG(fixture.Build(L"repair-plan", L"3219598", true, server.Url("/repair"), all), fixture.error);
        CHECK(fixture.patch.manifest.patch.repair.size() == 5);
        if (!fixture.patch.manifest.patch.repair.empty()) {
            CHECK(fixture.patch.manifest.patch.repair[0].source == fixture.patch.manifest.patch.files[0].source);
            CHECK(fixture.patch.manifest.patch.repair[0].sha256 == fixture.patch.manifest.patch.files[0].beforeSha256);
        }
        CHECK(fixture.plan.repair.size() == 5);
        const blueward::RepairEntry* entry = blueward::FindRepair(fixture.plan, fixture.plan.files[0].source);
        CHECK(entry != nullptr);
        if (entry) {
            CHECK(entry->source == fixture.patch.manifest.patch.files[0].source);
            CHECK(entry->url == server.Url("/repair") + "/0.r");
            CHECK(entry->sha256 == fixture.patch.manifest.patch.files[0].beforeSha256);
            CHECK(entry->size == fixture.patch.manifest.patch.files[0].beforeSize);
        }
        CHECK(blueward::FindRepair(fixture.plan, "not-a-source.r") == nullptr);

        Fixture plain;
        CHECK_MSG(plain.Build(L"repair-plan-empty", L"3219598", false, server.Url("/repair")), plain.error);
        CHECK(plain.patch.manifest.patch.repair.empty());
        CHECK(plain.plan.repair.empty());
        CHECK(blueward::FindRepair(plain.plan, plain.plan.files[0].source) == nullptr);
    }
    {
        // [CONTRACT] Unknown + FindRepair -> NeedsRestore, the repairable code, and the exact
        // "Нажмите „Скачать оригинал“." sentence. Nothing is written by the gate.
        Fixture fixture;
        CHECK_MSG(fixture.Build(L"repair-gate-repairable", L"3219598", true, "http://127.0.0.1:9/repair"), fixture.error);
        const std::string foreign = fixture.Foreign(1);
        CHECK(fixture.Damage(1, foreign));
        std::wstring detail;
        std::string code;
        bool managed = false;
        std::vector<blueward::TargetState> states;
        CHECK(blueward::CheckBefore(fixture.plan, fixture.state, detail, &code, &managed, &states) ==
              blueward::GateResult::NeedsRestore);
        const std::wstring name = blueward::BaseName(fixture.TargetPath(1));
        CHECK(code == "E_VERSION_BEFORE_REPAIRABLE");
        CHECK_MSG(detail == L"Файл " + name + L" изменён неизвестным образом. Нажмите „Скачать оригинал“.",
                  blueward::Narrow(detail));
        CHECK(states.size() >= 2 && states[1] == blueward::TargetState::Unknown);
        CHECK(testutil::Read(fixture.TargetPath(1)) == foreign);
        CHECK(!testutil::Exists(fixture.Slot(1)));
        CHECK(!testutil::Exists(fixture.Temp(1)));
        CHECK(!testutil::Exists(blueward::InstallStatePath(fixture.state)));
    }
    {
        // [DETAIL] Regression for the install classification requested with this TDD step: an
        // all-after tree is already installed even when install.json and every .apbak are gone.
        // The mixed, previous-from-install.json and unknown cases are covered by
        // tests/test_installer.cpp (install-after-mixed, install-after-previous, gate-mismatch).
        Fixture fixture;
        CHECK_MSG(fixture.Build(L"repair-classification-after", L"3219598", false, "http://127.0.0.1:9/repair"), fixture.error);
        blueward::InstallReport first;
        std::wstring firstMessage;
        CHECK_MSG(blueward::ApplyInstall(fixture.plan, fixture.patch.zipPath, fixture.staging, fixture.state, fixture.backups,
                                         NotRunning(), first, firstMessage),
                  blueward::Narrow(firstMessage));
        CHECK(blueward::HasInstallState(fixture.state));
        CHECK(blueward::RemoveFile(blueward::InstallStatePath(fixture.state)));
        for (std::size_t i = 0; i < fixture.plan.files.size(); ++i) CHECK(blueward::RemoveFile(fixture.Slot(i)));

        std::wstring detail;
        std::string code;
        std::vector<blueward::TargetState> states;
        CHECK(blueward::CheckBefore(fixture.plan, fixture.state, detail, &code, nullptr, &states) ==
              blueward::GateResult::AlreadyInstalled);
        CHECK(code.empty());
        CHECK(states.size() == 5);
        for (const blueward::TargetState state : states) CHECK(state == blueward::TargetState::After);
        CHECK(!blueward::HasInstallState(fixture.state));

        blueward::InstallReport again;
        std::wstring againMessage;
        CHECK_MSG(blueward::ApplyInstall(fixture.plan, fixture.patch.zipPath, fixture.staging, fixture.state, fixture.backups,
                                         NotRunning(), again, againMessage),
                  blueward::Narrow(againMessage));
        CHECK(again.alreadyCurrent);
        CHECK(again.installed == 5);
        CHECK(again.code.empty());
        CHECK(againMessage == blueward::msg::FromUtf8(blueward::msg::kAlreadyInstalled));
        CHECK(!blueward::HasInstallState(fixture.state));
        for (std::size_t i = 0; i < fixture.plan.files.size(); ++i)
            CHECK(testutil::Read(fixture.TargetPath(i)) == fixture.patch.after[i]);
    }
    {
        // [CONTRACT] Unknown without a repair entry keeps the old sentence and E_VERSION_BEFORE.
        Fixture fixture;
        CHECK_MSG(fixture.Build(L"repair-gate-plain", L"3219598", false, "http://127.0.0.1:9/repair"), fixture.error);
        const std::string foreign = fixture.Foreign(1);
        CHECK(fixture.Damage(1, foreign));
        std::wstring detail;
        std::string code;
        std::vector<blueward::TargetState> states;
        CHECK(blueward::CheckBefore(fixture.plan, fixture.state, detail, &code, nullptr, &states) ==
              blueward::GateResult::NeedsRestore);
        const std::wstring name = blueward::BaseName(fixture.TargetPath(1));
        CHECK(code == "E_VERSION_BEFORE");
        CHECK_MSG(detail == blueward::msg::GateDetailForeign(name), blueward::Narrow(detail));
        CHECK(detail.find(L"Скачать оригинал") == std::wstring::npos);
        CHECK(states.size() >= 2 && states[1] == blueward::TargetState::Unknown);
        CHECK(testutil::Read(fixture.TargetPath(1)) == foreign);
        CHECK(!testutil::Exists(fixture.Slot(1)));
        CHECK(!testutil::Exists(fixture.Temp(1)));
    }
    {
        // [CONTRACT] RepairFile without a matching entry returns E_REPAIR_NONE and does not touch
        // the target, the state folder or the network.
        Fixture fixture;
        CHECK_MSG(fixture.Build(L"repair-none", L"3219598", false, "http://127.0.0.1:9/repair"), fixture.error);
        const std::string foreign = fixture.Foreign(1);
        CHECK(fixture.Damage(1, foreign));
        loopback::Server server([](const loopback::Request&) {
            loopback::Reply reply;
            reply.status = 404;
            return reply;
        });
        blueward::WinHttpClient http;
        std::atomic<bool> cancel{false};
        std::wstring message;
        std::string code;
        CHECK(!blueward::RepairFile(fixture.plan, fixture.plan.files[1], fixture.state, fixture.backups, http, {}, cancel,
                                    message, &code, NotRunning().gameRunning));
        CHECK(code == "E_REPAIR_NONE");
        CHECK(!message.empty());
        CHECK(server.Count() == 0);
        CHECK(testutil::Read(fixture.TargetPath(1)) == foreign);
        CHECK(!testutil::Exists(fixture.Slot(1)));
        CHECK(!testutil::Exists(fixture.Temp(1)));
        CHECK(!IndexHas(fixture.state, fixture.Target(1)));
        CHECK(!HasAnyFile(fixture.state));
    }
    {
        // [CONTRACT] A matching entry downloads the pristine file, verifies before_sha256,
        // stores the downloaded pristine file at originals\<revision>\<basename>.apbak (never the
        // unknown target bytes), indexes it, and atomically replaces the target. The progress
        // phases are "repairing"/"verifying".
        Fixture fixture;
        std::string mode = "pristine";
        loopback::Server server([&](const loopback::Request& request) {
            return ServeRepair(request, fixture, mode == "pristine" ? ServeMode::Pristine : ServeMode::Missing);
        });
        const std::vector<std::string> all = {testgame::SourceName(0), testgame::SourceName(1), testgame::SourceName(2),
                                              testgame::SourceName(3), testgame::SourceName(4)};
        CHECK_MSG(fixture.Build(L"repair-success", L"3219598", true, server.Url("/repair"), all), fixture.error);
        const std::string foreign = fixture.Foreign(1);
        CHECK(fixture.Damage(1, foreign));
        blueward::WinHttpClient http;
        std::atomic<bool> cancel{false};
        std::wstring message;
        std::string code;
        std::vector<std::string> phases;
        CHECK_MSG(blueward::RepairFile(fixture.plan, fixture.plan.files[1], fixture.state, fixture.backups, http,
                                       [&](const char* phase, std::uint64_t, std::uint64_t) {
                                           phases.push_back(phase);
                                           return true;
                                       },
                                       cancel, message, &code, NotRunning().gameRunning),
                  blueward::Narrow(message));
        CHECK(code.empty());
        CHECK(!message.empty());
        CHECK(server.Count() >= 1);
        CHECK(testutil::Read(fixture.TargetPath(1)) == fixture.patch.before[1]);
        CHECK(testutil::HashFile(fixture.TargetPath(1)) == fixture.patch.manifest.patch.files[1].beforeSha256);
        CHECK(testutil::Exists(fixture.Slot(1)));
        CHECK(testutil::Read(fixture.Slot(1)) == fixture.patch.before[1]);
        CHECK(testutil::HashFile(fixture.Slot(1)) == fixture.patch.manifest.patch.files[1].beforeSha256);
        CHECK(testutil::Read(fixture.Slot(1)) != foreign);
        CHECK(IndexHas(fixture.state, fixture.Target(1)));
        CHECK(!testutil::Exists(fixture.Temp(1)));
        bool repairing = false;
        bool verifying = false;
        for (const std::string& phase : phases) {
            if (phase == "repairing") repairing = true;
            if (phase == "verifying") verifying = true;
        }
        CHECK(repairing);
        CHECK(verifying);
    }
    {
        // [CONTRACT] The .apbak created by a successful repair is the downloaded verified
        // pristine original (file.beforeSha256), never the unknown bytes. The following install
        // therefore sees a matching backup and must not report E_BACKUP_CONFLICT.
        Fixture fixture;
        loopback::Server server([&](const loopback::Request& request) { return ServeRepair(request, fixture, ServeMode::Pristine); });
        const std::vector<std::string> all = {testgame::SourceName(0), testgame::SourceName(1), testgame::SourceName(2),
                                              testgame::SourceName(3), testgame::SourceName(4)};
        CHECK_MSG(fixture.Build(L"repair-apbak-pristine", L"3219598", true, server.Url("/repair"), all), fixture.error);
        const std::string foreign = fixture.Foreign(1);
        CHECK(fixture.Damage(1, foreign));
        blueward::WinHttpClient http;
        std::atomic<bool> cancel{false};
        std::wstring message;
        std::string code;
        CHECK_MSG(blueward::RepairFile(fixture.plan, fixture.plan.files[1], fixture.state, fixture.backups, http, {}, cancel,
                                       message, &code, NotRunning().gameRunning),
                  blueward::Narrow(message));
        CHECK(code.empty());
        CHECK(testutil::Read(fixture.Slot(1)) == fixture.patch.before[1]);
        CHECK(testutil::HashFile(fixture.Slot(1)) == fixture.patch.manifest.patch.files[1].beforeSha256);
        CHECK(testutil::Read(fixture.Slot(1)) != foreign);
        CHECK(IndexHas(fixture.state, fixture.Target(1)));

        blueward::InstallReport report;
        std::wstring installMessage;
        CHECK_MSG(blueward::ApplyInstall(fixture.plan, fixture.patch.zipPath, fixture.staging, fixture.state, fixture.backups,
                                         NotRunning(), report, installMessage),
                  blueward::Narrow(installMessage));
        CHECK(report.code.empty());
        CHECK(report.code != "E_BACKUP_CONFLICT");
        CHECK(testutil::Read(fixture.TargetPath(1)) == fixture.patch.after[1]);
        CHECK(blueward::HasInstallState(fixture.state));
    }
    {
        // [CONTRACT] A successful repair leaves the target AND the .apbak at the pristine
        // before identity, so the normal install may proceed without E_BACKUP_CONFLICT. This is
        // the same state CheckBefore accepts as Before; the install then writes the patched
        // payloads.
        Fixture fixture;
        loopback::Server server([&](const loopback::Request& request) { return ServeRepair(request, fixture, ServeMode::Pristine); });
        const std::vector<std::string> all = {testgame::SourceName(0), testgame::SourceName(1), testgame::SourceName(2),
                                              testgame::SourceName(3), testgame::SourceName(4)};
        CHECK_MSG(fixture.Build(L"repair-then-install", L"3219598", true, server.Url("/repair"), all), fixture.error);
        const std::string foreign = fixture.Foreign(1);
        CHECK(fixture.Damage(1, foreign));
        blueward::WinHttpClient http;
        std::atomic<bool> cancel{false};
        std::wstring message;
        std::string code;
        CHECK_MSG(blueward::RepairFile(fixture.plan, fixture.plan.files[1], fixture.state, fixture.backups, http, {}, cancel,
                                       message, &code, NotRunning().gameRunning),
                  blueward::Narrow(message));
        CHECK(testutil::Read(fixture.Slot(1)) == fixture.patch.before[1]);
        CHECK(testutil::HashFile(fixture.Slot(1)) == fixture.patch.manifest.patch.files[1].beforeSha256);
        std::wstring detail;
        std::string gateCode;
        CHECK(blueward::CheckBefore(fixture.plan, fixture.state, detail, &gateCode) == blueward::GateResult::Ok);
        blueward::InstallReport report;
        std::wstring installMessage;
        CHECK_MSG(blueward::ApplyInstall(fixture.plan, fixture.patch.zipPath, fixture.staging, fixture.state, fixture.backups,
                                         NotRunning(), report, installMessage),
                  blueward::Narrow(installMessage));
        CHECK(report.code.empty());
        CHECK(testutil::Read(fixture.TargetPath(1)) == fixture.patch.after[1]);
        CHECK(blueward::HasInstallState(fixture.state));
    }
    {
        // [CONTRACT] A same-size download with the wrong SHA-256 is E_REPAIR_HASH. The temp is
        // deleted, the target stays exactly as it was, and no .apbak or index entry is created.
        Fixture fixture;
        loopback::Server server(
            [&](const loopback::Request& request) { return ServeRepair(request, fixture, ServeMode::CorruptSameSize); });
        const std::vector<std::string> all = {testgame::SourceName(0), testgame::SourceName(1), testgame::SourceName(2),
                                              testgame::SourceName(3), testgame::SourceName(4)};
        CHECK_MSG(fixture.Build(L"repair-hash", L"3219598", true, server.Url("/repair"), all), fixture.error);
        const std::string foreign = fixture.Foreign(1);
        CHECK(fixture.Damage(1, foreign));
        blueward::WinHttpClient http;
        std::atomic<bool> cancel{false};
        std::wstring message;
        std::string code;
        CHECK(!blueward::RepairFile(fixture.plan, fixture.plan.files[1], fixture.state, fixture.backups, http, {}, cancel,
                                    message, &code, NotRunning().gameRunning));
        CHECK(code == "E_REPAIR_HASH");
        CHECK(!message.empty());
        CHECK(testutil::Read(fixture.TargetPath(1)) == foreign);
        CHECK(!testutil::Exists(fixture.Slot(1)));
        CHECK(!testutil::Exists(fixture.SiblingApbak(1)));
        CHECK(!testutil::Exists(fixture.Temp(1)));
        CHECK(!IndexHas(fixture.state, fixture.Target(1)));
        CHECK(!HasAnyFile(fixture.state));
        CHECK(!HasSuffix(fixture.root, L".part"));
        CHECK(!HasSuffix(fixture.root, L".blueward-new"));
    }
    {
        // [CONTRACT] A short body is exactly E_REPAIR_SIZE; a wrong hash is exactly
        // E_REPAIR_HASH (the block above). The two codes are distinct in 0.1.14. The target and
        // the state folder stay untouched.
        Fixture fixture;
        loopback::Server server([&](const loopback::Request& request) { return ServeRepair(request, fixture, ServeMode::Short); });
        const std::vector<std::string> all = {testgame::SourceName(0), testgame::SourceName(1), testgame::SourceName(2),
                                              testgame::SourceName(3), testgame::SourceName(4)};
        CHECK_MSG(fixture.Build(L"repair-size", L"3219598", true, server.Url("/repair"), all), fixture.error);
        const std::string foreign = fixture.Foreign(1);
        CHECK(fixture.Damage(1, foreign));
        blueward::WinHttpClient http;
        std::atomic<bool> cancel{false};
        std::wstring message;
        std::string code;
        CHECK(!blueward::RepairFile(fixture.plan, fixture.plan.files[1], fixture.state, fixture.backups, http, {}, cancel,
                                    message, &code, NotRunning().gameRunning));
        CHECK(code == "E_REPAIR_SIZE");
        CHECK(testutil::Read(fixture.TargetPath(1)) == foreign);
        CHECK(!testutil::Exists(fixture.Slot(1)));
        CHECK(!testutil::Exists(fixture.Temp(1)));
        CHECK(!HasAnyFile(fixture.state));
        CHECK(!HasSuffix(fixture.root, L".part"));
    }
    {
        // [CONTRACT] A 404 is E_REPAIR_DOWNLOAD; nothing is written.
        Fixture fixture;
        loopback::Server server([&](const loopback::Request& request) { return ServeRepair(request, fixture, ServeMode::Missing); });
        const std::vector<std::string> all = {testgame::SourceName(0), testgame::SourceName(1), testgame::SourceName(2),
                                              testgame::SourceName(3), testgame::SourceName(4)};
        CHECK_MSG(fixture.Build(L"repair-download", L"3219598", true, server.Url("/repair"), all), fixture.error);
        const std::string foreign = fixture.Foreign(1);
        CHECK(fixture.Damage(1, foreign));
        blueward::WinHttpClient http;
        std::atomic<bool> cancel{false};
        std::wstring message;
        std::string code;
        CHECK(!blueward::RepairFile(fixture.plan, fixture.plan.files[1], fixture.state, fixture.backups, http, {}, cancel,
                                    message, &code, NotRunning().gameRunning));
        CHECK(code == "E_REPAIR_DOWNLOAD");
        CHECK(testutil::Read(fixture.TargetPath(1)) == foreign);
        CHECK(!testutil::Exists(fixture.Slot(1)));
        CHECK(!testutil::Exists(fixture.Temp(1)));
        CHECK(!HasAnyFile(fixture.state));
    }
    {
        // [CONTRACT] RepairFile revalidates the URL even when a hand-built plan is passed: a
        // foreign host, plain HTTP to GitHub, userinfo, a fragment or a non-.r/.bytes/.assets
        // asset is E_REPAIR_URL and never reaches the server.
        Fixture fixture;
        loopback::Server server([](const loopback::Request&) {
            loopback::Reply reply;
            reply.status = 404;
            return reply;
        });
        const std::vector<std::string> all = {testgame::SourceName(0), testgame::SourceName(1), testgame::SourceName(2),
                                              testgame::SourceName(3), testgame::SourceName(4)};
        CHECK_MSG(fixture.Build(L"repair-url", L"3219598", true, server.Url("/repair"), all), fixture.error);
        const std::string foreign = fixture.Foreign(1);
        CHECK(fixture.Damage(1, foreign));
        const char* badUrls[] = {
            "https://evil.example/repair/1.r",
            "http://github.com/nightfun-pixel/ap-launcher/releases/download/repair-3219598/1.r",
            "https://user:pass@github.com/nightfun-pixel/ap-launcher/releases/download/repair-3219598/1.r",
            "https://github.com/nightfun-pixel/ap-launcher/releases/download/repair-3219598/1.r#frag",
            "https://github.com/nightfun-pixel/ap-launcher/releases/download/repair-3219598/1.zip",
            "https://github.com/nightfun-pixel/ap-launcher/releases/download/repair-3219598/1",
            "https://github.com/nightfun-pixel/ap-launcher/releases/download/repair-3219598/../1.r",
        };
        for (const char* bad : badUrls) {
            blueward::InstallPlan plan = fixture.plan;
            for (blueward::RepairEntry& entry : plan.repair)
                if (entry.source == plan.files[1].source) entry.url = bad;
            server.Forget();
            blueward::WinHttpClient http;
            std::atomic<bool> cancel{false};
            std::wstring message;
            std::string code;
            CHECK(!blueward::RepairFile(plan, plan.files[1], fixture.state, fixture.backups, http, {}, cancel, message, &code, NotRunning().gameRunning));
            CHECK(code == "E_REPAIR_URL");
            CHECK(server.Count() == 0);
            CHECK(testutil::Read(fixture.TargetPath(1)) == foreign);
            CHECK(!testutil::Exists(fixture.Slot(1)));
            CHECK(!testutil::Exists(fixture.Temp(1)));
            CHECK(!HasAnyFile(fixture.state));
        }
    }
    {
        // [CONTRACT] Cancellation is honoured during the "repairing" phase. The target is not
        // written and no .apbak, index entry or replacement temp is left behind.
        Fixture fixture;
        loopback::Server server([&](const loopback::Request& request) { return ServeRepair(request, fixture, ServeMode::Pristine); });
        const std::vector<std::string> all = {testgame::SourceName(0), testgame::SourceName(1), testgame::SourceName(2),
                                              testgame::SourceName(3), testgame::SourceName(4)};
        CHECK_MSG(fixture.Build(L"repair-cancel", L"3219598", true, server.Url("/repair"), all), fixture.error);
        const std::string foreign = fixture.Foreign(1);
        CHECK(fixture.Damage(1, foreign));
        blueward::WinHttpClient http;
        std::atomic<bool> cancel{false};
        std::wstring message;
        std::string code;
        const bool ok = blueward::RepairFile(
            fixture.plan, fixture.plan.files[1], fixture.state, fixture.backups, http,
            [&](const char* phase, std::uint64_t, std::uint64_t) {
                if (std::string(phase) == "repairing") {
                    cancel = true;
                    return false;
                }
                return true;
            },
            cancel, message, &code, NotRunning().gameRunning);
        CHECK(!ok);
        CHECK(testutil::Read(fixture.TargetPath(1)) == foreign);
        CHECK(!testutil::Exists(fixture.Slot(1)));
        CHECK(!testutil::Exists(fixture.Temp(1)));
        CHECK(!IndexHas(fixture.state, fixture.Target(1)));
        CHECK(!HasAnyFile(fixture.state));
        CHECK(!HasSuffix(fixture.root, L".part"));
    }
    {
        // [CONTRACT] A real ReplaceFileW failure: the target is held open with FILE_SHARE_READ
        // and no delete sharing, so the rename/replace step is refused. The old bytes stay, no
        // .blueward-new temp survives, and the code is E_REPAIR_WRITE.
        Fixture fixture;
        loopback::Server server([&](const loopback::Request& request) { return ServeRepair(request, fixture, ServeMode::Pristine); });
        const std::vector<std::string> all = {testgame::SourceName(0), testgame::SourceName(1), testgame::SourceName(2),
                                              testgame::SourceName(3), testgame::SourceName(4)};
        CHECK_MSG(fixture.Build(L"repair-locked", L"3219598", true, server.Url("/repair"), all), fixture.error);
        const std::string foreign = fixture.Foreign(1);
        CHECK(fixture.Damage(1, foreign));
        HANDLE lock = CreateFileW(fixture.TargetPath(1).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
        CHECK(lock != INVALID_HANDLE_VALUE);
        blueward::WinHttpClient http;
        std::atomic<bool> cancel{false};
        std::wstring message;
        std::string code;
        CHECK(!blueward::RepairFile(fixture.plan, fixture.plan.files[1], fixture.state, fixture.backups, http, {}, cancel,
                                    message, &code, NotRunning().gameRunning));
        CHECK(code == "E_REPAIR_WRITE");
        if (lock != INVALID_HANDLE_VALUE) CloseHandle(lock);
        CHECK(testutil::Read(fixture.TargetPath(1)) == foreign);
        CHECK(!testutil::Exists(fixture.Temp(1)));
        CHECK(!testutil::Exists(blueward::InstallStatePath(fixture.state)));
        CHECK(!HasSuffix(fixture.root, L".blueward-new"));
    }
    {
        // [CONTRACT] Multi-unknown is handled one by one: one unknown has a repair entry, another
        // does not. The gate stops at the first Unknown, RepairFile repairs exactly the file it
        // is given, and the next gate sees the second blocker. No install write happens before a
        // valid plan; the non-repairable file cannot be repaired on its own.
        Fixture fixture;
        loopback::Server server([&](const loopback::Request& request) { return ServeRepair(request, fixture, ServeMode::Pristine); });
        const std::vector<std::string> onlyOne = {testgame::SourceName(1)};
        CHECK_MSG(fixture.Build(L"repair-multi", L"3219598", true, server.Url("/repair"), onlyOne), fixture.error);
        const std::string foreign1 = fixture.Foreign(1);
        const std::string foreign3 = fixture.Foreign(3);
        CHECK(fixture.Damage(1, foreign1));
        CHECK(fixture.Damage(3, foreign3));

        // Nothing was written before the gate produced a plan.
        CHECK(!blueward::HasInstallState(fixture.state));
        CHECK(!HasAnyFile(fixture.state));
        CHECK(!testutil::Exists(fixture.Slot(1)));
        CHECK(!testutil::Exists(fixture.Slot(3)));
        CHECK(!testutil::Exists(fixture.Temp(1)));
        CHECK(!testutil::Exists(fixture.Temp(3)));
        CHECK(!IndexHas(fixture.state, fixture.Target(1)));
        CHECK(!IndexHas(fixture.state, fixture.Target(3)));

        std::wstring detail;
        std::string code;
        std::vector<blueward::TargetState> states;
        CHECK(blueward::CheckBefore(fixture.plan, fixture.state, detail, &code, nullptr, &states) ==
              blueward::GateResult::NeedsRestore);
        CHECK(code == "E_VERSION_BEFORE_REPAIRABLE");
        CHECK(detail.find(blueward::BaseName(fixture.TargetPath(1))) != std::wstring::npos);
        CHECK(states.size() >= 2 && states[1] == blueward::TargetState::Unknown);

        // The non-repairable target cannot be repaired on its own, and the failed attempt does
        // not write anything.
        blueward::WinHttpClient http;
        std::atomic<bool> cancel{false};
        std::wstring message;
        std::string repairCode;
        CHECK(!blueward::RepairFile(fixture.plan, fixture.plan.files[3], fixture.state, fixture.backups, http, {}, cancel,
                                    message, &repairCode, NotRunning().gameRunning));
        CHECK(repairCode == "E_REPAIR_NONE");
        CHECK(testutil::Read(fixture.TargetPath(3)) == foreign3);
        CHECK(!testutil::Exists(fixture.Slot(3)));
        CHECK(!testutil::Exists(fixture.Temp(3)));
        CHECK(!blueward::HasInstallState(fixture.state));

        // Repair only the first target. The second one remains foreign and the install has not
        // started; the next gate sees the second target.
        repairCode.clear();
        message.clear();
        CHECK_MSG(blueward::RepairFile(fixture.plan, fixture.plan.files[1], fixture.state, fixture.backups, http, {}, cancel,
                                       message, &repairCode, NotRunning().gameRunning),
                  blueward::Narrow(message));
        CHECK(repairCode.empty());
        CHECK(testutil::Read(fixture.TargetPath(1)) == fixture.patch.before[1]);
        CHECK(testutil::Read(fixture.TargetPath(3)) == foreign3);
        CHECK(!blueward::HasInstallState(fixture.state));
        CHECK(!testutil::Exists(fixture.Slot(3)));
        CHECK(!testutil::Exists(fixture.Temp(3)));
        CHECK(!IndexHas(fixture.state, fixture.Target(3)));

        detail.clear();
        code.clear();
        states.clear();
        CHECK(blueward::CheckBefore(fixture.plan, fixture.state, detail, &code, nullptr, &states) ==
              blueward::GateResult::NeedsRestore);
        CHECK(code == "E_VERSION_BEFORE");
        CHECK(detail.find(blueward::BaseName(fixture.TargetPath(3))) != std::wstring::npos);
        CHECK(states.size() >= 4 && states[3] == blueward::TargetState::Unknown);
        CHECK(!blueward::HasInstallState(fixture.state));
        CHECK(!testutil::Exists(fixture.Slot(3)));
        CHECK(!testutil::Exists(fixture.Temp(3)));
    }
    {
        // [0.2.0] Full-scan CheckBeforeDetailed + cross-revision local original reuse +
        // RepairBatch + 1-click ApplyInstall: targets 1 and 2 recover from local originals without
        // downloading, targets 3 and 4 recover from remote server, then install completes.
        Fixture fixture;
        int remoteHits = 0;
        loopback::Server server([&](const loopback::Request& request) {
            ++remoteHits;
            return ServeRepair(request, fixture, ServeMode::Pristine);
        });
        const std::vector<std::string> remoteList = {testgame::SourceName(3), testgame::SourceName(4)};
        CHECK_MSG(fixture.Build(L"repair-batch-local", L"3219598", true, server.Url("/repair"), remoteList),
                  fixture.error);

        // Save target 1 clean original in an OLD revision slot inside originals/index.json,
        // and target 2 clean original as a sibling .apbak file, then damage targets 1..4.
        std::wstring oldSlot;
        std::string oldRel, err;
        CHECK(blueward::OriginalsPath(fixture.state, "3075915", fixture.Target(1), oldSlot, err));
        CHECK(blueward::OriginalsRelative("3075915", fixture.Target(1), oldRel, err));
        CHECK(blueward::MakeDirs(blueward::ParentDir(oldSlot)));
        CHECK(testutil::Write(oldSlot, fixture.patch.before[1]));
        blueward::OriginalEntry oldEntry;
        oldEntry.target = fixture.Target(1);
        oldEntry.stored = oldRel;
        oldEntry.beforeSha256 = fixture.patch.manifest.patch.files[1].beforeSha256;
        oldEntry.beforeSize = fixture.patch.manifest.patch.files[1].beforeSize;
        oldEntry.revision = "3075915";
        oldEntry.origin = "old-install";
        CHECK(blueward::UpsertOriginal(fixture.state, oldEntry, err));
        CHECK(testutil::Write(fixture.SiblingApbak(2), fixture.patch.before[2]));

        for (std::size_t idx : {1u, 2u, 3u, 4u}) CHECK(fixture.Damage(idx, fixture.Foreign(idx)));

        const blueward::GateSummary summary = blueward::CheckBeforeDetailed(fixture.plan, fixture.state);
        CHECK(summary.result == blueward::GateResult::NeedsRestore);
        CHECK(summary.code == "E_VERSION_BEFORE_REPAIRABLE");
        CHECK(summary.localBackupCount == 2);
        CHECK(summary.remoteRepairableCount == 2);
        CHECK(summary.nonRepairableCount == 0);
        CHECK(summary.beforeCount == 1);

        blueward::WinHttpClient http;
        std::atomic<bool> cancel{false};
        blueward::BatchRepairReport rep;
        std::wstring message;
        std::string repCode;
        CHECK_MSG(blueward::RepairBatch(fixture.plan, summary, fixture.state, fixture.backups, http, {}, cancel, rep,
                                        message, &repCode, NotRunning().gameRunning),
                  blueward::Narrow(message));
        CHECK(repCode.empty());
        CHECK(rep.localRestored == 2);
        CHECK(rep.remoteRepaired == 2);
        CHECK(remoteHits == 2);
        for (std::size_t idx : {1u, 2u, 3u, 4u})
            CHECK(testutil::Read(fixture.TargetPath(idx)) == fixture.patch.before[idx]);

        const blueward::GateSummary afterRepair = blueward::CheckBeforeDetailed(fixture.plan, fixture.state);
        CHECK(afterRepair.result == blueward::GateResult::Ok);
        blueward::InstallReport irep;
        CHECK_MSG(blueward::ApplyInstall(fixture.plan, fixture.patch.zipPath, fixture.staging, fixture.state, fixture.backups,
                                         NotRunning(), irep, message),
                  blueward::Narrow(message));
        CHECK(blueward::CheckAfter(fixture.plan));
    }
    {
        // [0.2.0] Headless --install-quiet runner exit codes: 2 (running), 3 (no patch), 0 (batch repair + install).
        Fixture fixture;
        std::string patchZipBytes;
        std::string manifestDoc;
        loopback::Server server([&](const loopback::Request& request) -> loopback::Reply {
            if (request.Path() == "/manifest.json") {
                return loopback::Reply{200, manifestDoc, {}, "application/json"};
            }
            if (request.Path() == "/patch.zip") {
                return loopback::Reply{200, patchZipBytes, {}, "application/zip"};
            }
            return ServeRepair(request, fixture, ServeMode::Pristine);
        });
        const std::vector<std::string> allSources = {testgame::SourceName(0), testgame::SourceName(1),
                                                     testgame::SourceName(2), testgame::SourceName(3),
                                                     testgame::SourceName(4)};
        CHECK_MSG(fixture.Build(L"headless-quiet", L"3219598", true, server.Url("/repair"), allSources),
                  fixture.error);
        patchZipBytes = testutil::Read(fixture.patch.zipPath);
        blueward::Manifest patchedManifest = fixture.patch.manifest;
        patchedManifest.patch.url = server.Url("/patch.zip");
        std::string repairArray;
        for (std::size_t i = 0; i < patchedManifest.patch.files.size(); ++i) {
            if (!repairArray.empty()) repairArray += ",";
            repairArray += RepairEntryJson(patchedManifest.patch.files[i], server.Url("/repair/") + std::to_string(i) + ".r");
        }
        manifestDoc = WithPatchRepair(testgame::SerializeManifest(patchedManifest), repairArray);

        blueward::HeadlessOptions opts;
        opts.gameDir = fixture.patch.gameDir;
        opts.stateDir = fixture.state;
        opts.backupsDir = fixture.backups;
        opts.stagingDir = fixture.staging;
        opts.downloadsDir = fixture.root + L"\\downloads";
        opts.feedUrl = server.Url("/manifest.json");
        blueward::WinHttpClient http;

        opts.gameRunning = [] { return true; };
        CHECK(blueward::RunInstallQuiet(opts, http).exitCode == 2);

        opts.gameRunning = [] { return false; };
        opts.launcherRunning = [] { return false; };
        // Unknown target triggers auto batch-repair -> install -> exit 0.
        CHECK(fixture.Damage(2, fixture.Foreign(2)));
        CHECK(blueward::RunInstallQuiet(opts, http).exitCode == 0);
        CHECK(blueward::CheckAfter(fixture.plan));
        // Second invocation sees AlreadyInstalled -> exit 0 cleanly.
        CHECK(blueward::RunInstallQuiet(opts, http).exitCode == 0);
    }
    {
        // [0.2.1] A manifest repair URL whose response is gzip without a Content-Encoding header is
        // detected by magic, decoded with miniz, bounded to before_size, checked by size then hash,
        // and written through the normal repair path.
        const std::string manifestPath = "/manifest/0release_default_package_35620693.bytes";
        Fixture fixture;
        const std::vector<std::string> onlyOne = {testgame::SourceName(1)};
        CHECK_MSG(fixture.Build(L"repair-gzip-success", L"3219598", true, "http://127.0.0.1:9/repair", onlyOne),
                  fixture.error);
        loopback::Server server([&](const loopback::Request& request) {
            loopback::Reply reply;
            if (request.Path() == manifestPath) {
                reply.contentType = "application/octet-stream";
                reply.body = GzipStoredBytes(fixture.patch.before[1]);
                return reply;
            }
            reply.status = 404;
            return reply;
        });
        CHECK(fixture.plan.repair.size() == 1);
        if (!fixture.plan.repair.empty()) fixture.plan.repair[0].url = server.Url(manifestPath);
        const std::string foreign = fixture.Foreign(1);
        CHECK(fixture.Damage(1, foreign));
        blueward::WinHttpClient http;
        std::atomic<bool> cancel{false};
        std::wstring message;
        std::string code;
        std::vector<std::string> phases;
        CHECK_MSG(blueward::RepairFile(fixture.plan, fixture.plan.files[1], fixture.state, fixture.backups, http,
                                       [&](const char* phase, std::uint64_t, std::uint64_t) {
                                           phases.push_back(phase);
                                           return true;
                                       },
                                       cancel, message, &code, NotRunning().gameRunning),
                  blueward::Narrow(message));
        CHECK(code.empty());
        CHECK(server.Count() == 1);
        if (server.Count() == 1) CHECK(server.Requests()[0].Path() == manifestPath);
        CHECK(testutil::Read(fixture.TargetPath(1)) == fixture.patch.before[1]);
        CHECK(testutil::Read(fixture.Slot(1)) == fixture.patch.before[1]);
        CHECK(IndexHas(fixture.state, fixture.Target(1)));
        CHECK(!testutil::Exists(fixture.Temp(1)));
        CHECK(!HasSuffix(fixture.root, L".part"));
        CHECK(!HasSuffix(fixture.root, L".decoded"));
        bool verifying = false;
        for (const std::string& phase : phases)
            if (phase == "verifying") verifying = true;
        CHECK(verifying);
    }
    {
        // [0.2.1] Only manifest repair URLs get gzip decoding. A gzip-looking body on another
        // repair URL stays raw and fails the manifest size check instead of being decoded.
        Fixture fixture;
        const std::vector<std::string> onlyOne = {testgame::SourceName(1)};
        CHECK_MSG(fixture.Build(L"repair-gzip-non-manifest", L"3219598", true, "http://127.0.0.1:9/repair", onlyOne),
                  fixture.error);
        const std::string path = "/legacy/1.r";
        loopback::Server server([&](const loopback::Request& request) {
            loopback::Reply reply;
            if (request.Path() == path) {
                reply.contentType = "application/octet-stream";
                reply.body = GzipStoredBytes(fixture.patch.before[1]);
                return reply;
            }
            reply.status = 404;
            return reply;
        });
        if (!fixture.plan.repair.empty()) fixture.plan.repair[0].url = server.Url(path);
        const std::string foreign = fixture.Foreign(1);
        CHECK(fixture.Damage(1, foreign));
        blueward::WinHttpClient http;
        std::atomic<bool> cancel{false};
        std::wstring message;
        std::string code;
        CHECK(!blueward::RepairFile(fixture.plan, fixture.plan.files[1], fixture.state, fixture.backups, http, {}, cancel,
                                    message, &code, NotRunning().gameRunning));
        CHECK(code == "E_REPAIR_SIZE");
        CHECK(server.Count() == 1);
        CHECK(testutil::Read(fixture.TargetPath(1)) == foreign);
        CHECK(!testutil::Exists(fixture.Slot(1)));
        CHECK(!testutil::Exists(fixture.Temp(1)));
        CHECK(!HasAnyFile(fixture.state));
        CHECK(!HasSuffix(fixture.root, L".part"));
        CHECK(!HasSuffix(fixture.root, L".decoded"));
    }
    {
        // [0.2.1] Gzip truncation, CRC/deflate corruption, an oversized output (bomb bound), a
        // short output and a wrong payload are all refused without touching the target or state.
        const char* expectedCodes[] = {"E_REPAIR_DOWNLOAD", "E_REPAIR_DOWNLOAD", "E_REPAIR_DOWNLOAD",
                                       "E_REPAIR_SIZE",     "E_REPAIR_SIZE",     "E_REPAIR_HASH"};
        const std::string manifestPath = "/manifest/0release_default_package_35620693.bytes";
        for (int mode = 0; mode < 6; ++mode) {
            Fixture fixture;
            const std::vector<std::string> onlyOne = {testgame::SourceName(1)};
            const std::wstring name = L"repair-gzip-refuse-" + std::to_wstring(mode);
            CHECK_MSG(fixture.Build(name, L"3219598", true, "http://127.0.0.1:9/repair", onlyOne), fixture.error);
            const std::string data = fixture.patch.before[1];
            std::string response;
            if (mode == 0) {
                response = GzipStoredBytes(data);
                response.resize(response.size() - 4);
            } else if (mode == 1) {
                response = GzipStoredBytes(data, true);
            } else if (mode == 2) {
                response = GzipStoredBytes(data);
                response[10] = 0x07;  // reserved DEFLATE block type
            } else if (mode == 3) {
                response = GzipStoredBytes(data + "overflow");
            } else if (mode == 4) {
                response = GzipStoredBytes(data.substr(0, data.size() - 1));
            } else {
                response = GzipStoredBytes(fixture.Foreign(1));
            }
            loopback::Server server([&](const loopback::Request& request) {
                loopback::Reply reply;
                if (request.Path() == manifestPath) {
                    reply.contentType = "application/octet-stream";
                    reply.body = response;
                    return reply;
                }
                reply.status = 404;
                return reply;
            });
            CHECK(fixture.plan.repair.size() == 1);
            if (!fixture.plan.repair.empty()) fixture.plan.repair[0].url = server.Url(manifestPath);
            const std::string foreign = fixture.Foreign(1);
            CHECK(fixture.Damage(1, foreign));
            blueward::WinHttpClient http;
            std::atomic<bool> cancel{false};
            std::wstring message;
            std::string code;
            CHECK(!blueward::RepairFile(fixture.plan, fixture.plan.files[1], fixture.state, fixture.backups, http, {}, cancel,
                                        message, &code, NotRunning().gameRunning));
            CHECK_MSG(code == expectedCodes[mode], code);
            CHECK(server.Count() == 1);
            CHECK(testutil::Read(fixture.TargetPath(1)) == foreign);
            CHECK(!testutil::Exists(fixture.Slot(1)));
            CHECK(!testutil::Exists(fixture.Temp(1)));
            CHECK(!IndexHas(fixture.state, fixture.Target(1)));
            CHECK(!HasAnyFile(fixture.state));
            CHECK(!HasSuffix(fixture.root, L".part"));
            CHECK(!HasSuffix(fixture.root, L".decoded"));
        }
    }
    {
        // [0.2.1] A corrupt gzip CDN/manifest attempt still falls back to the explicit legacy
        // repair URL, and a running game refuses before any HTTP request or write.
        const std::string manifestPath = "/manifest/0release_default_package_35620693.bytes";
        const std::string legacyPath = "/legacy/1.r";
        Fixture fallback;
        const std::vector<std::string> onlyOne = {testgame::SourceName(1)};
        CHECK_MSG(fallback.Build(L"repair-gzip-fallback", L"3219598", true, "http://127.0.0.1:9/repair", onlyOne),
                  fallback.error);
        blueward::RepairEntry legacy;
        if (!fallback.plan.repair.empty()) legacy = fallback.plan.repair[0];
        loopback::Server server([&](const loopback::Request& request) {
            loopback::Reply reply;
            if (request.Path() == manifestPath) {
                reply.contentType = "application/octet-stream";
                reply.body = GzipStoredBytes(fallback.patch.before[1], true);
                return reply;
            }
            if (request.Path() == legacyPath) {
                reply.contentType = "application/octet-stream";
                reply.body = fallback.patch.before[1];
                return reply;
            }
            reply.status = 404;
            return reply;
        });
        if (!fallback.plan.repair.empty()) fallback.plan.repair[0].url = server.Url(manifestPath);
        legacy.url = server.Url(legacyPath);
        fallback.plan.repair.push_back(legacy);
        const std::string foreign = fallback.Foreign(1);
        CHECK(fallback.Damage(1, foreign));
        blueward::WinHttpClient http;
        std::atomic<bool> cancel{false};
        std::wstring message;
        std::string code;
        CHECK_MSG(blueward::RepairFile(fallback.plan, fallback.plan.files[1], fallback.state, fallback.backups, http, {},
                                       cancel, message, &code, NotRunning().gameRunning),
                  blueward::Narrow(message));
        CHECK(code.empty());
        CHECK(server.Count() == 2);
        if (server.Count() == 2) {
            const std::vector<loopback::Request> requests = server.Requests();
            CHECK(requests[0].Path() == manifestPath);
            CHECK(requests[1].Path() == legacyPath);
        }
        CHECK(testutil::Read(fallback.TargetPath(1)) == fallback.patch.before[1]);
        CHECK(testutil::Read(fallback.Slot(1)) == fallback.patch.before[1]);
        CHECK(IndexHas(fallback.state, fallback.Target(1)));
        CHECK(!HasSuffix(fallback.root, L".part"));
        CHECK(!HasSuffix(fallback.root, L".decoded"));

        Fixture running;
        CHECK_MSG(running.Build(L"repair-gzip-running", L"3219598", true, "http://127.0.0.1:9/repair", onlyOne),
                  running.error);
        loopback::Server blocked([](const loopback::Request&) {
            loopback::Reply reply;
            reply.status = 404;
            return reply;
        });
        if (!running.plan.repair.empty()) running.plan.repair[0].url = blocked.Url(manifestPath);
        const std::string runningForeign = running.Foreign(1);
        CHECK(running.Damage(1, runningForeign));
        CHECK(!blueward::RepairFile(running.plan, running.plan.files[1], running.state, running.backups, http, {}, cancel,
                                    message, &code, [] { return true; }));
        CHECK(code == "E_GAME_RUNNING");
        CHECK(blocked.Count() == 0);
        CHECK(testutil::Read(running.TargetPath(1)) == runningForeign);
        CHECK(!testutil::Exists(running.Slot(1)));
        CHECK(!testutil::Exists(running.Temp(1)));
        CHECK(!HasAnyFile(running.state));
    }
}
