/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

// Pure C++17 limits & header-validation policy for InRealm cloud assets.
// No LL / OpenSSL / tinygltf dependencies -> directly unit-testable with g++.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace hybridworld::inrealm::policy
{
constexpr std::size_t kMaxGrantDownloadBytes = 64ull * 1024 * 1024;      // 64 MiB
constexpr std::size_t kMaxHeightmapPngBytes = 16ull * 1024 * 1024;       // 16 MiB
constexpr std::uint32_t kMaxHeightmapDim = 2048;
constexpr std::uint64_t kMaxHeightmapPixels = 4ull * 1024 * 1024;        // 4 MP

constexpr std::size_t kMaxSplatmapPngBytes = 32ull * 1024 * 1024;        // 32 MiB
constexpr std::uint32_t kMaxSplatmapDim = 4096;
constexpr std::uint64_t kMaxSplatmapPixels = 16ull * 1024 * 1024;        // 16 MP

constexpr std::size_t kMaxWaterJsonBytes = 1024 * 1024;                  // 1 MiB

constexpr std::size_t kMaxGlbBytes = 128ull * 1024 * 1024;               // 128 MiB
constexpr std::uint64_t kMaxGlbNodes = 20000;
constexpr std::uint64_t kMaxGlbMeshes = 10000;
constexpr std::uint64_t kMaxGlbPrimitives = 50000;
constexpr std::uint64_t kMaxGlbVertices = 8000000;                       // 8M POSITION vertices
constexpr std::size_t kMaxGlbImages = 256;
constexpr std::uint32_t kMaxGlbImageDim = 4096;
constexpr std::uint64_t kMaxGlbImagePixels = 16ull * 1024 * 1024;        // 16 MP per texture
constexpr std::uint64_t kMaxGlbTotalImagePixels = 128ull * 1024 * 1024;  // 128 MP total decoded RGBA

inline bool isValidSha256Hex(std::string_view s)
{
    if (s.size() != 64) return false;
    for (const char c : s)
    {
        const bool digit = (c >= '0' && c <= '9');
        const bool hex_lc = (c >= 'a' && c <= 'f');
        const bool hex_uc = (c >= 'A' && c <= 'F');
        if (!digit && !hex_lc && !hex_uc) return false;
    }
    return true;
}

inline bool validateDownloadSize(std::size_t size, std::size_t max_bytes, std::string& err)
{
    if (size == 0) { err = "Asset payload is empty"; return false; }
    if (size > max_bytes || size > static_cast<std::size_t>(0x7fffffff))
    {
        err = "Asset download exceeds maximum allowed byte size (" + std::to_string(max_bytes) + ")";
        return false;
    }
    return true;
}

inline std::uint32_t readBe32(const std::vector<std::uint8_t>& b, std::size_t offset)
{
    return (static_cast<std::uint32_t>(b[offset]) << 24)
        | (static_cast<std::uint32_t>(b[offset + 1]) << 16)
        | (static_cast<std::uint32_t>(b[offset + 2]) << 8)
        | static_cast<std::uint32_t>(b[offset + 3]);
}

struct PngIhdr
{
    std::uint32_t width{0};
    std::uint32_t height{0};
};

// Parse PNG signature + first IHDR chunk without decoding pixel data.
inline bool parsePngIhdr(const std::vector<std::uint8_t>& bytes, PngIhdr& out, std::string& err)
{
    static constexpr std::uint8_t kSig[8] = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
    if (bytes.size() < 33) { err = "PNG file too small for IHDR header"; return false; }
    for (int i = 0; i < 8; ++i)
    {
        if (bytes[i] != kSig[i]) { err = "Invalid PNG signature"; return false; }
    }
    if (readBe32(bytes, 8) != 13 ||
        bytes[12] != 'I' || bytes[13] != 'H' || bytes[14] != 'D' || bytes[15] != 'R')
    {
        err = "PNG first chunk is not IHDR length 13";
        return false;
    }
    out.width = readBe32(bytes, 16);
    out.height = readBe32(bytes, 20);
    if (out.width == 0 || out.height == 0)
    {
        err = "PNG IHDR dimensions must be non-zero";
        return false;
    }
    return true;
}

inline bool validatePngDims(std::uint32_t w, std::uint32_t h,
    std::uint32_t max_dim, std::uint64_t max_pixels, std::uint32_t min_dim, std::string& err)
{
    if (w < min_dim || h < min_dim) { err = "PNG dimensions below minimum"; return false; }
    if (w > max_dim || h > max_dim)
    {
        err = "PNG dimension exceeds max side " + std::to_string(max_dim);
        return false;
    }
    if (static_cast<std::uint64_t>(w) * static_cast<std::uint64_t>(h) > max_pixels)
    {
        err = "PNG total pixel count exceeds limit";
        return false;
    }
    return true;
}

inline bool validateHeightmapPngHeader(const std::vector<std::uint8_t>& bytes,
    std::uint32_t& out_w, std::uint32_t& out_h, std::string& err)
{
    if (!validateDownloadSize(bytes.size(), kMaxHeightmapPngBytes, err)) return false;
    PngIhdr ihdr;
    if (!parsePngIhdr(bytes, ihdr, err)) return false;
    if (!validatePngDims(ihdr.width, ihdr.height, kMaxHeightmapDim, kMaxHeightmapPixels, 2, err)) return false;
    out_w = ihdr.width;
    out_h = ihdr.height;
    return true;
}

inline bool validateSplatmapPngHeader(const std::vector<std::uint8_t>& bytes,
    std::uint32_t expected_w, std::uint32_t expected_h, std::string& err)
{
    if (!validateDownloadSize(bytes.size(), kMaxSplatmapPngBytes, err)) return false;
    PngIhdr ihdr;
    if (!parsePngIhdr(bytes, ihdr, err)) return false;
    if (!validatePngDims(ihdr.width, ihdr.height, kMaxSplatmapDim, kMaxSplatmapPixels, 1, err)) return false;
    if (ihdr.width != expected_w || ihdr.height != expected_h)
    {
        err = "Splatmap IHDR dimensions do not match expected dimensions";
        return false;
    }
    return true;
}

inline bool isFiniteInRange(float v, float lo, float hi)
{
    // std::isfinite without <cmath> ambiguity: NaN != itself; +/-inf fails bounds.
    return (v == v) && (v >= lo) && (v <= hi);
}

inline bool validateWaterJsonSize(std::size_t size, std::string& err)
{
    if (size == 0) { err = "water.json is empty"; return false; }
    if (size > kMaxWaterJsonBytes) { err = "water.json exceeds 1 MiB limit"; return false; }
    return true;
}

inline bool validateGlbModelLimits(
    std::size_t byte_size,
    std::uint64_t node_count,
    std::uint64_t mesh_count,
    std::uint64_t primitive_count,
    std::uint64_t vertex_count,
    const std::vector<std::pair<std::uint32_t, std::uint32_t>>& image_dims,
    std::string& err)
{
    if (byte_size == 0 || byte_size > kMaxGlbBytes)
    {
        err = "GLB file size exceeds 128 MiB limit (or is empty)";
        return false;
    }
    if (node_count > kMaxGlbNodes || mesh_count > kMaxGlbMeshes)
    {
        err = "GLB node or mesh count exceeds limit";
        return false;
    }
    if (primitive_count > kMaxGlbPrimitives || vertex_count > kMaxGlbVertices)
    {
        err = "GLB primitive or vertex count exceeds limit";
        return false;
    }
    if (image_dims.size() > kMaxGlbImages)
    {
        err = "GLB embedded texture image count exceeds limit";
        return false;
    }
    std::uint64_t total_px = 0;
    for (const auto& wh : image_dims)
    {
        const std::uint64_t w = wh.first;
        const std::uint64_t h = wh.second;
        if (w == 0 || h == 0) continue; // placeholder without decoded size
        if (w > kMaxGlbImageDim || h > kMaxGlbImageDim)
        {
            err = "GLB texture dimension exceeds 4096px";
            return false;
        }
        const std::uint64_t px = w * h;
        if (px > kMaxGlbImagePixels) { err = "GLB single texture pixel budget exceeded"; return false; }
        total_px += px;
        if (total_px > kMaxGlbTotalImagePixels)
        {
            err = "GLB total texture pixel budget exceeded (risk of VRAM exhaustion)";
            return false;
        }
    }
    return true;
}
} // namespace hybridworld::inrealm::policy
