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
struct HybridWorldObject
{
    std::string id;
    HybridWorldObjectKind kind = HybridWorldObjectKind::Primitive;
    HybridWorldPrimitiveShape primitive_shape = HybridWorldPrimitiveShape::Box;
    HybridTransform transform;
    std::string asset_uri;
    uint64_t revision = 1;
};

bool isValidHybridWorldObjectId(const std::string& id);
bool isValidHybridWorldTransform(const HybridTransform& transform);
bool isApprovedHybridWorldAssetUri(const std::string& uri);

} // namespace hybridworld
