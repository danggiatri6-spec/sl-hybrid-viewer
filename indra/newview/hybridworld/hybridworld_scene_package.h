/**
 * @file
 * @brief InRealm HybridWorld source code
 *
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm HybridWorld Source Code
 * Copyright (C) 2026 InRealm contributors.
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
 * $/LicenseInfo$
 */

#pragma once

#include "hybridworld_character_controller.h"

#include <string>
#include <vector>

namespace hybridworld
{

struct HybridWorldScenePackageManifest
{
    uint32_t schema_version = 0;
    std::string scene_id;
    std::string scene_version;
    std::string scene_file;
    std::string scene_sha256;
    std::string coordinate_system;
    std::string collision_file;
    std::string collision_sha256;
    std::string heightmap_file;
    std::string heightmap_sha256;
    std::string license;
    std::string source;
    HWVec3 spawn{0.0f, 0.0f, 0.0f};
    float spawn_yaw = 0.0f; // radians, scene-local Z-up yaw
    float ground_z = 0.0f;
};

// Parses the deliberately small, flat JSON manifest schema. Unknown fields,
// duplicate fields, escaped path strings, and unsupported schema versions fail closed.
bool parseScenePackageManifest(const std::string& json,
                               HybridWorldScenePackageManifest& out_manifest,
                               std::string& out_error);

// Resolve a package-relative path and ensure it remains inside the package root.
// The target must exist; canonicalization also prevents symlink escapes.
bool resolveScenePackagePath(const std::string& package_root,
                             const std::string& relative_path,
                             std::string& out_absolute_path,
                             std::string& out_error);

// CSV format: min_x,min_y,min_z,max_x,max_y,max_z,is_ramp
// Blank lines and lines beginning with '#' are ignored.
bool parseSceneHeightmapCsv(const std::string& csv, HeightField& out_heightfield, std::string& out_error);

bool verifyScenePackageFileSha256(const std::string& path, const std::string& expected_hex, std::string& out_error);

bool parseSceneCollisionCsv(const std::string& csv,
                            std::vector<AABBCollider>& out_colliders,
                            std::string& out_error);

} // namespace hybridworld
