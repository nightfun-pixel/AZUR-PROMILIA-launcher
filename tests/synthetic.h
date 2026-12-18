#pragma once
// A fake AZUPRO_JP tree and a synthetic patch archive. Nothing here touches the installed game.
// The five target paths mirror game-inspect/3273853/targets-3273853.json; the bytes are invented.

#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

#include "core/download.h"
#include "core/fileio.h"
#include "core/installer.h"
#include "core/json.h"
#include "core/manifest.h"
#include "core/sha256.h"
#include "core/text.h"
#include "zipwrite.h"

namespace testgame {

inline const std::vector<std::string>& Sources() {
    static const std::vector<std::string> names = {"vstring.bytes", "table_data.bytes", "static-text.r", "startup.r", "onest-font.r"};
    return names;
}

// The five 3273853 targets from game-inspect/3273853/targets-3273853.json. Three bundle names moved
// from 3219598; startup.r and onest-font.r still resolve to the builtin files.
inline const std::vector<std::string>& Targets() {
    static const std::vector<std::string> targets = {
        "AzurPromiliaJP_Data/.res/raw_base_package/BundleFiles/heqmts9lcjdvbupu0x2wpg.r",
        "AzurPromiliaJP_Data/.res/raw_streaming_package/BundleFiles/5g1m5b4sbqlfalcxoaquw.r",
        "AzurPromiliaJP_Data/.res/default_package/BundleFiles/h3y7ujukwn9qbhoqhzkkg.r",
        "AzurPromiliaJP_Data/StreamingAssets/.res/static_package/6pq4a7hlp7zidu91dvvww.r",
        "AzurPromiliaJP_Data/StreamingAssets/.res/default_package/hqqoy0ojvzpggukcf5m85w.r",
    };
    return targets;
}

// Payloads beyond the legacy five get a unique synthetic source and target, so a fixture can grow
// to the 16-payload limit without touching the installed game.
inline std::string SourceName(std::size_t index) {
    if (index < Sources().size()) return Sources()[index];
    return "extra-" + std::to_string(index - Sources().size()) + ".bytes";
}

inline std::string TargetName(std::size_t index) {
    if (index < Targets().size()) return Targets()[index];
    return "AzurPromiliaJP_Data/.res/extra_package/BundleFiles/extra-payload-" + std::to_string(index - Targets().size()) + ".r";
}

inline std::wstring ToWideSlash(const std::string& relative) {
    std::wstring wide = blueward::Widen(relative);
    for (wchar_t& c : wide)
        if (c == L'/') c = L'\\';
    return wide;
}

inline std::wstring TargetPath(const std::wstring& gameDir, std::size_t index) {
    return gameDir + L"\\" + ToWideSlash(Targets()[index]);
}

inline bool MakeDirs(const std::wstring& path) { return blueward::MakeDirs(path); }

inline std::string BeforeBody(std::size_t index) {
    return "original-" + std::to_string(index) + "-" + std::string(2048 + index * 37, static_cast<char>('a' + index));
}

inline std::string AfterBody(std::size_t index) {
    return "patched-" + std::to_string(index) + "-" + std::string(4096 + index * 53, static_cast<char>('A' + index));
}

struct Synthetic {
    std::wstring root;
    std::wstring gameDir;
    std::wstring zipPath;      // the archive an install uses (delta for BuildDelta)
    std::wstring fullZipPath;  // the schema-2 fallback archive, when BuildDelta built one
    blueward::Manifest manifest;
    std::vector<std::string> before;
    std::vector<std::string> after;
    std::vector<std::wstring> targetPaths;

