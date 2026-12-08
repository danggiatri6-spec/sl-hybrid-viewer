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

// IDs are Otherlife-issued UUID strings. SL local IDs and asset UUIDs are never used here.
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
bool isApprovedHybridWorldAssetUri(const std::string& uri);

} // namespace hybridworld
