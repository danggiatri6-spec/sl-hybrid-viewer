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

#include "hybridworld_types.h"
#include <cstdint>
#include <string>

namespace hybridworld
{

enum class HybridWorldObjectKind : uint8_t
{
    Primitive = 0,
    GltfInstance = 1
};

enum class HybridWorldPrimitiveShape : uint8_t
{
    Box = 0,
    Sphere,
    Cylinder,
    Cone,
    Torus
};

enum class HybridWorldAlphaMode : uint8_t
{
    Opaque = 0,
    Mask,
    Blend
};

// Renderer-neutral glTF-style material data owned by InRealm, not by an SL object.
// Texture references are validated here; fetching/binding them is a separate asset-pipeline step.
struct HybridWorldMaterial
{
    float base_color[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    float metallic_factor = 0.0f;
    float roughness_factor = 1.0f;
    HybridWorldAlphaMode alpha_mode = HybridWorldAlphaMode::Opaque;
    float alpha_cutoff = 0.5f;
    std::string base_color_texture_uri;
};

// IDs are InRealm-issued UUID strings. SL local IDs and asset UUIDs are never used here.
struct HybridWorldObjectTransform
{
    HWVec3 position;
    HWQuat rotation;
    HWVec3 scale{1.0f, 1.0f, 1.0f};
};

struct HybridWorldObject
{
    std::string id;
    HybridWorldObjectKind kind = HybridWorldObjectKind::Primitive;
    HybridWorldPrimitiveShape primitive_shape = HybridWorldPrimitiveShape::Box;
    HybridWorldObjectTransform transform;
    HybridWorldMaterial material;
    std::string asset_uri;
    uint64_t revision = 1;
};

bool isValidHybridWorldObjectId(const std::string& id);
bool isValidHybridWorldObjectTransform(const HybridWorldObjectTransform& transform);
bool isValidHybridWorldMaterial(const HybridWorldMaterial& material);
bool isApprovedHybridWorldAssetUri(const std::string& uri);
// Validate the complete wire/domain object before it enters the authoritative scene registry.
bool isValidHybridWorldObject(const HybridWorldObject& object);

} // namespace hybridworld
