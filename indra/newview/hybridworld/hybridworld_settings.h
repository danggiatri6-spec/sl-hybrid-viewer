/**
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * Second Life Viewer Source Code
 * Copyright (C) 2026, SL Hybrid Viewer contributors.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation;
 * version 2.1 of the License only.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 *
 * $/LicenseInfo$
 */

#pragma once

#include <string>

namespace hybridworld
{

struct HybridWorldSettings
{
    std::string scene_path;

    // InRealm Control Plane configuration. Empty values mean not configured.
    std::string api_base_url;
    // Deployment-trusted Scene Origin; never populated from world/package metadata.
    std::string scene_origin_url;
    // Absolute local directory for verified, content-addressed scene packages.
    std::string scene_cache_root;
    std::string device_client_id = "sl-hybrid-viewer";
    std::string world_id;
    std::string scene_package_id;
    std::string room_key = "main";

    // Explicitly test-only transport setting; never used for production runtime.
    std::string test_sync_ws_url;

    bool hide_sl_terrain = true;
    bool hide_sl_water = true;
    bool hide_sl_sky_geometry = true;
    bool hide_sl_world_objects = true;
    bool preserve_hud = true;
    bool preserve_name_tags = true;
    bool preserve_avatar_shadows = true;
    bool convert_gltf_y_up_to_z_up = true;
};

} // namespace hybridworld