    const std::wstring& TargetPath(std::size_t index) const { return targetPaths[index]; }
};

// A valid zstd frame with one raw last block. It does not reference a dictionary, so it can be
// built without a compressor; the dictionary path is covered by tests/fixtures/delta-patch.zst.
// Single segment, 2-byte Frame_Content_Size (stored as size - 256), one last raw block.
inline std::string RawZstdFrame(const std::string& data) {
    const std::size_t size = data.size();
    if (size < 256 || size > 65791) return {};
    std::string frame("\x28\xB5\x2F\xFD", 4);
    frame.push_back(static_cast<char>(0x60));
    const std::uint16_t fcs = static_cast<std::uint16_t>(size - 256);
    frame.push_back(static_cast<char>(fcs & 0xFF));
    frame.push_back(static_cast<char>((fcs >> 8) & 0xFF));
    const std::uint32_t block = (static_cast<std::uint32_t>(size) << 3) | 1u;
    frame.push_back(static_cast<char>(block & 0xFF));
    frame.push_back(static_cast<char>((block >> 8) & 0xFF));
    frame.push_back(static_cast<char>((block >> 16) & 0xFF));
    frame += data;
    return frame;
}

inline std::string SerializeManifest(const blueward::Manifest& manifest) {
    blueward::Json files = blueward::Json::Array();
    for (const blueward::PatchFile& file : manifest.patch.files) {
        blueward::Json entry = blueward::Json::Object();
        entry.Set("source", blueward::Json::String(file.source));
        entry.Set("target", blueward::Json::String(file.target));
        entry.Set("before_sha256", blueward::Json::String(file.beforeSha256));
        entry.Set("before_size", blueward::Json::Int(static_cast<std::int64_t>(file.beforeSize)));
        entry.Set("sha256", blueward::Json::String(file.sha256));
        entry.Set("size", blueward::Json::Int(static_cast<std::int64_t>(file.size)));
        if (file.hasDelta) {
            blueward::Json delta = blueward::Json::Object();
            delta.Set("codec", blueward::Json::String(file.delta.codec));
            delta.Set("frame", blueward::Json::Int(file.delta.frame));
            delta.Set("sha256", blueward::Json::String(file.delta.sha256));
            delta.Set("size", blueward::Json::Int(static_cast<std::int64_t>(file.delta.size)));
            entry.Set("delta", std::move(delta));
        }
        files.Push(std::move(entry));
    }
    blueward::Json patch = blueward::Json::Object();
    patch.Set("version", blueward::Json::String(manifest.patch.version));
    patch.Set("game_version", blueward::Json::String(manifest.patch.gameVersion));
    patch.Set("resource_revision", blueward::Json::String(manifest.patch.resourceRevision));
    if (manifest.schema == 2) patch.Set("mode", blueward::Json::String("delta"));
    patch.Set("url", blueward::Json::String(manifest.patch.url));
    patch.Set("sha256", blueward::Json::String(manifest.patch.sha256));
    patch.Set("size", blueward::Json::Int(static_cast<std::int64_t>(manifest.patch.size)));
    if (manifest.schema == 2) {
        blueward::Json fallback = blueward::Json::Object();
        fallback.Set("url", blueward::Json::String(manifest.patch.fallback.url));
        fallback.Set("sha256", blueward::Json::String(manifest.patch.fallback.sha256));
        fallback.Set("size", blueward::Json::Int(static_cast<std::int64_t>(manifest.patch.fallback.size)));
        patch.Set("fallback", std::move(fallback));
    }
    patch.Set("files", std::move(files));
    blueward::Json launcher = blueward::Json::Object();
    launcher.Set("version", blueward::Json::String(manifest.launcher.version));
    launcher.Set("url", blueward::Json::String(manifest.launcher.url));
    launcher.Set("sha256", blueward::Json::String(manifest.launcher.sha256));
    launcher.Set("size", blueward::Json::Int(static_cast<std::int64_t>(manifest.launcher.size)));
    blueward::Json document = blueward::Json::Object();
    document.Set("schema", blueward::Json::Int(manifest.schema));
    document.Set("launcher", std::move(launcher));
    document.Set("patch", std::move(patch));
    return blueward::DumpJson(document);
}

// Builds <root>\AZUPRO_JP with the game marker, the version files and `payloadCount` original
// targets (5..600), plus <root>\patch.zip and a parsed manifest that describes them.
// `deferParse` is for the delta builder: a 29-payload document is schema 2, which cannot be
// written as schema 1, so BuildDelta fills the delta blocks and parses once at the end.
inline bool Build(const std::wstring& root, const std::wstring& revision, Synthetic& out, std::string& error,
                  std::size_t payloadCount = 5, bool deferParse = false) {
    out = {};
    if (payloadCount < blueward::kMinPayloads || payloadCount > blueward::kMaxPayloadsV2) {
        error = "the synthetic payload count is outside 5..600";
        return false;
    }
    out.root = root;
    out.gameDir = root + L"\\AZUPRO_JP";
    out.zipPath = root + L"\\patch.zip";
    const std::wstring data = out.gameDir + L"\\AzurPromiliaJP_Data";
    const std::wstring res = data + L"\\StreamingAssets\\.res";
    blueward::MakeDirs(res);
    {
        std::string writeError;
        if (!blueward::WriteFileAtomic(out.gameDir + L"\\AzurPromiliaJP.exe", std::string("MZ fake game"), writeError)) {
            error = writeError;
            return false;
        }
        blueward::WriteFileAtomic(out.gameDir + L"\\game-launcher-config.json", std::string("{\n  \"version\": \"1.0.2\"\n}\n"), writeError);
        blueward::WriteFileAtomic(out.gameDir + L"\\manifest.json", std::string("{\n  \"name\": \"AZUPRO_JP\",\n  \"version\": \"1.0.2\"\n}\n"),
                                  writeError);
    }
    // default/raw_base/raw_streaming carry the requested revision; static_package stays at the
    // built-in 3075915, exactly as a real 3219598 install does.
    const std::pair<const wchar_t*, std::wstring> packages[] = {
        {L"default_package", revision},
        {L"raw_base_package", revision},
        {L"raw_streaming_package", revision},
        {L"static_package", L"3075915"},
    };
    for (const auto& package : packages) {
        const std::wstring dir = res + L"\\" + package.first;
        blueward::MakeDirs(dir);
        const std::wstring stem = std::wstring(L"0release_") + package.first + L"_" + package.second;
        std::string writeError;
        if (!blueward::WriteFileAtomic(dir + L"\\" + stem + L".version", blueward::Narrow(package.second), writeError) ||
            !blueward::WriteFileAtomic(dir + L"\\" + stem + L".hash", std::string(32, '0'), writeError)) {
            error = writeError;
            return false;
        }
    }

    out.manifest.schema = 1;
    out.manifest.launcher.version = "0.1.0";
    out.manifest.launcher.url = blueward::kLauncherExeUrl;
    out.manifest.launcher.size = 6;
    out.manifest.launcher.sha256 = "0000000000000000000000000000000000000000000000000000000000000000";
    out.manifest.patch.version = "2026.11.27-1";
    out.manifest.patch.gameVersion = "1.0.2";
    out.manifest.patch.resourceRevision = blueward::Narrow(revision);
    out.manifest.patch.url = "https://github.com/nightfun-pixel/ap-launcher/releases/download/patch-" +
                             blueward::Narrow(revision) + "/patch-" + blueward::Narrow(revision) + ".zip";
    out.manifest.patch.size = 0;
    out.manifest.patch.sha256 = "0000000000000000000000000000000000000000000000000000000000000000";

    std::vector<testzip::Item> items;
    for (std::size_t i = 0; i < payloadCount; ++i) {
        out.before.push_back(BeforeBody(i));
        out.after.push_back(AfterBody(i));
        const std::wstring target = out.gameDir + L"\\" + ToWideSlash(TargetName(i));
        out.targetPaths.push_back(target);
        blueward::MakeDirs(blueward::ParentDir(target));
        std::string writeError;
        if (!blueward::WriteFileAtomic(target, out.before[i], writeError)) {
            error = writeError;
            return false;
        }
        std::string hash, beforeHash;
        blueward::Sha256String(out.after[i], hash);
        blueward::Sha256String(out.before[i], beforeHash);
        blueward::PatchFile file;
        file.source = SourceName(i);
        file.target = TargetName(i);
        file.beforeSha256 = beforeHash;
        file.beforeSize = out.before[i].size();
        file.sha256 = hash;
        file.size = out.after[i].size();
        out.manifest.patch.files.push_back(file);
        testzip::Item item;
        item.name = file.source;
        item.data = out.after[i];
        item.deflate = i % 2 == 1;
        items.push_back(std::move(item));
    }

    if (!testzip::Write(out.zipPath, items, error)) return false;
    out.manifest.patch.size = blueward::FileSize(out.zipPath);
    blueward::Sha256File(out.zipPath, out.manifest.patch.sha256);

    const std::string manifestText = SerializeManifest(out.manifest);
    {
        std::string writeError;
        if (!blueward::WriteFileAtomic(root + L"\\manifest.json", manifestText, writeError)) {
            error = writeError;
            return false;
        }
    }
    if (!testzip::Write(out.zipPath, items, error)) return false;
    out.manifest.patch.size = blueward::FileSize(out.zipPath);
    blueward::Sha256File(out.zipPath, out.manifest.patch.sha256);

    blueward::Manifest parsed;
    std::string parseError;
    if (!deferParse) {
        if (!blueward::ParseManifest(manifestText, parsed, parseError)) {
            error = parseError;
            return false;
        }
        out.manifest = parsed;
    }
    return true;
}

// Rebuilds the fixture as a schema-2 delta release: every ZIP entry becomes a zstd frame built
// against that file's original bytes, and the full archive from Build() stays as patch.fallback.
inline bool BuildDelta(const std::wstring& root, const std::wstring& revision, Synthetic& out, std::string& error,
                       std::size_t payloadCount = 5) {
    if (!Build(root, revision, out, error, payloadCount, true)) return false;
    out.fullZipPath = out.zipPath;
    out.zipPath = root + L"\\patch-delta.zip";
    std::vector<testzip::Item> items;
    for (std::size_t i = 0; i < out.manifest.patch.files.size(); ++i) {
        blueward::PatchFile& file = out.manifest.patch.files[i];
        const std::string frame = RawZstdFrame(out.after[i]);
        if (frame.empty()) {
            error = "the delta frame is outside the raw-block range";
            return false;
        }
        std::string hash;
        blueward::Sha256String(frame, hash);
        file.hasDelta = true;
        file.delta.codec = "zstd-patch";
        file.delta.frame = 1;
        file.delta.sha256 = hash;
        file.delta.size = frame.size();
        testzip::Item item;
        item.name = file.source;
        item.data = frame;
        item.deflate = i % 2 == 1;
        items.push_back(std::move(item));
    }
    if (!testzip::Write(out.zipPath, items, error)) return false;
    const std::string rev = blueward::Narrow(revision);
    const std::string baseUrl = "https://github.com/nightfun-pixel/ap-launcher/releases/download/patch-" + rev + "/patch-" + rev;
    out.manifest.schema = 2;
    out.manifest.patch.delta = true;
    out.manifest.patch.url = baseUrl + "-delta.zip";
    out.manifest.patch.size = blueward::FileSize(out.zipPath);
    blueward::Sha256File(out.zipPath, out.manifest.patch.sha256);
    out.manifest.patch.hasFallback = true;
    out.manifest.patch.fallback.url = baseUrl + ".zip";
    out.manifest.patch.fallback.size = blueward::FileSize(out.fullZipPath);
    blueward::Sha256File(out.fullZipPath, out.manifest.patch.fallback.sha256);

    const std::string manifestText = SerializeManifest(out.manifest);
    std::string writeError;
    if (!blueward::WriteFileAtomic(root + L"\\manifest.json", manifestText, writeError)) {
        error = writeError;
        return false;
    }
    blueward::Manifest parsed;
    std::string parseError;
    if (!blueward::ParseManifest(manifestText, parsed, parseError)) {
        error = parseError;
        return false;
    }
    out.manifest = parsed;
    return true;
}

inline std::wstring BuiltinVersionPath(const std::wstring& gameDir, const std::wstring& package, const std::wstring& revision) {
    return gameDir + L"\\AzurPromiliaJP_Data\\StreamingAssets\\.res\\" + package + L"\\0release_" + package + L"_" + revision +
           L".version";
}

inline std::wstring DeltaManifestPath(const std::wstring& gameDir, const std::wstring& package, const std::wstring& revision) {
    return gameDir + L"\\AzurPromiliaJP_Data\\.res\\" + package + L"\\ManifestFiles\\0release_" + package + L"_" + revision + L".bytes";
}

inline std::wstring DeltaHashPath(const std::wstring& gameDir, const std::wstring& package, const std::wstring& revision) {
    return gameDir + L"\\AzurPromiliaJP_Data\\.res\\" + package + L"\\ManifestFiles\\0release_" + package + L"_" + revision + L".hash";
}

// The YooAsset 2.3.1 header a delta manifest starts with: "OOY\0", the file version, three flags,
// two i32 settings, then the pipeline, package, revision and note strings. The launcher reads only
// these 512 bytes; the body below is filler with the right length prefix.
inline std::string DeltaManifestBytes(const std::string& package, const std::string& revision,
                                      const std::string& version = "2.3.1") {
    auto field = [](const std::string& value) {
        std::string out(1, static_cast<char>(value.size() & 0xFF));
        out.push_back(static_cast<char>((value.size() >> 8) & 0xFF));
        out += value;
        return out;
    };
    std::string bytes = "OOY";
    bytes.push_back('\0');
    bytes += field(version);
    bytes.push_back('\0');
    bytes.push_back('\1');
    bytes.push_back('\0');
    bytes.append(4, '\0');  // OutputNameStyle
    bytes.append(4, '\0');  // BuildBundleType
    bytes += field("RawFileBuildPipeline");
    bytes += field(package);
    bytes += field(revision);
    bytes += field("");
    bytes += field("body-begins-here");
    return bytes;
}

inline bool WriteTestFile(const std::wstring& path, const std::string& bytes) {
    std::string error;
    return blueward::MakeDirs(blueward::ParentDir(path)) && blueward::WriteFileAtomic(path, bytes, error);
}

// Writes `bytes` as the manifest and the matching MD5 as its `.hash`; `bytes` may disagree with the
// file name, which is what the negative cases need.
inline bool WriteDeltaManifestRaw(const std::wstring& gameDir, const std::wstring& package, const std::wstring& revision,
                                  const std::string& bytes, const std::string& hashText = {}) {
    if (!WriteTestFile(DeltaManifestPath(gameDir, package, revision), bytes)) return false;
    std::string digest = hashText;
    if (digest.empty() && !blueward::Md5String(bytes, digest)) return false;
    return WriteTestFile(DeltaHashPath(gameDir, package, revision), digest);
}

// A consistent name/header/hash triple for <package> at <revision>.
inline bool WriteDeltaManifest(const std::wstring& gameDir, const std::wstring& package, const std::wstring& revision) {
    return WriteDeltaManifestRaw(gameDir, package, revision,
                                 DeltaManifestBytes(blueward::Narrow(package), blueward::Narrow(revision)));
}

// The four delta-capable packages; static_package never ships a delta manifest.
inline bool WriteDeltaSet(const std::wstring& gameDir, const std::wstring& revision) {
    for (const wchar_t* package : {L"default_package", L"raw_base_package", L"raw_nostreaming_package", L"raw_streaming_package"})
        if (!WriteDeltaManifest(gameDir, package, revision)) return false;
    return true;
}

inline bool WriteBuiltinPackage(const std::wstring& gameDir, const std::wstring& package, const std::wstring& revision) {
    const std::wstring dir = gameDir + L"\\AzurPromiliaJP_Data\\StreamingAssets\\.res\\" + package;
    return WriteTestFile(dir + L"\\0release_" + package + L"_" + revision + L".version", blueward::Narrow(revision)) &&
           WriteTestFile(dir + L"\\0release_" + package + L"_" + revision + L".hash", std::string(32, '0'));
}

inline std::wstring DeltaRootOf(const std::wstring& gameDir) { return gameDir + L"\\AzurPromiliaJP_Data\\.res"; }

// Rewrites one target with arbitrary bytes (to test the before gate).
inline bool Damage(const std::wstring& gameDir, std::size_t index, const std::string& bytes) {
    std::string error;
    return blueward::WriteFileAtomic(TargetPath(gameDir, index), bytes, error);
}

inline bool RestoreOriginal(const std::wstring& gameDir, std::size_t index) {
    std::string error;
    return blueward::WriteFileAtomic(TargetPath(gameDir, index), BeforeBody(index), error);
}

inline std::wstring ResRootOf(const std::wstring& gameDir) {
    return gameDir + L"\\AzurPromiliaJP_Data\\StreamingAssets\\.res";
}

}  // namespace testgame
