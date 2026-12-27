/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

#include "inrealm_scene_pack_policy.h"

#include <cstdlib>
#include <iostream>

namespace {
void check(bool ok, const char* label) {
    if (!ok) {
        std::cerr << "FAIL: " << label << std::endl;
        std::exit(1);
    }
}
}

int main() {
    using namespace hybridworld::inrealm::scene_pack;

    // Same basename in different directories must map to different asset files.
    const std::string a = safeModelFileName("C:\\Users\\Alice\\Models\\chair.glb");
    const std::string b = safeModelFileName("/home/bob/models/chair.glb");
    check(a != b, "different local paths do not collide");
    check(a == safeModelFileName("C:\\Users\\Alice\\Models\\chair.glb"), "deterministic filename");
    check(isValidModelAssetPath(modelAssetPathForLocalPath("C:\\Users\\Alice\\Models\\chair.glb")), "windows path asset path valid");

    // Malicious / non-ASCII / space / quote / CRLF filenames are neutralized.
    const std::string evil = safeModelFileName("../../evil\"\r\nX-Header: 1/房间 模型.glb");
    check(isValidModelAssetPath("assets/models/" + evil), "sanitized hostile name passes model asset path rules");
    check(evil.find("..") == std::string::npos && evil.find('/') == std::string::npos &&
          evil.find('"') == std::string::npos && evil.find('\r') == std::string::npos &&
          evil.find(' ') == std::string::npos, "no injection or traversal characters");

    const char* invalid_paths[] = {
        "assets/models/chair 1.glb", "assets/models/非ascii.glb", "assets/models/../x.glb",
        "assets/models//x.glb", "/assets/models/x.glb", "assets\\models\\x.glb",
        "models/x.glb", "assets/models/x.exe", "assets/models/x.glb:evil", ""
    };
    for (const char* p : invalid_paths) {
        check(!isValidModelAssetPath(p), "invalid asset path rejected");
    }
    check(isValidModelAssetPath("assets/models/Chair_A-1.glb"), "valid glb accepted");
    check(isValidModelAssetPath("assets/models/tree_1.gltf"), "valid gltf accepted");

    // UTF-8 codepoint truncation for Python len() <= 160 contract.
    std::string cjk;
    for (int i = 0; i < 200; ++i) cjk += "\xE9\x9B\xAA"; // 雪 (3-byte UTF-8)
    const std::string cut = truncateUtf8Codepoints(cjk, 160);
    check(cut.size() == 480, "160 codepoints of 3-byte char = 480 bytes");
    check(cut.back() == static_cast<char>(0xAA), "no partial codepoint at end");
    check(isAllWhitespace("   \t"), "whitespace only detected");
    check(!isAllWhitespace("ok"), "non-blank title ok");

    check(normalizeApiBase(" http://127.0.0.1:8000/// ") == "http://127.0.0.1:8000", "api base trailing slash normalization");
    return 0;
}
