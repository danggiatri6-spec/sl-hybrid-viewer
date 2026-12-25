/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

#pragma once

// Pure std C++17 helpers for Scene Pack v1 asset naming and validation.
// No Linden or Boost headers so this policy can be compiled and unit-tested
// standalone with a standard C++17 compiler.

#include <cstdint>
#include <cstddef>
#include <string>

namespace hybridworld::inrealm::scene_pack {

inline uint64_t fnv1a64(const std::string& text) {
    uint64_t hash = 14695981039346656037ull;
    for (unsigned char c : text) {
        hash ^= static_cast<uint64_t>(c);
        hash *= 1099511628211ull;
    }
    return hash;
}

inline std::string shortPathHashHex(const std::string& path) {
    static const char kHex[] = "0123456789abcdef";
    const uint64_t h = fnv1a64(path);
    std::string out(8, '0');
    for (int i = 0; i < 8; ++i) {
        out[i] = kHex[(h >> (28 - i * 4)) & 0x0F];
    }
    return out;
}

// Produce an ASCII-only .glb/.gltf filename with a deterministic path hash so
// two files sharing a basename in different folders never overwrite each other.
// Safe for Content-Disposition headers and Scene Pack _asset_path validation.
inline std::string safeModelFileName(const std::string& local_path) {
    const size_t slash = local_path.find_last_of("/\\");
    const std::string base = slash == std::string::npos ? local_path : local_path.substr(slash + 1);
    const size_t dot = base.find_last_of('.');

    std::string stem = dot == std::string::npos ? base : base.substr(0, dot);
    std::string ext = dot == std::string::npos ? ".glb" : base.substr(dot);
    for (char& ch : ext) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    if (ext != ".gltf") ext = ".glb";

    std::string clean;
    bool last_dash = true; // trim leading dashes
    for (unsigned char ch : stem) {
        if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_') {
            clean.push_back(static_cast<char>(ch));
            last_dash = false;
        } else if (!last_dash) {
            clean.push_back('-');
            last_dash = true;
        }
        if (clean.size() >= 48) break;
    }
    while (!clean.empty() && clean.back() == '-') clean.pop_back();
    if (clean.empty()) clean = "model";

    return clean + "-" + shortPathHashHex(local_path) + ext;
}

inline std::string modelAssetPathForLocalPath(const std::string& local_path) {
    return "assets/models/" + safeModelFileName(local_path);
}

// Mirrors backend packages/scene_pack/inrealm_scene_pack.py:_asset_path(model=True).
inline bool isValidModelAssetPath(const std::string& value) {
    const std::string prefix = "assets/models/";
    if (value.size() < prefix.size() + 5 || value.size() > 512) return false;
    if (value.compare(0, prefix.size(), prefix) != 0) return false;
    const bool suffix_ok =
        (value.size() >= 4 && value.compare(value.size() - 4, 4, ".glb") == 0) ||
        (value.size() >= 5 && value.compare(value.size() - 5, 5, ".gltf") == 0);
    if (!suffix_ok) return false;

    size_t start = 0;
    while (start <= value.size()) {
        const size_t pos = value.find('/', start);
        const std::string part = pos == std::string::npos
            ? value.substr(start) : value.substr(start, pos - start);
        if (part.empty() || part == "." || part == "..") return false;
        if (pos == std::string::npos) break;
        start = pos + 1;
    }

    for (unsigned char c : value) {
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                        (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-' || c == '/';
        if (!ok) return false;
    }
    return true;
}

// Python len() counts Unicode code points (<=160). Count UTF-8 lead bytes and
// never cut inside a multi-byte sequence.
inline std::string truncateUtf8Codepoints(const std::string& s, size_t max_codepoints) {
    size_t count = 0;
    size_t i = 0;
    while (i < s.size()) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        size_t step = 1;
        if ((c & 0x80) == 0) step = 1;
        else if ((c & 0xE0) == 0xC0) step = 2;
        else if ((c & 0xF0) == 0xE0) step = 3;
        else if ((c & 0xF8) == 0xF0) step = 4;
        if (i + step > s.size()) step = 1;
        if (count >= max_codepoints) return s.substr(0, i);
        ++count;
        i += step;
    }
    return s;
}

inline bool isAllWhitespace(const std::string& s) {
    for (unsigned char c : s) {
        if (c != ' ' && c != '\t' && c != '\n' && c != '\r') return false;
    }
    return true;
}

inline std::string normalizeApiBase(std::string base) {
    while (!base.empty() && (base.back() == '/' || base.back() == ' ' || base.back() == '\t')) base.pop_back();
    while (!base.empty() && (base.front() == ' ' || base.front() == '\t')) base.erase(base.begin());
    return base;
}

} // namespace hybridworld::inrealm::scene_pack
