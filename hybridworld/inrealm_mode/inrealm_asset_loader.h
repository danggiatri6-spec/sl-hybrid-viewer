/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

#pragma once

#include "inrealm_mode_types.h"
#include <cstdint>
#include <string>
#include <vector>

namespace hybridworld::inrealm {

struct SignedAssetGrant {
    std::string path;
    std::string sha256;
    std::string url;
    std::string media_type;
};

class InRealmAssetLoader {
public:
    static bool downloadAndVerifyGrant(
        const SignedAssetGrant& grant,
        std::vector<uint8_t>& out_bytes,
        std::string& out_error,
        std::size_t max_bytes = 64u * 1024u * 1024u
    );

    static bool decodeHeightmapPng(
        const std::vector<uint8_t>& png_bytes,
        uint32_t& out_width,
        uint32_t& out_height,
        std::vector<float>& out_normalized_heights,
        std::string& out_error
    );

    static bool decodeSplatmapPng(
        const std::vector<uint8_t>& png_bytes,
        uint32_t expected_width,
        uint32_t expected_height,
        std::vector<std::array<float, 3>>& out_weights,
        std::string& out_error
    );

    static bool parseWaterJson(
        const std::vector<uint8_t>& json_bytes,
        const std::string& scene_id,
        const std::array<float, 3>& anchor_pos,
        const std::array<float, 2>& default_size,
        WaterLayerSpec& out_water,
        std::string& out_error
    );
};

} // namespace hybridworld::inrealm
