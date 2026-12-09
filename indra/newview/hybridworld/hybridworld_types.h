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

#include <cstdint>
#include <string>
#include <vector>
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

// Rays passed to HybridWorldScene are expressed in InRealm scene-local coordinates.
struct HybridWorldRay
{
    HWVec3 origin;
    HWVec3 direction{0.0f, 0.0f, -1.0f};
};

// Hit positions and normals returned by HybridWorldScene::raycast are also
// expressed in InRealm scene-local coordinates (not SL presentation space).
struct HybridWorldRayHit
{
    std::string object_id;
    float distance = 0.0f;
    HWVec3 world_position;
    HWVec3 world_normal;
    bool is_gltf_asset = false;
    int gltf_node_index = -1;
    int gltf_primitive_index = -1;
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

// Provider-neutral, versioned identity/appearance descriptor. It deliberately
// contains no transient pose; pose remains in AvatarWorldState and runtime sync.
struct AvatarAppearanceAssetRef
{
    std::string provider;             // e.g. inrealm or an authorized local cache provider
    std::string asset_ref;            // opaque provider reference, never a raw SL inventory UUID
    std::string version;
    std::string content_sha256;
    std::string media_type;
    std::string authorization_scope;  // server-verifiable grant/scope identifier
};

struct HybridWorldAvatarDescriptor
{
    uint32_t schema_version = 1;
    std::string avatar_id;             // InRealm runtime identity
    std::string identity_provider;     // inrealm, secondlife-link, or another provider
    std::string identity_subject;      // provider-scoped opaque subject
    std::string display_name;
    std::vector<AvatarAppearanceAssetRef> appearance_assets;
};

struct AvatarWorldState
{
    std::string avatar_id;
    HybridTransform sl_transform;           // Read-only snapshot from SL authoritative updates
    HybridTransform world_transform;        // InRealm local controller or sync server pose
    HybridTransform presentation_transform; // Final render pose applied by adapter
    bool use_world_transform = false;
    bool sl_presence_valid = false;
    HybridTransform previous_world_transform;
    uint64_t previous_sync_timestamp_ms = 0;
    uint64_t last_sync_sequence = 0;
    uint64_t last_update_ms = 0;
    MotionState remote_motion_state = MotionState::Idle;
    bool remote_grounded = true;
};

enum class HybridModeState : uint8_t
{
    Disabled = 0,
    Entering,
    Active,
    Exiting,
    Failed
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

} // namespace hybridworld
