#include "check.h"
#include "manifest_documents.h"

#include <string>

#include "core/manifest.h"
#include "core/sha256.h"

namespace {

const char* kValid = R"({
  "schema": 1,
  "launcher": {
    "version": "0.1.0",
    "url": "https://github.com/nightfun-pixel/ap-launcher/releases/latest/download/BLUEWARD.exe",
    "sha256": "1111111111111111111111111111111111111111111111111111111111111111",
    "size": 12345678
  },
  "patch": {
    "version": "2026.11.27-1",
    "game_version": "1.0.2",
    "resource_revision": "3273853",
    "url": "https://github.com/nightfun-pixel/ap-launcher/releases/download/patch-3273853/patch-3273853.zip",
    "sha256": "2222222222222222222222222222222222222222222222222222222222222222",
    "size": 241479593,
    "files": [
      {"source":"vstring.bytes","target":"AzurPromiliaJP_Data/.res/raw_base_package/BundleFiles/heqmts9lcjdvbupu0x2wpg.r","before_sha256":"60e09fa31ac7e43e2a74cb7e722cf19b3331a188817125a086a57a17a34987ee","before_size":134055486,"sha256":"4444444444444444444444444444444444444444444444444444444444444444","size":143827740},
      {"source":"table_data.bytes","target":"AzurPromiliaJP_Data/.res/raw_streaming_package/BundleFiles/5g1m5b4sbqlfalcxoaquw.r","before_sha256":"4369839fd46cd2c821f33dc2b92c46cc87f4413a215be0abe17461ec743896c2","before_size":28840130,"sha256":"6666666666666666666666666666666666666666666666666666666666666666","size":28840130},
      {"source":"static-text.r","target":"AzurPromiliaJP_Data/.res/default_package/BundleFiles/h3y7ujukwn9qbhoqhzkkg.r","before_sha256":"9771462bacb96c7ee544fe53d0d2a4e56e3576b1336d2a2ec6653bfef1a6a138","before_size":4993822,"sha256":"8888888888888888888888888888888888888888888888888888888888888888","size":4993892},
      {"source":"startup.r","target":"AzurPromiliaJP_Data/StreamingAssets/.res/static_package/6pq4a7hlp7zidu91dvvww.r","before_sha256":"c7c80b98b263f161583a2ab52a5b7039636acbabcac8c365f9f37224d11bc4b3","before_size":58707878,"sha256":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","size":58707878},
      {"source":"onest-font.r","target":"AzurPromiliaJP_Data/StreamingAssets/.res/default_package/hqqoy0ojvzpggukcf5m85w.r","before_sha256":"a584d52f66f66a32dc2a2e9bfd7a119eed10290fc79795b6730896a5440d2a7f","before_size":5109385,"sha256":"cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc","size":5109385}
    ]
  }
})";

bool Parses(const std::string& text, std::string* code = nullptr) {
    blueward::Manifest manifest;
    std::string error;
    return blueward::ParseManifest(text, manifest, error, code);
}

std::string ReplaceFirst(const std::string& text, const std::string& needle, const std::string& value) {
    const std::size_t at = text.find(needle);
    if (at == std::string::npos) return {};
    std::string out = text;
    out.replace(at, needle.size(), value);
    return out;
}

std::string ReplaceAll(const std::string& text, const std::string& needle, const std::string& value) {
    std::string out;
    std::size_t at = 0;
    while (true) {
        const std::size_t found = text.find(needle, at);
        if (found == std::string::npos) {
            out += text.substr(at);
            return out;
        }
        out += text.substr(at, found - at);
        out += value;
        at = found + needle.size();
    }
}

std::string PayloadEntry(std::size_t index) {
    const std::string number = std::to_string(index);
    return "{\"source\":\"extra-" + number +
           ".bytes\",\"target\":\"AzurPromiliaJP_Data/.res/extra_package/BundleFiles/extra-" + number +
           ".r\",\"before_sha256\":\"dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd\","
           "\"before_size\":1024,\"sha256\":\"eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee\",\"size\":2048}";
}

// kValid with `count` entries: the five golden payloads plus generated unique ones.
std::string ManifestWithPayloads(std::size_t count) {
    std::string extra;
    for (std::size_t i = 5; i < count; ++i) extra += "," + PayloadEntry(i);
    return ReplaceFirst(kValid, ",\"size\":5109385}\n    ]", ",\"size\":5109385}" + extra + "\n    ]");
}

// kValid as schema 2: delta mode, a fallback archive and a delta block on the first payload.
std::string DeltaManifest() {
    std::string text = ReplaceFirst(kValid, "\"schema\": 1,", "\"schema\": 2,");
    text = ReplaceFirst(text, "\"resource_revision\": \"3273853\",", "\"resource_revision\": \"3273853\", \"mode\": \"delta\",");
    text = ReplaceFirst(text, "releases/download/patch-3273853/patch-3273853.zip",
                        "releases/download/patch-3273853/patch-3273853-delta.zip");
    text = ReplaceFirst(
        text, "\"size\": 241479593,",
        "\"size\": 241479593, \"fallback\": {\"url\": "
        "\"https://github.com/nightfun-pixel/ap-launcher/releases/download/patch-3273853/patch-3273853.zip\", "
        "\"sha256\": \"2222222222222222222222222222222222222222222222222222222222222222\", \"size\": 372800000},");
    text = ReplaceFirst(text, ",\"size\":143827740}",
                        ",\"size\":143827740,\"delta\":{\"codec\":\"zstd-patch\",\"frame\":1,"
                        "\"sha256\":\"9999999999999999999999999999999999999999999999999999999999999999\",\"size\":35700000}}");
    return text;
}

}  // namespace

