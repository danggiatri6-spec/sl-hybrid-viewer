#pragma once

#include <array>
#include <cmath>
#include <optional>
#include <string>

namespace hybridworld::inrealm {

struct SceneRootSpec
{
    std::string id{"scene_root"};
    std::array<float, 3> pivot{0.0f, 0.0f, 0.0f};
    float rotation_yaw_deg{0.0f};
    std::string alignment{"parcel_center"};      // "parcel_center" | "manual_anchor"
    std::string elevation_mode{"parcel_ground"}; // "parcel_ground" | "fixed_altitude"
};

struct BindingPlacementSpec
{
    std::string placement_mode{"parcel_center"}; // "parcel_center" | "manual_anchor"
    std::array<float, 3> offset{0.0f, 0.0f, 0.0f};
    float rotation_yaw_deg{0.0f};
    std::string elevation_mode{"parcel_ground"}; // "parcel_ground" | "fixed_altitude"
    std::optional<float> fixed_altitude_m;
    std::array<float, 3> anchor_position{0.0f, 0.0f, 0.0f}; // Legacy manual_anchor compatibility
};

struct ComputedRootTransform
{
    bool valid{false};
    std::array<float, 3> world_root{0.0f, 0.0f, 0.0f}; // T = P + O - R * p
    float world_yaw_deg{0.0f};
    float world_yaw_rad{0.0f};
    std::array<float, 3> pivot{0.0f, 0.0f, 0.0f};
    std::string placement_mode{"parcel_center"};
    std::string elevation_mode{"parcel_ground"};
    std::string error;
};

inline bool isFiniteVec3(const std::array<float, 3>& v)
{
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

inline std::array<float, 3> rotateYawZ(const std::array<float, 3>& v, float yaw_rad)
{
    const float c = std::cos(yaw_rad);
    const float s = std::sin(yaw_rad);
    return {
        v[0] * c - v[1] * s,
        v[0] * s + v[1] * c,
        v[2]
    };
}

/**
 * Compute the single authoritative SL Z-up SceneRoot world transform:
 *
 *   T = P + O - R * p
 *
 * - parcel_center + parcel_ground: P = (parcelCenterX, parcelCenterY, nativeGroundZ)
 * - parcel_center + fixed_altitude: P = (parcelCenterX, parcelCenterY, fixedAltitudeM)
 *   (NEVER adds nativeGroundZ on top of fixedAltitudeM)
 * - manual_anchor: P = binding.anchor_position (legacy compatible)
 *
 * Fails safely (returns valid=false with error) if required parcel center or
 * ground height is missing/NaN — never guesses coordinates.
 */
inline ComputedRootTransform computeRootTransform(
    const BindingPlacementSpec& binding,
    const SceneRootSpec& root,
    const std::optional<std::array<float, 3>>& parcel_center_and_ground)
{
    ComputedRootTransform out;
    out.placement_mode = binding.placement_mode.empty() ? root.alignment : binding.placement_mode;
    if (out.placement_mode != "manual_anchor")
    {
        out.placement_mode = "parcel_center";
    }

    out.elevation_mode = binding.elevation_mode.empty() ? root.elevation_mode : binding.elevation_mode;
    if (out.elevation_mode != "fixed_altitude")
    {
        out.elevation_mode = "parcel_ground";
    }

    if (!isFiniteVec3(binding.offset) || !isFiniteVec3(root.pivot) ||
        !std::isfinite(binding.rotation_yaw_deg) || !std::isfinite(root.rotation_yaw_deg))
    {
        out.error = "Non-finite SceneRoot offset, pivot, or yaw";
        return out;
    }

    std::array<float, 3> P{0.0f, 0.0f, 0.0f};
    if (out.placement_mode == "manual_anchor")
    {
        if (!isFiniteVec3(binding.anchor_position))
        {
            out.error = "manual_anchor placement has invalid anchor_position";
            return out;
        }
        P = binding.anchor_position;
    }
    else
    {
        if (!parcel_center_and_ground.has_value() || !isFiniteVec3(*parcel_center_and_ground))
        {
            out.error = "parcel_center placement requires valid parcel AABB center and ground height";
            return out;
        }
        P = *parcel_center_and_ground;
    }

    if (out.elevation_mode == "fixed_altitude")
    {
        if (!binding.fixed_altitude_m.has_value() || !std::isfinite(*binding.fixed_altitude_m))
        {
            if (out.placement_mode == "manual_anchor")
            {
                P[2] = binding.anchor_position[2];
            }
            else
            {
                out.error = "fixed_altitude elevation_mode requires finite fixed_altitude_m";
                return out;
            }
        }
        else
        {
            // Absolute world altitude: never add ground height again.
            P[2] = *binding.fixed_altitude_m;
        }
    }

    constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
    out.world_yaw_deg = binding.rotation_yaw_deg + root.rotation_yaw_deg;
    out.world_yaw_rad = out.world_yaw_deg * kDegToRad;
    out.pivot = root.pivot;

    const auto rotated_pivot = rotateYawZ(root.pivot, out.world_yaw_rad);
    out.world_root = {
        P[0] + binding.offset[0] - rotated_pivot[0],
        P[1] + binding.offset[1] - rotated_pivot[1],
        P[2] + binding.offset[2] - rotated_pivot[2]
    };
    out.valid = true;
    return out;
}

inline std::array<float, 3> transformLocalPointToWorld(
    const ComputedRootTransform& t,
    const std::array<float, 3>& local_pos)
{
    const auto r = rotateYawZ(local_pos, t.world_yaw_rad);
    return {
        t.world_root[0] + r[0],
        t.world_root[1] + r[1],
        t.world_root[2] + r[2]
    };
}

} // namespace hybridworld::inrealm
