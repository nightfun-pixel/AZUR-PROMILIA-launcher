#pragma once
// Manifest documents for the compatibility tests. The same bytes are parsed by the current
// launcher (tests/test_manifest.cpp) and by the real 0.1.9 parser in tests/old/ (tests/test_legacy.cpp),
// so what a release publishes and what an installed launcher accepts are checked against one
// document, not two hand-kept copies.
//
// The fifteen r14 sources are the published set; everything past them is synthetic, so a
// document can grow to the 29-payload r16 set without touching a real game file.

#include <cstddef>
#include <string>

namespace manifestdoc {

inline const char* kLauncherUrl =
    "https://github.com/nightfun-pixel/ap-launcher/releases/latest/download/BLUEWARD.exe";

// The r14 payload set in release order, fifteen names.
inline const char* kR14Sources[] = {
    "vstring.bytes",     "table_data.bytes", "static-text.r",  "startup.r",
    "onest-font.r",      "font-a00.r",       "font-b00.r",     "settings-ui.r",
    "sdk-text.r",        "creature-box.r",   "pet-sort-filter.r", "book-page.r",
    "inventory-ui.r",    "delta-manifest.bytes", "delta-manifest.hash"};

struct Spec {
    std::string revision = "3299062";
    std::string launcherVersion = "0.1.11";
    std::size_t files = 15;
    int schema = 1;           // 1 or 2
    std::string tagSuffix;    // "" = patch-<rev>, "-r16" = the wide release's own tag
};

inline std::string Source(std::size_t index) {
    if (index < sizeof(kR14Sources) / sizeof(kR14Sources[0])) return kR14Sources[index];
    return "extra-" + std::to_string(index) + ".bytes";
}

// A unique, safe target under AzurPromiliaJP_Data/ with a unique basename.
inline std::string Target(std::size_t index) {
    return "AzurPromiliaJP_Data/.res/compat_package/BundleFiles/payload-" +
           std::to_string(index) + ".r";
}

inline std::string Sha(char digit) { return std::string(64, digit); }

inline std::string Files(const Spec& spec) {
    std::string text;
    for (std::size_t i = 0; i < spec.files; ++i) {
        if (i != 0) text += ",";
        text += "\n      {\"source\":\"" + Source(i) + "\",\"target\":\"" + Target(i) +
                "\",\"before_sha256\":\"" + Sha(static_cast<char>('a' + (i % 6))) +
                "\",\"before_size\":" + std::to_string(2048 + i) + ",\"sha256\":\"" +
                Sha(static_cast<char>('1' + (i % 6))) + "\",\"size\":" +
                std::to_string(4096 + i);
        if (spec.schema == 2) {
            text += ",\"delta\":{\"codec\":\"zstd-patch\",\"frame\":1,\"sha256\":\"" +
                    Sha(static_cast<char>('0' + (i % 6))) + "\",\"size\":" +
                    std::to_string(1024 + i) + "}";
        }
        text += "}";
    }
    return text + "\n    ";
}

// One document.  schema 1 is exactly the shape every released launcher parses; schema 2 adds
// mode/fallback and the per-file delta block and is what 0.1.11 reads first.
inline std::string Build(const Spec& spec) {
    const bool delta = spec.schema == 2;
    const std::string tag = "patch-" + spec.revision + spec.tagSuffix;
    const std::string patchUrl =
        "https://github.com/nightfun-pixel/ap-launcher/releases/download/" + tag + "/" + tag +
        (delta ? "-delta.zip" : ".zip");
    std::string text = "{\n  \"schema\": " + std::to_string(spec.schema) + ",\n";
    text += "  \"launcher\": {\n    \"version\": \"" + spec.launcherVersion +
            "\",\n    \"url\": \"" + kLauncherUrl + "\",\n    \"sha256\": \"" + Sha('9') +
            "\",\n    \"size\": 6000000\n  },\n";
    text += "  \"patch\": {\n    \"version\": \"2026.12.09-1\",\n";
    text += "    \"game_version\": \"1.0.2\",\n";
    text += "    \"resource_revision\": \"" + spec.revision + "\",\n";
    if (delta) {
        text += "    \"mode\": \"delta\",\n";
        text += "    \"url\": \"" + patchUrl + "\",\n";
        text += "    \"sha256\": \"" + Sha('2') + "\",\n    \"size\": 71000000,\n";
        text += "    \"fallback\": {\"url\": \"https://github.com/nightfun-pixel/ap-launcher/"
                "releases/download/" + tag + "/" + tag +
                ".zip\", \"sha256\": \"" + Sha('3') + "\", \"size\": 372759668},\n";
    } else {
        text += "    \"url\": \"" + patchUrl + "\",\n";
        text += "    \"sha256\": \"" + Sha('2') + "\",\n    \"size\": 372759668,\n";
    }
    text += "    \"files\": [" + Files(spec) + "]\n  }\n}\n";
    return text;
}

}  // namespace manifestdoc