void RunManifestTests() {
    {
        // T-035: golden manifest, five entries, both identities preserved.
        blueward::Manifest manifest;
        std::string error;
        std::string code;
        CHECK(blueward::ParseManifest(kValid, manifest, error, &code));
        CHECK(error.empty());
        CHECK(code.empty());
        CHECK(manifest.schema == 1);
        CHECK(manifest.launcher.version == "0.1.0");
        CHECK(manifest.patch.resourceRevision == "3273853");
        CHECK(manifest.patch.files.size() == 5);
        if (manifest.patch.files.size() == 5) {
            CHECK(manifest.patch.files[0].source == "vstring.bytes");
            CHECK(manifest.patch.files[0].target == "AzurPromiliaJP_Data/.res/raw_base_package/BundleFiles/heqmts9lcjdvbupu0x2wpg.r");
            CHECK(manifest.patch.files[0].beforeSize == 134055486);
            CHECK(manifest.patch.files[0].size == 143827740);
            CHECK(manifest.patch.files[4].source == "onest-font.r");
        }
        std::string hash;
        blueward::Sha256String(kValid, hash);
        CHECK(manifest.sha256 == hash);
    }
    {
        // Seven-payload manifests carry the two external font bundles.
        const std::string seven = ReplaceFirst(
            kValid,
            ",\"size\":5109385}\n    ]",
            ",\"size\":5109385},"
            "{\"source\":\"font-a00.r\",\"target\":\"AzurPromiliaJP_Data/StreamingAssets/.res/default_package/xlpsyuxnoz1cjmawi1wcxa.r\",\"before_sha256\":\"dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd\",\"before_size\":4517899,\"sha256\":\"eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee\",\"size\":4517899},"
            "{\"source\":\"font-b00.r\",\"target\":\"AzurPromiliaJP_Data/StreamingAssets/.res/default_package/awcxxitzquckttvmx0c5q.r\",\"before_sha256\":\"ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff\",\"before_size\":4550495,\"sha256\":\"1212121212121212121212121212121212121212121212121212121212121212\",\"size\":4550495}\n    ]");
        CHECK(!seven.empty());
        blueward::Manifest manifest;
        std::string error;
        CHECK(blueward::ParseManifest(seven, manifest, error));
        CHECK(manifest.patch.files.size() == 7);
        if (manifest.patch.files.size() == 7) {
            CHECK(manifest.patch.files[5].source == "font-a00.r");
            CHECK(manifest.patch.files[6].source == "font-b00.r");
        }
        const std::string six = ReplaceFirst(
            kValid,
            ",\"size\":5109385}\n    ]",
            ",\"size\":5109385},"
            "{\"source\":\"font-a00.r\",\"target\":\"AzurPromiliaJP_Data/StreamingAssets/.res/default_package/xlpsyuxnoz1cjmawi1wcxa.r\",\"before_sha256\":\"dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd\",\"before_size\":4517899,\"sha256\":\"eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee\",\"size\":4517899}\n    ]");
        CHECK(!six.empty());
        blueward::Manifest sixManifest;
        std::string sixError;
        CHECK_MSG(blueward::ParseManifest(six, sixManifest, sixError), sixError);
        CHECK(sixManifest.patch.files.size() == 6);
    }
    {
        // Eight and ten payload sets: prefab-only, then fonts plus prefabs.
        const std::string fonts =
            "{\"source\":\"font-a00.r\",\"target\":\"AzurPromiliaJP_Data/StreamingAssets/.res/default_package/xlpsyuxnoz1cjmawi1wcxa.r\",\"before_sha256\":\"dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd\",\"before_size\":4517899,\"sha256\":\"eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee\",\"size\":4517899},"
            "{\"source\":\"font-b00.r\",\"target\":\"AzurPromiliaJP_Data/StreamingAssets/.res/default_package/awcxxitzquckttvmx0c5q.r\",\"before_sha256\":\"ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff\",\"before_size\":4550495,\"sha256\":\"1212121212121212121212121212121212121212121212121212121212121212\",\"size\":4550495}";
        const std::string prefabs =
            "{\"source\":\"settings-ui.r\",\"target\":\"AzurPromiliaJP_Data/.res/default_package/BundleFiles/l97wz0qxpdjbn6f8puwrw.r\",\"before_sha256\":\"1111111111111111111111111111111111111111111111111111111111111111\",\"before_size\":5018728,\"sha256\":\"2222222222222222222222222222222222222222222222222222222222222222\",\"size\":5018728},"
            "{\"source\":\"story-brief.r\",\"target\":\"AzurPromiliaJP_Data/.res/default_package/BundleFiles/yghfdx7p4erqw3ueylc6cq.r\",\"before_sha256\":\"3333333333333333333333333333333333333333333333333333333333333333\",\"before_size\":5228757,\"sha256\":\"4444444444444444444444444444444444444444444444444444444444444444\",\"size\":5228757},"
            "{\"source\":\"story-brief-builtin.r\",\"target\":\"AzurPromiliaJP_Data/StreamingAssets/.res/default_package/z5ezg8agu5ggrnwlczzq.r\",\"before_sha256\":\"5555555555555555555555555555555555555555555555555555555555555555\",\"before_size\":5228747,\"sha256\":\"6666666666666666666666666666666666666666666666666666666666666666\",\"size\":5228747}";
        blueward::Manifest manifest;
        std::string error;
        const std::string eight = ReplaceFirst(
            kValid, ",\"size\":5109385}\n    ]",
            ",\"size\":5109385}," + prefabs + "\n    ]");
        CHECK(!eight.empty());
        CHECK(blueward::ParseManifest(eight, manifest, error));
        CHECK(manifest.patch.files.size() == 8);
        if (manifest.patch.files.size() == 8) {
            CHECK(manifest.patch.files[5].source == "settings-ui.r");
            CHECK(manifest.patch.files[7].source == "story-brief-builtin.r");
        }
        const std::string ten = ReplaceFirst(
            kValid, ",\"size\":5109385}\n    ]",
            ",\"size\":5109385}," + fonts + "," + prefabs + "\n    ]");
        CHECK(!ten.empty());
        CHECK(blueward::ParseManifest(ten, manifest, error));
        CHECK(manifest.patch.files.size() == 10);
        if (manifest.patch.files.size() == 10) {
            CHECK(manifest.patch.files[5].source == "font-a00.r");
            CHECK(manifest.patch.files[9].source == "story-brief-builtin.r");
        }
    }
    {
        // The dynamic list: 11, 12 and 16 payloads parse, 17 is refused.
        blueward::Manifest manifest;
        std::string error;
        for (const std::size_t count : {std::size_t{11}, std::size_t{12}, std::size_t{16}}) {
            const std::string text = ManifestWithPayloads(count);
            CHECK(!text.empty());
            error.clear();
            CHECK_MSG(blueward::ParseManifest(text, manifest, error), error);
            CHECK(manifest.patch.files.size() == count);
            if (manifest.patch.files.size() == count)
                CHECK(manifest.patch.files.back().source == "extra-" + std::to_string(count - 1) + ".bytes");
        }
        std::string code;
        CHECK(!Parses(ManifestWithPayloads(17), &code));
        CHECK(code == "E_MANIFEST_SCHEMA");
    }
    {
        // The 29-payload r16 set.  Schema 1 refuses it at every launcher — 0.1.9 and 0.1.10
        // stop before the launcher block, which is why a wide set is never published there.
        // Schema 2 is the document 0.1.11 reads first, and its window stops at 600.
        const std::string wide1 = manifestdoc::Build(
            {.revision = "3299100", .launcherVersion = "0.1.11", .files = 29, .schema = 1});
        blueward::Manifest manifest;
        std::string error;
        std::string code;
        CHECK(!blueward::ParseManifest(wide1, manifest, error, &code));
        CHECK(code == "E_MANIFEST_SCHEMA");

        const std::string wide2 = manifestdoc::Build(
            {.revision = "3299100", .launcherVersion = "0.1.11", .files = 29, .schema = 2});
        error.clear();
        code.clear();
        CHECK_MSG(blueward::ParseManifest(wide2, manifest, error, &code), error);
        CHECK(code.empty());
        CHECK(manifest.schema == 2);
        CHECK(manifest.patch.delta);
        CHECK(manifest.patch.hasFallback);
        CHECK(manifest.patch.files.size() == 29);
        if (manifest.patch.files.size() == 29) {
            CHECK(manifest.patch.files[0].hasDelta);
            CHECK(manifest.patch.files[28].hasDelta);
            CHECK(manifest.patch.files[28].source == "extra-28.bytes");
        }

        const std::string sixtyFour = manifestdoc::Build(
            {.revision = "3299100", .launcherVersion = "0.1.11", .files = 64, .schema = 2});
        error.clear();
        CHECK_MSG(blueward::ParseManifest(sixtyFour, manifest, error), error);
        CHECK(manifest.patch.files.size() == 64);

        const std::string sixHundred = manifestdoc::Build(
            {.revision = "3299100", .launcherVersion = "0.2.0", .files = 600, .schema = 2});
        error.clear();
        CHECK_MSG(blueward::ParseManifest(sixHundred, manifest, error), error);
        CHECK(manifest.patch.files.size() == 600);

        const std::string sixHundredOne = manifestdoc::Build(
            {.revision = "3299100", .launcherVersion = "0.2.0", .files = 601, .schema = 2});
        error.clear();
        code.clear();
        CHECK(!blueward::ParseManifest(sixHundredOne, manifest, error, &code));
        CHECK(code == "E_MANIFEST_SCHEMA");
    }
    {
        // The wide release's own tag.  Schema 2 accepts `patch-<rev>-r<N>` and the archives under
        // it; schema 1 still refuses it, so 0.1.9/0.1.10 keep resolving only patch-<rev>.
        const std::string wide = ReplaceAll(DeltaManifest(), "patch-3273853", "patch-3273853-r16");
        CHECK(wide.find("patch-3273853-r16-r16") == std::string::npos);
        blueward::Manifest manifest;
        std::string error;
        std::string code;
        CHECK_MSG(blueward::ParseManifest(wide, manifest, error), error);
        CHECK(manifest.patch.url ==
              "https://github.com/nightfun-pixel/ap-launcher/releases/download/"
              "patch-3273853-r16/patch-3273853-r16-delta.zip");
        CHECK(manifest.patch.fallback.url ==
              "https://github.com/nightfun-pixel/ap-launcher/releases/download/"
              "patch-3273853-r16/patch-3273853-r16.zip");
        CHECK(manifest.patch.delta);
        CHECK(manifest.patch.hasFallback);

        // The same tag on a schema 1 document is not a URL the old parser ever accepts.
        const std::string schema1 = ReplaceAll(kValid, "patch-3273853", "patch-3273853-r16");
        std::string schema1Code;
        CHECK(!Parses(schema1, &schema1Code));
        CHECK(schema1Code == "E_NET_URL");

        // A tag and a file name that do not match are refused even in schema 2.
        const std::string mismatched = ReplaceFirst(
            wide, "patch-3273853-r16-delta.zip", "patch-3273853-r17-delta.zip");
        CHECK(!mismatched.empty());
        code.clear();
        CHECK(!blueward::ParseManifest(mismatched, manifest, error, &code));
        CHECK(code == "E_NET_URL");

        // The downloader's own allowlist has to accept both wide archives.
        std::string why;
        CHECK(blueward::IsAllowedDownloadUrl(
            "https://github.com/nightfun-pixel/ap-launcher/releases/download/"
            "patch-3273853-r16/patch-3273853-r16.zip", why));
        CHECK(blueward::IsAllowedDownloadUrl(
            "https://github.com/nightfun-pixel/ap-launcher/releases/download/"
            "patch-3273853-r16/patch-3273853-r16-delta.zip", why));
        CHECK(!blueward::IsAllowedDownloadUrl(
            "https://github.com/nightfun-pixel/ap-launcher/releases/download/"
            "patch-3273853-r16/patch-3273853-r16-extra.zip", why));
    }
    {
        // T-037: target grammar, reserved names, trailing dot/space, duplicate basename.
        const char* badTargets[] = {"AzurPromiliaJP_Data/../evil.bytes",
                                    "/abs.bytes",
                                    "C:/AzurPromiliaJP_Data/x",
                                    "AzurPromiliaJP_Data\\x",
                                    "AzurPromiliaJP_Data/%2e%2e/x",
                                    "Other/x",
                                    "AzurPromiliaJP_Data/a/../../b",
                                    "AzurPromiliaJP_Data/.res/CON",
                                    "AzurPromiliaJP_Data/.res/name.",
                                    "AzurPromiliaJP_Data/.res/name ",
                                    "AzurPromiliaJP_Data//x"};
        for (const char* target : badTargets) {
            std::string why;
            CHECK_MSG(!blueward::IsAllowedPatchTarget(target, why), target);
            CHECK(!why.empty());
        }
        std::string why;
        CHECK(blueward::IsAllowedPatchTarget("AzurPromiliaJP_Data/.res/default_package/x.r", why));
        std::string tooLong = "AzurPromiliaJP_Data/.res/";
        tooLong += std::string(241 - tooLong.size(), 'a');
        CHECK(!blueward::IsAllowedPatchTarget(tooLong, why));

        const std::string duplicateBasename = ReplaceFirst(
            std::string(kValid), "AzurPromiliaJP_Data/.res/raw_streaming_package/BundleFiles/5g1m5b4sbqlfalcxoaquw.r",
            "AzurPromiliaJP_Data/.res/other_package/BundleFiles/heqmts9lcjdvbupu0x2wpg.r");
        std::string code;
        CHECK(!Parses(duplicateBasename, &code));
        CHECK(code == "E_MANIFEST_TARGET");
    }
    {
        // T-038: the source is a validated name, not a fixed whitelist; duplicates are refused.
        std::string code;
        for (const char* bad : {"bad name", ".hidden", "-lead", "a/b", ""}) {
            code.clear();
            CHECK_MSG(!Parses(ReplaceFirst(kValid, "\"vstring.bytes\"", std::string("\"") + bad + "\""), &code), bad);
            CHECK(code == "E_MANIFEST_SOURCE");
        }
        code.clear();
        CHECK(!Parses(ReplaceFirst(kValid, "\"vstring.bytes\"", "\"" + std::string(65, 'a') + "\""), &code));
        CHECK(code == "E_MANIFEST_SOURCE");
        code.clear();
        CHECK(!Parses(ReplaceFirst(kValid, "\"table_data.bytes\"", "\"vstring.bytes\""), &code));
        CHECK(code == "E_MANIFEST_SOURCE");
        code.clear();
        CHECK(!Parses(ReplaceFirst(kValid, "\"table_data.bytes\"", "\"VSTRING.bytes\""), &code));
        CHECK(code == "E_MANIFEST_SOURCE");
        // A grammar-valid name outside the old whitelist is accepted.
        CHECK(Parses(ReplaceFirst(kValid, "\"table_data.bytes\"", "\"new-payload_01.bytes\"")));
        CHECK(blueward::IsPayloadSourceName("a"));
        CHECK(blueward::IsPayloadSourceName("A0._-"));
        CHECK(blueward::IsPayloadSourceName(std::string(64, 'a')));
        CHECK(!blueward::IsPayloadSourceName(std::string(65, 'a')));
        CHECK(!blueward::IsPayloadSourceName("bad name"));
        CHECK(!blueward::IsPayloadSourceName(""));
    }
    {
        // T-039: hashes and sizes.
        std::string code;
        CHECK(!Parses(ReplaceFirst(kValid, "60e09fa31ac7e43e2a74cb7e722cf19b3331a188817125a086a57a17a34987ee",
                                   "60e09fa31ac7e43e2a74cb7e722cf19b3331a188817125a086a57a17a34987e"),
                      &code));
        CHECK(code == "E_MANIFEST_SCHEMA");
        code.clear();
        CHECK(!Parses(ReplaceFirst(kValid, "60e09fa31ac7e43e2a74cb7e722cf19b3331a188817125a086a57a17a34987ee",
                                   "60e09fa31ac7e43e2a74cb7e722cf19b3331a188817125a086a57a17a34987eZ"),
                      &code));
        CHECK(code == "E_MANIFEST_SCHEMA");
        code.clear();
        CHECK(!Parses(ReplaceFirst(kValid, "\"before_size\":134055486", "\"before_size\":0"), &code));
        CHECK(code == "E_MANIFEST_SCHEMA");
        code.clear();
        CHECK(!Parses(ReplaceFirst(kValid, "\"size\":143827740", "\"size\":1073741825"), &code));
        CHECK(code == "E_MANIFEST_SCHEMA");
    }
    {
        // T-040: launcher block.
        std::string code;
        CHECK(!Parses(ReplaceFirst(kValid, "\"version\": \"0.1.0\"", "\"version\": \"1.0\""), &code));
        CHECK(code == "E_MANIFEST_SCHEMA");
        code.clear();
        CHECK(!Parses(ReplaceFirst(kValid, "\"version\": \"0.1.0\"", "\"version\": \"01.0.0\""), &code));
        CHECK(code == "E_MANIFEST_SCHEMA");
        code.clear();
        CHECK(!Parses(ReplaceFirst(kValid,
                                   "https://github.com/nightfun-pixel/ap-launcher/releases/latest/download/BLUEWARD.exe",
                                   "http://github.com/nightfun-pixel/ap-launcher/releases/latest/download/BLUEWARD.exe"),
                      &code));
        CHECK(code == "E_NET_URL");
        code.clear();
        CHECK(!Parses(ReplaceFirst(kValid, "\"size\": 12345678", "\"size\": 67108865"), &code));
        CHECK(code == "E_MANIFEST_SCHEMA");
    }
    {
        // T-041, T-042: the revision is data, not a compiled constant.
        std::string code;
        blueward::Manifest parsed;
        std::string error;
        CHECK(blueward::ParseManifest(kValid, parsed, error, &code));
        CHECK(parsed.patch.resourceRevision == "3273853");
        CHECK(parsed.patch.files.size() == 5);
        code.clear();
        CHECK(Parses(ReplaceFirst(
            ReplaceFirst(kValid, "\"resource_revision\": \"3273853\"", "\"resource_revision\": \"3219598\""),
            "patch-3273853/patch-3273853.zip", "patch-3219598/patch-3219598.zip")));
        code.clear();
        CHECK(Parses(ReplaceFirst(
            ReplaceFirst(kValid, "\"resource_revision\": \"3273853\"", "\"resource_revision\": \"3075915\""),
            "patch-3273853/patch-3273853.zip", "patch-3075915/patch-3075915.zip")));
        code.clear();
        CHECK(!Parses(ReplaceFirst(kValid, "\"resource_revision\": \"3273853\"", "\"resource_revision\": 3273853"), &code));
        CHECK(code == "E_MANIFEST_SCHEMA");
        code.clear();
        CHECK(!Parses(ReplaceFirst(kValid, "\"resource_revision\": \"3273853\"", "\"resource_revision\": \"\""), &code));
        CHECK(code == "E_MANIFEST_SCHEMA");
        code.clear();
        CHECK(!Parses(ReplaceFirst(kValid, "\"resource_revision\": \"3273853\"", "\"resource_revision\": \"12a\""), &code));
        CHECK(code == "E_MANIFEST_SCHEMA");
        code.clear();
        CHECK(!Parses(ReplaceFirst(kValid, "\"resource_revision\": \"3273853\"", "\"resource_revision\": \"1234567890123\""), &code));
        CHECK(code == "E_MANIFEST_SCHEMA");
        code.clear();
        CHECK(!Parses(ReplaceFirst(kValid, "patch-3273853/patch-3273853.zip", "patch-3273853/patch-3273854.zip"), &code));
        CHECK(code == "E_NET_URL");
        code.clear();
        CHECK(!Parses(ReplaceFirst(kValid, "\"game_version\": \"1.0.2\"", "\"game_version\": \"1.0\""), &code));
        CHECK(code == "E_MANIFEST_SCHEMA");
    }
    {
        // The per-revision feed URL is canonical and derived only from the latest manifest URL.
        const std::string fallback = blueward::ManifestUrlForRevision("3273853");
        CHECK(fallback == "https://github.com/nightfun-pixel/ap-launcher/releases/latest/download/manifest-3273853.json");
        std::string why;
        CHECK(blueward::IsAllowedDownloadUrl(fallback, why));
        CHECK(!blueward::IsAllowedDownloadUrl(fallback + "?x=1", why));
        CHECK(!blueward::IsAllowedDownloadUrl(blueward::ManifestUrlForRevision("abc"), why));
        CHECK(!blueward::IsAllowedDownloadUrl(blueward::ManifestUrlForRevision("1234567890123"), why));
        // A local test feed is a loopback URL ending in /manifest.json; its siblings stay there.
        const std::string localFeed = "http://127.0.0.1:8765/manifest.json";
        CHECK(blueward::IsAllowedFeedUrl(blueward::kFeedUrl, why));
        CHECK(blueward::IsAllowedFeedUrl(localFeed, why));
        CHECK(!blueward::IsAllowedFeedUrl("https://evil.example/manifest.json", why));
        CHECK(!blueward::IsAllowedFeedUrl("http://127.0.0.1:8765/feed.json", why));
        CHECK(blueward::ManifestUrlForRevision("3330236", localFeed) == "http://127.0.0.1:8765/manifest-3330236.json");
        CHECK(blueward::ManifestUrlV2ForRevision("3330236", localFeed) == "http://127.0.0.1:8765/manifest-3330236-v2.json");
    }
    {
        // T-036: exact keys, duplicate keys, depth, BOM, invalid UTF-8.
        std::string code;
        CHECK(!Parses(ReplaceFirst(kValid, "\"schema\": 1,", "\"schema\": 1, \"extra\": true,"), &code));
        CHECK(code == "E_MANIFEST_SCHEMA");
        code.clear();
        CHECK(!Parses(ReplaceFirst(kValid, "\"schema\": 1,", "\"schema\": 1, \"schema\": 1,"), &code));
        CHECK(code == "E_MANIFEST_SCHEMA");
        std::string deep;
        for (int i = 0; i < 33; ++i) deep += "[";
        for (int i = 0; i < 33; ++i) deep += "]";
        code.clear();
        CHECK(!Parses(deep, &code));
        CHECK(code == "E_MANIFEST_SCHEMA");
        std::string bom = "\xEF\xBB\xBF";
        bom += kValid;
        CHECK(Parses(bom));
        std::string invalid = kValid;
        invalid.insert(invalid.find("\"0.1.0\""), "\xFF");
        code.clear();
        CHECK(!Parses(invalid, &code));
        CHECK(code == "E_MANIFEST_PARSE");
    }
    {
        // T-045: only canonical initial URLs.
        std::string why;
        CHECK(blueward::IsAllowedDownloadUrl(blueward::kFeedUrl, why));
        CHECK(blueward::IsAllowedDownloadUrl(blueward::kLauncherExeUrl, why));
        CHECK(blueward::IsAllowedDownloadUrl(
            "https://github.com/nightfun-pixel/ap-launcher/releases/download/patch-3219598/patch-3219598.zip", why));
        CHECK(!blueward::IsAllowedDownloadUrl("https://github.com/x", why));
        CHECK(!blueward::IsAllowedDownloadUrl("https://github.com/nightfun-pixel/ap-launcher/releases/latest/download/manifest.json?x=1", why));
        CHECK(!blueward::IsAllowedDownloadUrl("https://objects.githubusercontent.com/x", why));
        CHECK(!blueward::IsAllowedDownloadUrl("http://github.com/nightfun-pixel/ap-launcher/releases/latest/download/manifest.json", why));
        CHECK(blueward::IsAllowedRedirectUrl("https://objects.githubusercontent.com/x?sig=1", why));
        CHECK(blueward::IsAllowedRedirectUrl(
            "https://release-assets.githubusercontent.com/github-production-release-asset/1474923047/e2f925e0-42fa-40c2-a416-3e379038d18e?sp=r&sv=2018-11-09&sr=b&sig=QSghGuGbDvVnBqIZJjn%2Boyg6WxSluHLf56ofBaX5ZJo%3D",
            why));
        CHECK(blueward::IsAllowedRedirectUrl("https://github.com/nightfun-pixel/ap-launcher/releases/download/patch-3219598/patch-3219598.zip", why));
        CHECK(!blueward::IsAllowedRedirectUrl("https://release-assets.githubusercontent.com.evil.example/x", why));
        CHECK(!blueward::IsAllowedRedirectUrl("https://evil.example/x", why));
        CHECK(!blueward::IsAllowedRedirectUrl("http://release-assets.githubusercontent.com/x", why));
        CHECK(!blueward::IsAllowedRedirectUrl("https://user:pass@release-assets.githubusercontent.com/x", why));
        CHECK(!blueward::IsAllowedRedirectUrl("https://release-assets.githubusercontent.com:8443/x", why));
        CHECK(!blueward::IsAllowedRedirectUrl("https://evil.example/release-assets.githubusercontent.com", why));
        CHECK(!blueward::IsAllowedRedirectUrl("http://github.com/x", why));
        CHECK(!blueward::IsAllowedRedirectUrl("https://user:pass@github.com/x", why));
    }
    {
        CHECK(blueward::CompareVersions("1.0.10", "1.0.9") > 0);
        CHECK(blueward::CompareVersions("1.0.9", "1.0.10") < 0);
        CHECK(blueward::CompareVersions("0.1.0", "0.1.0") == 0);
        CHECK(blueward::CompareVersions("1.2", "1.2.0") == 0);
        CHECK(blueward::CompareVersions("2026.11.30-10", "2026.11.30-9") > 0);
        CHECK(blueward::CompareVersions("2026.11.30-9", "2026.11.30-10") < 0);
        CHECK(blueward::CompareVersions("2026.11.30-2", "2026.11.30-10") < 0);
        CHECK(blueward::CompareVersions("2026.11.30", "2026.11.30-1") < 0);
        CHECK(blueward::CompareVersions("2026.11.30-1", "2026.11.30") > 0);
        CHECK(blueward::CompareVersions("2026.11.30-10", "2026.11.30-10") == 0);
        CHECK(blueward::IsNumericVersion("1.0.2"));
        CHECK(!blueward::IsNumericVersion("1.0"));
        CHECK(!blueward::IsNumericVersion("01.0.0"));
    }
    {
        CHECK(blueward::ResolveUrl("https://github.com/a/b/manifest.json", "patch.zip") == "https://github.com/a/b/patch.zip");
        CHECK(blueward::ResolveUrl("https://github.com/a/b/manifest.json", "/x/patch.zip") == "https://github.com/x/patch.zip");
        CHECK(blueward::ResolveUrl("https://github.com/a/b/manifest.json", "https://github.com/c/d.zip") == "https://github.com/c/d.zip");
    }
    {
        // Schema 2: delta mode, a fallback archive, and an optional per-file delta block.
        const std::string text = DeltaManifest();
        CHECK(!text.empty());
        blueward::Manifest manifest;
        std::string error;
        std::string code;
        CHECK_MSG(blueward::ParseManifest(text, manifest, error, &code), error);
        CHECK(code.empty());
        CHECK(manifest.schema == 2);
        CHECK(manifest.patch.delta);
        CHECK(manifest.patch.hasFallback);
        CHECK(manifest.patch.fallback.url ==
              "https://github.com/nightfun-pixel/ap-launcher/releases/download/patch-3273853/patch-3273853.zip");
        CHECK(manifest.patch.fallback.size == 372800000);
        CHECK(manifest.patch.url ==
              "https://github.com/nightfun-pixel/ap-launcher/releases/download/patch-3273853/patch-3273853-delta.zip");
        CHECK(manifest.patch.files.size() == 5);
        if (manifest.patch.files.size() == 5) {
            CHECK(manifest.patch.files[0].hasDelta);
            CHECK(manifest.patch.files[0].delta.codec == "zstd-patch");
            CHECK(manifest.patch.files[0].delta.frame == 1);
            CHECK(manifest.patch.files[0].delta.size == 35700000);
            CHECK(!manifest.patch.files[1].hasDelta);
            CHECK(manifest.patch.files[1].delta.size == 0);
        }

        // A local acceptance feed rewrites both archives to loopback; the parser accepts that
        // test-only form and the downloader already refuses every other non-GitHub host.
        std::string local = DeltaManifest();
        local = ReplaceFirst(local, "https://github.com/nightfun-pixel/ap-launcher/releases/download/patch-3273853/patch-3273853-delta.zip",
                             "http://127.0.0.1:8765/patch-3273853-delta.zip");
        local = ReplaceFirst(local, "https://github.com/nightfun-pixel/ap-launcher/releases/download/patch-3273853/patch-3273853.zip",
                             "http://127.0.0.1:8765/patch-3273853.zip");
        code.clear();
        error.clear();
        CHECK_MSG(blueward::ParseManifest(local, manifest, error, &code), error);
        CHECK(manifest.patch.url == "http://127.0.0.1:8765/patch-3273853-delta.zip");
        CHECK(manifest.patch.fallback.url == "http://127.0.0.1:8765/patch-3273853.zip");

        // Unknown codec or frame version is a typed refusal, not a full install.
        code.clear();
        CHECK(!Parses(ReplaceFirst(text, "\"codec\":\"zstd-patch\"", "\"codec\":\"xdelta\""), &code));
        CHECK_MSG(code == "E_DELTA_CODEC", code);
        code.clear();
        CHECK(!Parses(ReplaceFirst(text, "\"frame\":1", "\"frame\":2"), &code));
        CHECK(code == "E_DELTA_CODEC");
        code.clear();
        CHECK(!Parses(ReplaceFirst(text, "\"codec\":\"zstd-patch\"", "\"codec\":1"), &code));
        CHECK(code == "E_DELTA_CODEC");

        // A delta blob must have a positive, bounded size.
        code.clear();
        CHECK(!Parses(ReplaceFirst(text, "\"size\":35700000", "\"size\":0"), &code));
        CHECK_MSG(code == "E_DELTA_SIZE", code);
        code.clear();
        CHECK(!Parses(ReplaceFirst(text, "\"size\":35700000", "\"size\":1073741825"), &code));
        CHECK(code == "E_DELTA_SIZE");
        code.clear();
        CHECK(!Parses(ReplaceFirst(text, "\"sha256\":\"9999999999999999999999999999999999999999999999999999999999999999\"",
                                   "\"sha256\":\"9999\""),
                      &code));
        CHECK(code == "E_MANIFEST_SCHEMA");

        // The fallback block and the mode are mandatory in schema 2.
        code.clear();
        CHECK(!Parses(ReplaceFirst(text, "\"fallback\":", "\"fallback_x\":"), &code));
        CHECK(code == "E_MANIFEST_SCHEMA");
        code.clear();
        CHECK(!Parses(ReplaceFirst(text, "\"mode\": \"delta\"", "\"mode\": \"full\""), &code));
        CHECK(code == "E_MANIFEST_SCHEMA");
        code.clear();
        CHECK(!Parses(ReplaceFirst(
                          text,
                          "\"https://github.com/nightfun-pixel/ap-launcher/releases/download/patch-3273853/patch-3273853.zip\", "
                          "\"sha256\"",
                          "\"https://github.com/nightfun-pixel/ap-launcher/releases/download/patch-3273853/patch-3273854.zip\", "
                          "\"sha256\""),
                      &code));
        CHECK(code == "E_NET_URL");

        // Schema 1 never gains the delta key: the same file entry in a schema-1 document is refused.
        code.clear();
        std::string plain = DeltaManifest();
        plain = ReplaceFirst(plain, "\"schema\": 2,", "\"schema\": 1,");
        plain = ReplaceFirst(plain, "\"mode\": \"delta\",", "");
        plain = ReplaceFirst(plain, "\"fallback\": {\"url\": "
                                    "\"https://github.com/nightfun-pixel/ap-launcher/releases/download/patch-3273853/patch-3273853.zip\", "
                                    "\"sha256\": \"2222222222222222222222222222222222222222222222222222222222222222\", \"size\": 372800000},",
                                    "");
        plain = ReplaceFirst(plain, "releases/download/patch-3273853/patch-3273853-delta.zip",
                             "releases/download/patch-3273853/patch-3273853.zip");
        CHECK(!Parses(plain, &code));
        CHECK(code == "E_MANIFEST_SCHEMA");
        // Without the delta block the transformed document is a valid schema-1 manifest again.
        code.clear();
        CHECK(Parses(ReplaceFirst(plain, ",\"delta\":{\"codec\":\"zstd-patch\",\"frame\":1,"
                                         "\"sha256\":\"9999999999999999999999999999999999999999999999999999999999999999\",\"size\":35700000}",
                                  ""),
                     &code));
    }
    {
        // The v2 feed URL is canonical and derived only from the canonical latest URL.
        const std::string v2 = blueward::ManifestUrlV2ForRevision("3273853");
        CHECK(v2 == "https://github.com/nightfun-pixel/ap-launcher/releases/latest/download/manifest-3273853-v2.json");
        std::string why;
        CHECK(blueward::IsAllowedDownloadUrl(v2, why));
        CHECK(!blueward::IsAllowedDownloadUrl(v2 + "?x=1", why));
        CHECK(!blueward::IsAllowedDownloadUrl(blueward::ManifestUrlV2ForRevision("abc"), why));
        CHECK(blueward::IsCanonicalManifestUrlV2ForRevision(v2, "3273853"));
        CHECK(!blueward::IsCanonicalManifestUrlV2ForRevision(blueward::ManifestUrlForRevision("3273853"), "3273853"));
        const std::string delta =
            "https://github.com/nightfun-pixel/ap-launcher/releases/download/patch-3273853/patch-3273853-delta.zip";
        CHECK(blueward::IsCanonicalDeltaUrl(delta, "3273853"));
        CHECK(blueward::IsAllowedDownloadUrl(delta, why));
        CHECK(!blueward::IsAllowedDownloadUrl(
            "https://github.com/nightfun-pixel/ap-launcher/releases/download/patch-3273853/patch-3273853-delta.zip.exe", why));
        CHECK(!blueward::IsCanonicalDeltaUrl(delta, "3273854"));
        CHECK(!blueward::IsCanonicalDeltaUrl(delta, "abc"));
    }
}
