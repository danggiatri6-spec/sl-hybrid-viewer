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

#include "hybridworld_interfaces.h"
#include "hybridworld_input_router.h"
#include "hybridworld_types.h"
#include <vector>

namespace hybridworld
{

struct HeightField
{
    uint32_t width = 0;
    uint32_t height = 0;
    float origin_x = 0.0f;
    float origin_y = 0.0f;
    float cell_size = 1.0f;
    std::vector<float> samples;
};

struct AABBCollider
{
    HWVec3 min_pt;
    HWVec3 max_pt;
    bool is_ramp = false; // If true, linearly interpolates top Z from min_pt.z to max_pt.z along +X
};

enum class GroundSurfaceType : uint8_t
{
    DefaultPlane = 0,
    HeightField,
    Collider,
    Ramp
};

struct GroundSurfaceSample
{
    bool hit = false;
    float height = 0.0f;
    HWVec3 normal{0.0f, 0.0f, 1.0f};
    GroundSurfaceType type = GroundSurfaceType::DefaultPlane;
    uint32_t surface_id = 0; // Query-local ID; not a persistent scene/entity identifier.
    bool walkable = true;
};

class HybridWorldCharacterController : public ILocomotionProvider
{
public:
    void reset(const HWVec3& spawn_pos, float yaw_rad = 0.0f) override;
    void restoreCheckpoint(const HybridTransform& pose, const HWVec3& velocity, bool grounded);
    void setColliders(std::vector<AABBCollider> colliders);
    void setHeightField(HeightField height_field);
    void clearHeightField() { mHeightField = HeightField{}; }
    void setGroundZ(float ground_z) { if (std::isfinite(ground_z)) mDefaultGroundZ = ground_z; }
    GroundSurfaceSample queryGroundSurface(const HWVec3& pos) const;
    GroundSurfaceSample queryGroundSurface(const HWVec3& pos, float max_surface_height) const;

    void step(float dt_sec, const MovementInputState& input) override;
    void setMovementHeading(float yaw_rad)
    {
        if (std::isfinite(yaw_rad))
            mMovementHeading = yaw_rad;
    }


    HybridTransform getTransform() const override;
    const HWVec3& getPosition() const { return mPosition; }
    const HWVec3& getVelocity() const { return mVelocity; }
    float getYaw() const { return mYawRad; }
    bool isGrounded() const override { return mGrounded; }
    bool isFlying() const { return mFlying; }
    MotionState getMotionState() const override { return mMotionState; }

private:
    void stepFixed(float dt_sec, const MovementInputState& input);
    GroundSurfaceSample sampleGroundSurfaceInternal(const HWVec3& pos, float max_surface_height) const;
    float sampleGroundHeight(const HWVec3& pos) const;
    bool blocksHorizontalMove(const HWVec3& from, const HWVec3& to) const;

    float mFixedStepAccumulator = 0.0f;
    HWVec3 mPosition{0.0f, 0.0f, 0.0f};
    HWVec3 mVelocity{0.0f, 0.0f, 0.0f};
    float mYawRad = 0.0f;
    float mMovementHeading = 0.0f;
    bool mGrounded = true;
    bool mFlying = false;
    bool mJumpWasDown = false;
    bool mFlyToggleWasDown = false;
    MotionState mMotionState = MotionState::Idle;

    float mDefaultGroundZ = 0.0f;
    float mRadius = 0.35f;
    float mHeight = 1.8f;
    float mWalkSpeed = 3.5f;
    float mRunSpeed = 6.5f;
    float mJumpSpeed = 5.5f;
    float mFlySpeed = 5.5f;
    float mGravity = -15.0f;
    float mMaxStepHeight = 0.45f;

    std::vector<AABBCollider> mColliders;
    HeightField mHeightField;
};

} // namespace hybridworld
