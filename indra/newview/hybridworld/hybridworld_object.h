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

struct HybridWorldRay
{
    HWVec3 origin;
    HWVec3 direction;
};

struct HybridWorldRayHit
{
    std::string object_id;
    float distance = 0.0f;
    HWVec3 world_position;
    HWVec3 world_normal;
};

bool isValidHybridWorldObjectId(const std::string& id);
bool isValidHybridWorldObjectTransform(const HybridWorldObjectTransform& transform);
bool isValidHybridWorldMaterial(const HybridWorldMaterial& material);
bool isApprovedHybridWorldAssetUri(const std::string& uri);

} // namespace hybridworld
