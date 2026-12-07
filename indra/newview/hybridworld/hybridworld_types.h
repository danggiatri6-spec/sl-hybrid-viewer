#pragma once

#include <cstdint>
#include <string>
#include <cmath>

namespace hybridworld
{

struct HWVec3
{
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;

    HWVec3() = default;
    HWVec3(float px, float py, float pz) : x(px), y(py), z(pz) {}

    HWVec3 operator+(const HWVec3& rhs) const { return {x + rhs.x, y + rhs.y, z + rhs.z}; }
    HWVec3 operator-(const HWVec3& rhs) const { return {x - rhs.x, y - rhs.y, z - rhs.z}; }
    HWVec3 operator*(float s) const { return {x * s, y * s, z * s}; }

    float lengthSquared() const { return x * x + y * y + z * z; }
    float length() const { return std::sqrt(lengthSquared()); }
};

struct HWQuat
{
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float w = 1.0f;

    static HWQuat fromYaw(float yaw_rad)
    {
        float half = yaw_rad * 0.5f;
        return {0.0f, 0.0f, std::sin(half), std::cos(half)};
    }
};

struct HybridTransform
{
    HWVec3 position;
    HWQuat rotation;
};

struct AvatarWorldState
{
    std::string avatar_id;
    HybridTransform sl_transform;           // Read-only snapshot from SL authoritative updates
    HybridTransform world_transform;        // Otherlife local controller or sync server pose
    HybridTransform presentation_transform; // Final render pose applied by adapter
    bool use_world_transform = false;
    bool sl_presence_valid = false;
    uint64_t last_sync_sequence = 0;
    uint64_t last_update_ms = 0;
};

enum class HybridModeState : uint8_t
{
    Disabled = 0,
    Entering,
    Active,
    Exiting,
    Failed
};

enum class MotionState : uint8_t
{
    Idle = 0,
    Walk,
    Run,
    Jump,
    Fall,
    Land,
    Fly
};

inline const char* motionStateToString(MotionState state)
{
    switch (state)
    {
        case MotionState::Idle: return "idle";
        case MotionState::Walk: return "walk";
        case MotionState::Run:  return "run";
        case MotionState::Jump: return "jump";
        case MotionState::Fall: return "fall";
        case MotionState::Land: return "land";
        case MotionState::Fly:  return "fly";
    }
    return "idle";
}

inline MotionState motionStateFromString(const std::string& str)
{
    if (str == "walk") return MotionState::Walk;
    if (str == "run")  return MotionState::Run;
    if (str == "jump") return MotionState::Jump;
    if (str == "fall") return MotionState::Fall;
    if (str == "land") return MotionState::Land;
    if (str == "fly")  return MotionState::Fly;
    return MotionState::Idle;
}


enum class HybridWorldRayHitKind : uint8_t
{
    RegisteredObject = 0,
    SceneAsset
};

// A scene-asset hit is identified by the loaded scene path plus node/primitive
// indices. Those indices are asset-local and must not be confused with an SL UUID
// or an Otherlife object UUID.
struct HybridWorldRay
{
    HWVec3 origin;
    HWVec3 direction;
};

struct HybridWorldRayHit
{
    HybridWorldRayHitKind kind = HybridWorldRayHitKind::RegisteredObject;
    std::string object_id;
    std::string asset_uri;
    int32_t asset_node_index = -1;
    int32_t asset_primitive_index = -1;
    float distance = 0.0f;
    HWVec3 world_position;
    HWVec3 world_normal;
};

} // namespace hybridworld
