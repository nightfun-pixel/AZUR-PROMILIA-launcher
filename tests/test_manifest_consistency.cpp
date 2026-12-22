// Manifest document rules for the optional `patch.repair` array in schema 1 and 2,
// its validation, the payload window, and the schema-1/schema-2 launcher block pair.
//
// Every block is labelled:
//   [RULE]   - the manifest validation rule under test.
//   [DETAIL] - regression or fixture sanity.
//
// This file deliberately touches only ParseManifest and Manifest::launcher, both public today.
// The parsed RepairEntry values and InstallPlan::repair are covered in test_repair.cpp, so this
// file still compiles on the current tree and its checks are observable before the new
// InstallPlan API exists.
//
// NOTE: the release-side refusal of a mismatched launcher block has no C++ entry point in
// ap-launcher. The last block below can only prove that the two documents differ; it cannot
// prove that the release side refuses them.

#include "check.h"
#include "manifest_documents.h"

#include <cstdint>
#include <string>

#include "core/manifest.h"

namespace {

std::string ReplaceFirst(const std::string& text, const std::string& needle, const std::string& value) {
    const std::size_t at = text.find(needle);
    if (at == std::string::npos) return {};
    std::string out = text;
    out.replace(at, needle.size(), value);
    return out;
}

// The patch block is exactly the document manifestdoc::Build writes; the repair array is inserted
// before `"files"` so the resulting object is still valid JSON. The URL names a repair asset, not
// the payload file name: the rules allow any .r/.bytes/.assets asset URL.
std::string WithRepair(const std::string& document, const std::string& array) {
    const std::string anchor = "    \"files\": [";
    const std::size_t at = document.find(anchor);
    if (at == std::string::npos) return {};
    std::string out = document;
    out.insert(at, "    \"repair\": [" + array + "],\n");
    return out;
}

// Inserts `"repair": <raw>` without the array wrapper, for shape tests.
std::string WithRepairRaw(const std::string& document, const std::string& raw) {
    const std::string anchor = "    \"files\": [";
    const std::size_t at = document.find(anchor);
    if (at == std::string::npos) return {};
    std::string out = document;
    out.insert(at, "    \"repair\": " + raw + ",\n");
    return out;
}

std::string RepairUrl(const manifestdoc::Spec& spec, std::size_t index) {
    return "https://github.com/nightfun-pixel/ap-launcher/releases/download/repair-" + spec.revision +
           "/payload-" + std::to_string(index) + ".r";
}

std::string LoopbackRepairUrl(std::size_t index) {
    return "http://127.0.0.1:9/repair/payload-" + std::to_string(index) + ".r";
}

std::string RepairEntries(const manifestdoc::Spec& spec, bool loopback) {
    std::string out;
    for (std::size_t i = 0; i < spec.files; ++i) {
        if (i != 0) out += ",";
        out += "{\"source\":\"" + manifestdoc::Source(i) + "\",\"url\":\"" +
               (loopback ? LoopbackRepairUrl(i) : RepairUrl(spec, i)) + "\",\"sha256\":\"" +
               manifestdoc::Sha(static_cast<char>('a' + (i % 6))) + "\",\"size\":" +
               std::to_string(2048 + i) + "}";
    }
    return out;
}

bool Parses(const std::string& text, blueward::Manifest& manifest, std::string& code) {
    std::string error;
    code.clear();
    return blueward::ParseManifest(text, manifest, error, &code);
}

bool ParsesWithCode(const std::string& text, const std::string& expectedCode, blueward::Manifest* manifest = nullptr) {
    blueward::Manifest parsed;
    std::string code;
    const bool ok = Parses(text, parsed, code);
    if (manifest) *manifest = parsed;
    return !ok && code == expectedCode;
}

bool SameLauncher(const blueward::Manifest& a, const blueward::Manifest& b) {
    return a.launcher.version == b.launcher.version && a.launcher.url == b.launcher.url &&
           a.launcher.sha256 == b.launcher.sha256 && a.launcher.size == b.launcher.size;
}

}  // namespace

void RunManifestConsistencyTests() {
    {
        // [RULE] PatchInfo::repair is accepted in schema 1 with every entry's four fields.
        manifestdoc::Spec spec;
        spec.schema = 1;
        spec.files = 5;
        spec.revision = "3330236";
        const std::string document = WithRepair(manifestdoc::Build(spec), RepairEntries(spec, false));
        blueward::Manifest manifest;
        std::string code;
        CHECK_MSG(Parses(document, manifest, code), code);
        CHECK(code.empty());
        CHECK(manifest.schema == 1);
        CHECK(manifest.patch.files.size() == 5);
    }
    {
        // [RULE] The same block is accepted in schema 2.
        manifestdoc::Spec spec;
        spec.schema = 2;
        spec.files = 5;
        spec.revision = "3330236";
        const std::string document = WithRepair(manifestdoc::Build(spec), RepairEntries(spec, false));
        blueward::Manifest manifest;
        std::string code;
        CHECK_MSG(Parses(document, manifest, code), code);
        CHECK(code.empty());
        CHECK(manifest.schema == 2);
        CHECK(manifest.patch.files.size() == 5);
    }
    {
        // [RULE] Loopback URLs are the test-only form of a canonical repair asset URL.
        manifestdoc::Spec spec;
        spec.schema = 1;
        spec.files = 5;
        spec.revision = "3330236";
        const std::string document = WithRepair(manifestdoc::Build(spec), RepairEntries(spec, true));
        blueward::Manifest manifest;
        std::string code;
        CHECK_MSG(Parses(document, manifest, code), code);
        CHECK(code.empty());
    }
    {
        // [RULE] The three allowed repair asset extensions are accepted: .r, .bytes and
        // .assets. The URL asset name is independent of the payload source name.
        manifestdoc::Spec spec;
        spec.schema = 1;
        spec.files = 5;
        spec.revision = "3330236";
        std::string entries = RepairEntries(spec, false);
        entries = ReplaceFirst(entries, "payload-0.r", "payload-0.bytes");
        entries = ReplaceFirst(entries, "payload-1.r", "payload-1.assets");
        blueward::Manifest manifest;
        std::string code;
        CHECK_MSG(Parses(WithRepair(manifestdoc::Build(spec), entries), manifest, code), code);
        CHECK(code.empty());
    }
    {
        // [RULE] Absent and empty `repair` are both allowed; absence means no repair entries.
        manifestdoc::Spec spec;
        spec.schema = 1;
        spec.files = 5;
        blueward::Manifest manifest;
        std::string code;
        CHECK_MSG(Parses(manifestdoc::Build(spec), manifest, code), code);
        CHECK(code.empty());

        spec.schema = 2;
        manifest = {};
        code.clear();
        CHECK_MSG(Parses(manifestdoc::Build(spec), manifest, code), code);
        CHECK(code.empty());
    }
    {
        // [RULE] An empty repair array is valid.
        manifestdoc::Spec spec;
        spec.schema = 1;
        spec.files = 5;
        blueward::Manifest manifest;
        std::string code;
        const std::string document = WithRepair(manifestdoc::Build(spec), "");
        CHECK_MSG(Parses(document, manifest, code), code);
        CHECK(code.empty());
    }
    {
        // [RULE] A top-level `repair` is not allowed: the block belongs under `patch`.
        // This is a schema error, not a repair-entry error, because the root object gained a key.
        manifestdoc::Spec spec;
        spec.schema = 1;
        spec.files = 5;
        std::string document = manifestdoc::Build(spec);
        const std::size_t close = document.find_last_of('}');
        CHECK(close != std::string::npos);
        document.insert(close, ",\n  \"repair\": []\n");
        CHECK(ParsesWithCode(document, "E_MANIFEST_SCHEMA"));
    }
    {
        // [RULE] Duplicate sources are rejected.
        manifestdoc::Spec spec;
        spec.schema = 1;
        spec.files = 5;
        const std::string one = "{\"source\":\"" + manifestdoc::Source(0) +
                                "\",\"url\":\"" + RepairUrl(spec, 0) + "\",\"sha256\":\"" +
                                manifestdoc::Sha('a') + "\",\"size\":2048}";
        const std::string document = WithRepair(manifestdoc::Build(spec), one + "," + one);
        CHECK(ParsesWithCode(document, "E_MANIFEST_REPAIR"));
    }
    {
        // [RULE] repair.sha256 must equal the matching file's before_sha256; a different
        // well-formed hash is E_MANIFEST_REPAIR, not a schema error.
        manifestdoc::Spec spec;
        spec.schema = 1;
        spec.files = 5;
        spec.revision = "3330236";
        std::string entries = RepairEntries(spec, false);
        const std::string beforeHash = manifestdoc::Sha('a');
        const std::string otherHash = manifestdoc::Sha('b');
        entries = ReplaceFirst(entries, "\"sha256\":\"" + beforeHash + "\"", "\"sha256\":\"" + otherHash + "\"");
        CHECK(entries.find("\"sha256\":\"" + otherHash + "\"") != std::string::npos);
        CHECK(ParsesWithCode(WithRepair(manifestdoc::Build(spec), entries), "E_MANIFEST_REPAIR"));
    }
    {
        // [RULE] repair.size must equal the matching file's before_size; a different
        // well-formed size is E_MANIFEST_REPAIR.
        manifestdoc::Spec spec;
        spec.schema = 2;
        spec.files = 5;
        spec.revision = "3330236";
        std::string entries = RepairEntries(spec, false);
        entries = ReplaceFirst(entries, "\"size\":2048", "\"size\":2049");
        CHECK(entries.find("\"size\":2049") != std::string::npos);
        CHECK(ParsesWithCode(WithRepair(manifestdoc::Build(spec), entries), "E_MANIFEST_REPAIR"));
    }
    {
        // [RULE] Every entry has exactly source, url, sha256, size. One missing field is enough.
        manifestdoc::Spec spec;
        spec.schema = 1;
        spec.files = 5;
        const std::string full = "{\"source\":\"" + manifestdoc::Source(0) +
                                 "\",\"url\":\"" + RepairUrl(spec, 0) + "\",\"sha256\":\"" +
                                 manifestdoc::Sha('a') + "\",\"size\":2048}";
        const std::string missing[] = {
            "{\"url\":\"" + RepairUrl(spec, 0) + "\",\"sha256\":\"" + manifestdoc::Sha('a') + "\",\"size\":2048}",
            "{\"source\":\"" + manifestdoc::Source(0) + "\",\"sha256\":\"" + manifestdoc::Sha('a') + "\",\"size\":2048}",
            "{\"source\":\"" + manifestdoc::Source(0) + "\",\"url\":\"" + RepairUrl(spec, 0) + "\",\"size\":2048}",
            "{\"source\":\"" + manifestdoc::Source(0) + "\",\"url\":\"" + RepairUrl(spec, 0) + "\",\"sha256\":\"" +
                manifestdoc::Sha('a') + "\"}",
        };
        for (const std::string& broken : missing) {
            CHECK(ParsesWithCode(WithRepair(manifestdoc::Build(spec), broken), "E_MANIFEST_REPAIR"));
        }
        CHECK(ParsesWithCode(WithRepair(manifestdoc::Build(spec), full + ",{\"source\":\"x.r\",\"url\":\"" +
                                                                        RepairUrl(spec, 0) +
                                                                        "\",\"sha256\":\"" + manifestdoc::Sha('a') +
                                                                        "\",\"size\":2048,\"extra\":1}"),
                             "E_MANIFEST_REPAIR"));
    }
    {
        // [RULE] A source that is not one of patch.files[].source is rejected.
        manifestdoc::Spec spec;
        spec.schema = 1;
        spec.files = 5;
        const std::string entry = "{\"source\":\"not-a-payload.r\",\"url\":\"" + RepairUrl(spec, 0) +
                                  "\",\"sha256\":\"" + manifestdoc::Sha('a') + "\",\"size\":2048}";
        CHECK(ParsesWithCode(WithRepair(manifestdoc::Build(spec), entry), "E_MANIFEST_REPAIR"));
    }
    {
        // [RULE] A source uses the PatchFile::source grammar and a unique name.
        manifestdoc::Spec spec;
        spec.schema = 1;
        spec.files = 5;
        const char* badSources[] = {"../vstring.bytes", "a/b.r", "..", "", "con.r", "a b.r"};
        for (const char* bad : badSources) {
            const std::string entry = "{\"source\":\"" + std::string(bad) + "\",\"url\":\"" + RepairUrl(spec, 0) +
                                      "\",\"sha256\":\"" + manifestdoc::Sha('a') + "\",\"size\":2048}";
            CHECK(ParsesWithCode(WithRepair(manifestdoc::Build(spec), entry), "E_MANIFEST_REPAIR"));
        }
    }
    {
        // [RULE] The URL must pass IsAllowedDownloadUrl: no foreign host, no plain HTTP on a
        // non-loopback host, no userinfo, no fragment, no path traversal.
        manifestdoc::Spec spec;
        spec.schema = 1;
        spec.files = 5;
        const std::string head = "{\"source\":\"" + manifestdoc::Source(0) + "\",\"url\":\"";
        const std::string tail = "\",\"sha256\":\"" + manifestdoc::Sha('a') + "\",\"size\":2048}";
        const char* badUrls[] = {
            "https://evil.example/repair/payload-0.r",
            "http://github.com/nightfun-pixel/ap-launcher/releases/download/repair-3330236/payload-0.r",
            "https://github.com.evil/repair/payload-0.r",
            "https://user:pass@github.com/nightfun-pixel/ap-launcher/releases/download/repair-3330236/payload-0.r",
            "https://github.com/nightfun-pixel/ap-launcher/releases/download/repair-3330236/payload-0.r#frag",
            "https://github.com/nightfun-pixel/ap-launcher/releases/download/repair-3330236/../payload-0.r",
        };
        for (const char* bad : badUrls) {
            CHECK(ParsesWithCode(WithRepair(manifestdoc::Build(spec), head + bad + tail), "E_MANIFEST_REPAIR"));
        }
    }
    {
        // [RULE] The repair URL must name a .r/.bytes/.assets asset.
        manifestdoc::Spec spec;
        spec.schema = 1;
        spec.files = 5;
        const std::string head = "{\"source\":\"" + manifestdoc::Source(0) + "\",\"url\":\"";
        const std::string tail = "\",\"sha256\":\"" + manifestdoc::Sha('a') + "\",\"size\":2048}";
        const char* badUrls[] = {
            "https://github.com/nightfun-pixel/ap-launcher/releases/download/repair-3330236/payload-0.zip",
            "https://github.com/nightfun-pixel/ap-launcher/releases/download/repair-3330236/payload-0",
        };
        for (const char* bad : badUrls) {
            CHECK(ParsesWithCode(WithRepair(manifestdoc::Build(spec), head + bad + tail), "E_MANIFEST_REPAIR"));
        }
    }
    {
        // [RULE] delta-manifest.hash is a real patch payload, so the repair pack and
        // the synthesized repair entry use the same .hash asset name.
        manifestdoc::Spec spec;
        spec.schema = 1;
        spec.files = 5;
        const std::string entry = "{\"source\":\"" + manifestdoc::Source(0) +
                                  "\",\"url\":\"https://github.com/nightfun-pixel/ap-launcher/releases/download/repair-3330236/payload-0.hash\"" +
                                  ",\"sha256\":\"" + manifestdoc::Sha('a') + "\",\"size\":2048}";
        blueward::Manifest parsed;
        std::string code;
        CHECK(Parses(WithRepair(manifestdoc::Build(spec), entry), parsed, code));
        CHECK(code.empty());
        CHECK(parsed.patch.repair.size() == 1);
        if (!parsed.patch.repair.empty()) CHECK(parsed.patch.repair[0].url.ends_with(".hash"));
    }
    {
        // [RULE] sha256 is lower-case 64 hex; size is 1..kPayloadSizeLimit.
        manifestdoc::Spec spec;
        spec.schema = 1;
        spec.files = 5;
        const std::string prefix = "{\"source\":\"" + manifestdoc::Source(0) + "\",\"url\":\"" + RepairUrl(spec, 0) +
                                   "\",\"sha256\":\"";
        const std::string suffix = "\",\"size\":2048}";
        const std::string badHashes[] = {
            "",
            "abc",
            std::string(64, 'A'),
            std::string(63, 'a'),
            std::string(65, 'a'),
            std::string(64, 'g'),
        };
        for (const std::string& bad : badHashes) {
            CHECK(ParsesWithCode(WithRepair(manifestdoc::Build(spec), prefix + bad + suffix), "E_MANIFEST_REPAIR"));
        }
        const std::string sizeHead = prefix + manifestdoc::Sha('a') + "\",\"size\":";
        const std::string sizes[] = {"0", "-1", "1073741825", "1.5", "\"2048\"", "true"};
        for (const std::string& bad : sizes) {
            CHECK(ParsesWithCode(WithRepair(manifestdoc::Build(spec), sizeHead + bad + "}"), "E_MANIFEST_REPAIR"));
        }
    }
    {
        // [RULE] `repair` must be an array of objects: an object, a scalar or a null value is
        // not an array; null/array entries are not objects.
        manifestdoc::Spec spec;
        spec.schema = 1;
        spec.files = 5;
        const std::string base = manifestdoc::Build(spec);
        for (const char* shape : {"{}", "null", "42", "\"x\""}) {
            CHECK(ParsesWithCode(WithRepairRaw(base, shape), "E_MANIFEST_REPAIR"));
        }
        for (const char* entry : {"null", "[]", "{}", "42"}) {
            CHECK(ParsesWithCode(WithRepair(base, entry), "E_MANIFEST_REPAIR"));
        }
    }
    {
        // [RULE] A repair block never widens the schema-1 payload window. Schema 1 still
        // refuses its 17th entry; schema 2 accepts 39 with the same repair block.
        manifestdoc::Spec wide;
        wide.schema = 1;
        wide.files = 39;
        wide.revision = "3330236";
        CHECK(ParsesWithCode(WithRepair(manifestdoc::Build(wide), RepairEntries(wide, false)),
                             "E_MANIFEST_SCHEMA"));

        manifestdoc::Spec wide2;
        wide2.schema = 2;
        wide2.files = 39;
        wide2.revision = "3330236";
        blueward::Manifest manifest;
        std::string code;
        CHECK_MSG(Parses(WithRepair(manifestdoc::Build(wide2), RepairEntries(wide2, false)), manifest, code), code);
        CHECK(code.empty());
        CHECK(manifest.patch.files.size() == 39);
    }
    {
        // [DETAIL] The launcher block is identical in the schema-1 and schema-2 documents of one
        // release. This proves the documents are comparable; it does not prove the release
        // side refuses a mismatch (see the NOTE at the top of this file).
        manifestdoc::Spec one;
        one.schema = 1;
        one.files = 5;
        one.revision = "3330236";
        one.launcherVersion = "0.1.13";
        manifestdoc::Spec two = one;
        two.schema = 2;
        blueward::Manifest first;
        blueward::Manifest second;
        std::string code;
        CHECK_MSG(Parses(manifestdoc::Build(one), first, code), code);
        CHECK_MSG(Parses(manifestdoc::Build(two), second, code), code);
        CHECK(SameLauncher(first, second));
        CHECK(first.launcher.version == "0.1.13");

        manifestdoc::Spec mismatch = two;
        mismatch.launcherVersion = "0.1.12";
        blueward::Manifest older;
        code.clear();
        CHECK_MSG(Parses(manifestdoc::Build(mismatch), older, code), code);
        CHECK(!SameLauncher(first, older));
        CHECK(older.launcher.version == "0.1.12");

        std::string shaMismatch = manifestdoc::Build(two);
        shaMismatch = ReplaceFirst(shaMismatch, manifestdoc::Sha('9'), std::string(64, '8'));
        blueward::Manifest shaDocument;
        code.clear();
        CHECK_MSG(Parses(shaMismatch, shaDocument, code), code);
        CHECK(!SameLauncher(first, shaDocument));

        std::string sizeMismatch = manifestdoc::Build(two);
        sizeMismatch = ReplaceFirst(sizeMismatch, "\"size\": 6000000", "\"size\": 6000001");
        blueward::Manifest sizeDocument;
        code.clear();
        CHECK_MSG(Parses(sizeMismatch, sizeDocument, code), code);
        CHECK(!SameLauncher(first, sizeDocument));
    }
}
