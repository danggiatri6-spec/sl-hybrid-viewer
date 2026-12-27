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

#include "hybridworld_character_controller.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace hybridworld
{

void HybridWorldCharacterController::reset(const HWVec3& spawn_pos, float yaw_rad)
{
    mFixedStepAccumulator = 0.0f;
    const bool valid_spawn = std::isfinite(spawn_pos.x) && std::isfinite(spawn_pos.y) &&
                             std::isfinite(spawn_pos.z) && std::isfinite(yaw_rad);
    mPosition = valid_spawn ? spawn_pos : HWVec3{0.0f, 0.0f, 0.0f};
    mVelocity = {0.0f, 0.0f, 0.0f};
    mYawRad = valid_spawn ? yaw_rad : 0.0f;
    mMovementHeading = mYawRad;
    mGrounded = true;
    mFlying = false;
    mJumpWasDown = false;
    mFlyToggleWasDown = false;
    mMotionState = MotionState::Idle;
}

void HybridWorldCharacterController::restoreCheckpoint(
    const HybridTransform& pose,
    const HWVec3& velocity,
    bool grounded)
{
    const HWQuat& q = pose.rotation;
    const float norm_sq = q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w;
    if (!std::isfinite(norm_sq) || norm_sq < 1e-8f ||
        !std::isfinite(pose.position.x) || !std::isfinite(pose.position.y) ||
        !std::isfinite(pose.position.z) || !std::isfinite(velocity.x) ||
        !std::isfinite(velocity.y) || !std::isfinite(velocity.z))
    {
        reset(pose.position);
        return;
    }

    const float inverse_norm = 1.0f / std::sqrt(norm_sq);
    const float x = q.x * inverse_norm;
    const float y = q.y * inverse_norm;
    const float z = q.z * inverse_norm;
    const float w = q.w * inverse_norm;

    mFixedStepAccumulator = 0.0f;
    mPosition = pose.position;
    mVelocity = velocity;
    mYawRad = std::atan2(2.0f * (w * z + x * y),
                         1.0f - 2.0f * (y * y + z * z));
    mGrounded = grounded;
    mFlying = false;
    mJumpWasDown = false;
    mFlyToggleWasDown = false;
    mMotionState = grounded ? MotionState::Idle : MotionState::Fall;
}


void HybridWorldCharacterController::setColliders(std::vector<AABBCollider> colliders)
{
    // Reject malformed bounds at the ingestion boundary so collision and
    // support queries never have to reason about NaN or inverted AABBs.
    colliders.erase(std::remove_if(colliders.begin(), colliders.end(),
        [](const AABBCollider& c) {
            const bool finite =
                std::isfinite(c.min_pt.x) && std::isfinite(c.min_pt.y) &&
                std::isfinite(c.min_pt.z) && std::isfinite(c.max_pt.x) &&
                std::isfinite(c.max_pt.y) && std::isfinite(c.max_pt.z);
            return !finite || c.min_pt.x >= c.max_pt.x ||
                   c.min_pt.y >= c.max_pt.y || c.min_pt.z > c.max_pt.z ||
                   (c.is_ramp && c.max_pt.x - c.min_pt.x <= 0.001f);
        }), colliders.end());
    mColliders = std::move(colliders);
}

void HybridWorldCharacterController::setHeightField(HeightField height_field)
{
    const uint64_t expected = static_cast<uint64_t>(height_field.width) * height_field.height;
    if (height_field.width < 2 || height_field.height < 2 ||
        expected != height_field.samples.size() ||
        !std::isfinite(height_field.origin_x) || !std::isfinite(height_field.origin_y) ||
        !std::isfinite(height_field.cell_size) || height_field.cell_size <= 0.0f ||
        !std::all_of(height_field.samples.begin(), height_field.samples.end(),
                     [](float sample) { return std::isfinite(sample); }))
    {
        mHeightField = HeightField{};
        return;
    }
    mHeightField = std::move(height_field);
}

GroundSurfaceSample HybridWorldCharacterController::sampleGroundSurfaceInternal(const HWVec3& pos, float max_surface_height) const
{
    GroundSurfaceSample best;
    if (!std::isfinite(pos.x) || !std::isfinite(pos.y) || !std::isfinite(pos.z) ||
        !std::isfinite(max_surface_height))
        return best;
    bool found = false;
    const auto consider = [&best, &found, max_surface_height](float height, const HWVec3& normal,
                                                               GroundSurfaceType type, uint32_t surface_id,
                                                               bool walkable) {
        if (!std::isfinite(height) || !std::isfinite(normal.x) ||
            !std::isfinite(normal.y) || !std::isfinite(normal.z) ||
            height > max_surface_height || (found && height <= best.height))
            return;
        best.hit = true;
        best.height = height;
        best.normal = normal;
        best.type = type;
        best.surface_id = surface_id;
        best.walkable = walkable;
        found = true;
    };

    // The default plane is one candidate, not a lower bound. This matters for
    // basements and tunnels whose floors are below the outdoor ground datum.
    consider(mDefaultGroundZ, {0.0f, 0.0f, 1.0f},
             GroundSurfaceType::DefaultPlane, 0, true);

    if (mHeightField.width >= 2 && mHeightField.height >= 2 &&
        mHeightField.samples.size() == static_cast<size_t>(mHeightField.width) * mHeightField.height)
    {
        const float gx = (pos.x - mHeightField.origin_x) / mHeightField.cell_size;
        const float gy = (pos.y - mHeightField.origin_y) / mHeightField.cell_size;
        if (std::isfinite(gx) && std::isfinite(gy) && gx >= 0.0f && gy >= 0.0f &&
            gx <= static_cast<float>(mHeightField.width - 1) &&
            gy <= static_cast<float>(mHeightField.height - 1))
        {
            const uint32_t x0 = std::min(static_cast<uint32_t>(gx), mHeightField.width - 2);
            const uint32_t y0 = std::min(static_cast<uint32_t>(gy), mHeightField.height - 2);
            const float tx = std::clamp(gx - x0, 0.0f, 1.0f);
            const float ty = std::clamp(gy - y0, 0.0f, 1.0f);
            const auto sample = [this](uint32_t x, uint32_t y) {
                return mHeightField.samples[static_cast<size_t>(y) * mHeightField.width + x];
            };
            const float h00 = sample(x0, y0);
            const float h10 = sample(x0 + 1, y0);
            const float h01 = sample(x0, y0 + 1);
            const float h11 = sample(x0 + 1, y0 + 1);
            const float a = h00 * (1.0f - tx) + h10 * tx;
            const float b = h01 * (1.0f - tx) + h11 * tx;
            const float height = a * (1.0f - ty) + b * ty;
            const float dh_dx = ((h10 - h00) * (1.0f - ty) + (h11 - h01) * ty) / mHeightField.cell_size;
            const float dh_dy = ((h01 - h00) * (1.0f - tx) + (h11 - h10) * tx) / mHeightField.cell_size;
            HWVec3 normal{-dh_dx, -dh_dy, 1.0f};
            const float normal_length = normal.length();
            if (normal_length > 1e-6f)
                normal = normal * (1.0f / normal_length);
            constexpr float max_slope_tangent = 1.1917536f; // tan(50 degrees)
            const bool walkable = std::sqrt(dh_dx * dh_dx + dh_dy * dh_dy) <= max_slope_tangent;
            consider(height, normal, GroundSurfaceType::HeightField, 1, walkable);
        }
    }

    for (size_t i = 0; i < mColliders.size(); ++i)
    {
        const auto& c = mColliders[i];
        if (pos.x + mRadius < c.min_pt.x || pos.x - mRadius > c.max_pt.x ||
            pos.y + mRadius < c.min_pt.y || pos.y - mRadius > c.max_pt.y)
            continue;

        float surface_z = c.max_pt.z;
        HWVec3 normal{0.0f, 0.0f, 1.0f};
        bool walkable = true;
        GroundSurfaceType type = GroundSurfaceType::Collider;
        if (c.is_ramp)
        {
            const float run = c.max_pt.x - c.min_pt.x;
            const float rise = c.max_pt.z - c.min_pt.z;
            if (run <= 0.001f)
                continue;
            const float t = std::clamp((pos.x - c.min_pt.x) / run, 0.0f, 1.0f);
            surface_z = c.min_pt.z + t * rise;
            normal = {-rise / run, 0.0f, 1.0f};
            const float normal_length = normal.length();
            if (normal_length > 1e-6f)
                normal = normal * (1.0f / normal_length);
            constexpr float max_slope_tangent = 1.1917536f;
            walkable = std::abs(rise / run) <= max_slope_tangent;
            type = GroundSurfaceType::Ramp;
        }
        consider(surface_z, normal, type, static_cast<uint32_t>(i + 2), walkable);
    }
    return best;
}

GroundSurfaceSample HybridWorldCharacterController::queryGroundSurface(const HWVec3& pos) const
{
    return sampleGroundSurfaceInternal(pos, pos.z + mMaxStepHeight);
}

GroundSurfaceSample HybridWorldCharacterController::queryGroundSurface(const HWVec3& pos, float max_surface_height) const
{
    return sampleGroundSurfaceInternal(pos, max_surface_height);
}

float HybridWorldCharacterController::sampleGroundHeight(const HWVec3& pos) const
{
    const GroundSurfaceSample sample = sampleGroundSurfaceInternal(pos, pos.z + mMaxStepHeight);
    return sample.hit ? sample.height : -std::numeric_limits<float>::infinity();
}

bool HybridWorldCharacterController::blocksHorizontalMove(const HWVec3& from, const HWVec3& pos) const
{
    // A heightfield cliff higher than the allowed step height is treated as a wall.
    const float terrain_surface = sampleGroundHeight(pos);
    if (terrain_surface > from.z + mMaxStepHeight)
        return true;

    const float dx = pos.x - from.x;
    const float dy = pos.y - from.y;

    for (const auto& c : mColliders)
    {
        const bool overlap_xy = (pos.x + mRadius > c.min_pt.x && pos.x - mRadius < c.max_pt.x &&
                                 pos.y + mRadius > c.min_pt.y && pos.y - mRadius < c.max_pt.y);
        if (!overlap_xy)
        {
            continue;
        }

        if (c.is_ramp)
        {
            // Ramps are walkable only up to a defined slope.
            const float run = c.max_pt.x - c.min_pt.x;
            const float rise = c.max_pt.z - c.min_pt.z;
            constexpr float max_ramp_slope = 1.1917536f; // tan(50 degrees)
            if (run <= 0.001f || std::abs(rise / run) > max_ramp_slope)
                return true;

            float t = (pos.x - c.min_pt.x) / run;
            t = std::clamp(t, 0.0f, 1.0f);
            const float ramp_surface = c.min_pt.z + t * rise;
            if (ramp_surface > from.z + mMaxStepHeight)
                return true;
            continue;
        }

        // A low obstacle is a step, not a blocking wall.
        if (c.max_pt.z <= from.z + mMaxStepHeight || c.min_pt.z >= from.z + mHeight)
            continue;

        // Block only motion that crosses into the collider on the axis being
        // moved. Once touching a wall, movement parallel to its face remains
        // possible; testing only the final overlap used to trap the Avatar at
        // corners because both axis passes were rejected.
        const bool crosses_x =
            (dx > 0.0f && from.x + mRadius <= c.min_pt.x && pos.x + mRadius > c.min_pt.x) ||
            (dx < 0.0f && from.x - mRadius >= c.max_pt.x && pos.x - mRadius < c.max_pt.x);
        const bool crosses_y =
            (dy > 0.0f && from.y + mRadius <= c.min_pt.y && pos.y + mRadius > c.min_pt.y) ||
            (dy < 0.0f && from.y - mRadius >= c.max_pt.y && pos.y - mRadius < c.max_pt.y);

        if ((crosses_x && pos.y + mRadius > c.min_pt.y && pos.y - mRadius < c.max_pt.y) ||
            (crosses_y && pos.x + mRadius > c.min_pt.x && pos.x - mRadius < c.max_pt.x))
            return true;
    }
    return false;
}

void HybridWorldCharacterController::step(float dt_sec, const MovementInputState& input)
{
    if (!std::isfinite(dt_sec) || dt_sec <= 0.0f)
        return;

    // Bound catch-up work after stalls, then advance deterministic fixed steps.
    constexpr float fixed_dt = 1.0f / 60.0f;
    constexpr float max_frame_dt = 0.25f;
    constexpr int max_substeps = 8;
    mFixedStepAccumulator += std::min(dt_sec, max_frame_dt);

    int steps = 0;
    while (mFixedStepAccumulator >= fixed_dt && steps < max_substeps)
    {
        stepFixed(fixed_dt, input);
        mFixedStepAccumulator -= fixed_dt;
        ++steps;
    }

    // Avoid an unbounded spiral of death after a long stall.
    if (steps == max_substeps && mFixedStepAccumulator >= fixed_dt)
        mFixedStepAccumulator = std::fmod(mFixedStepAccumulator, fixed_dt);
}

void HybridWorldCharacterController::stepFixed(float dt_sec, const MovementInputState& input)
{
    if (dt_sec <= 0.0f)
    {
        return;
    }
    dt_sec = std::min(dt_sec, 0.1f);

    // F is an edge-triggered mode switch. Holding it cannot toggle flight
    // repeatedly; focus loss clears the router state and therefore releases it.
    const bool toggle_fly_pressed = input.toggle_fly && !mFlyToggleWasDown;
    mFlyToggleWasDown = input.toggle_fly;
    if (toggle_fly_pressed)
    {
        mFlying = !mFlying;
        mVelocity.z = 0.0f;
    }

    const float turn_speed = 2.2f;
    if (input.turn_left)  mYawRad += turn_speed * dt_sec;
    if (input.turn_right) mYawRad -= turn_speed * dt_sec;

    float move_dir = 0.0f;
    if (input.forward)  move_dir += 1.0f;
    if (input.backward) move_dir -= 1.0f;
    float strafe_dir = 0.0f;
    if (input.strafe_right) strafe_dir += 1.0f;
    if (input.strafe_left)  strafe_dir -= 1.0f;

    const float speed = input.run ? mRunSpeed : mWalkSpeed;
    const float forward_x = std::cos(mMovementHeading);
    const float forward_y = std::sin(mMovementHeading);
    // Movement is camera-relative, while body yaw remains an independent
    // presentation/animation heading. Camera orbit alone never rotates it.
    float move_x = forward_x * move_dir + std::sin(mMovementHeading) * strafe_dir;
    float move_y = forward_y * move_dir - std::cos(mMovementHeading) * strafe_dir;

    // Forward/backward travel gradually turns the body toward its travel
    // direction. Pure strafing preserves body orientation.
    if (std::abs(move_dir) > 0.01f)
    {
        constexpr float body_turn_speed = 6.0f;
        const float target_yaw = std::atan2(move_y, move_x);
        constexpr float two_pi = 6.2831853071795864769f;
        float yaw_delta = std::fmod(target_yaw - mYawRad + 3.14159265358979323846f, two_pi);
        if (yaw_delta < 0.0f) yaw_delta += two_pi;
        yaw_delta -= 3.14159265358979323846f;
        const float max_delta = body_turn_speed * dt_sec;
        mYawRad += std::clamp(yaw_delta, -max_delta, max_delta);
        mYawRad = std::atan2(std::sin(mYawRad), std::cos(mYawRad));
    }
    const float move_length = std::sqrt(move_x * move_x + move_y * move_y);
    if (move_length > 1.0f)
    {
        move_x /= move_length;
        move_y /= move_length;
    }
    mVelocity.x = move_x * speed;
    mVelocity.y = move_y * speed;

    const bool was_grounded = mGrounded;
    const bool jump_pressed = input.jump && !mJumpWasDown;
    mJumpWasDown = input.jump;

    if (mFlying)
    {
        const float vertical_dir = (input.vertical_up ? 1.0f : 0.0f) -
                                   (input.vertical_down ? 1.0f : 0.0f);
        mVelocity.z = vertical_dir * mFlySpeed;
        mGrounded = false;
    }
    else
    {
        if (mGrounded && jump_pressed)
        {
            mVelocity.z = mJumpSpeed;
            mGrounded = false;
        }
        else if (!mGrounded)
        {
            mVelocity.z += mGravity * dt_sec;
        }
        else
        {
            mVelocity.z = 0.0f;
        }
    }

    // Horizontal move with axis-separated wall collision.
    HWVec3 next_x = {mPosition.x + mVelocity.x * dt_sec, mPosition.y, mPosition.z};
    if (!blocksHorizontalMove(mPosition, next_x))
    {
        mPosition.x = next_x.x;
    }

    HWVec3 next_y = {mPosition.x, mPosition.y + mVelocity.y * dt_sec, mPosition.z};
    if (!blocksHorizontalMove(mPosition, next_y))
    {
        mPosition.y = next_y.y;
    }

    // While grounded, follow nearby walkable surfaces after horizontal motion.
    // This is what turns low steps and ramps into traversable geometry rather
    // than allowing the feet to remain at the old height and float over them.
    if (was_grounded && !mFlying &&
        (std::abs(move_dir) > 0.01f || std::abs(strafe_dir) > 0.01f))
    {
        const float previous_feet_z = mPosition.z;
        const GroundSurfaceSample support =
            sampleGroundSurfaceInternal(mPosition, previous_feet_z + mMaxStepHeight);
        if (support.hit && support.walkable &&
            std::abs(support.height - previous_feet_z) <= mMaxStepHeight)
        {
            bool clear_headroom = true;
            if (support.type == GroundSurfaceType::Collider ||
                support.type == GroundSurfaceType::Ramp)
            {
                const size_t support_index = static_cast<size_t>(support.surface_id - 2);
                for (size_t i = 0; i < mColliders.size(); ++i)
                {
                    if (i == support_index)
                        continue;
                    const auto& collider = mColliders[i];
                    const bool overlaps_xy =
                        mPosition.x + mRadius > collider.min_pt.x &&
                        mPosition.x - mRadius < collider.max_pt.x &&
                        mPosition.y + mRadius > collider.min_pt.y &&
                        mPosition.y - mRadius < collider.max_pt.y;
                    const bool overlaps_body =
                        collider.max_pt.z > support.height + 0.01f &&
                        collider.min_pt.z < support.height + mHeight;
                    if (overlaps_xy && overlaps_body)
                    {
                        clear_headroom = false;
                        break;
                    }
                }
            }
            if (clear_headroom)
            {
                mPosition.z = support.height;
                mVelocity.z = 0.0f;
                mGrounded = true;
            }
        }
    }

    // Vertical motion has one owner: flight input while flying, gravity/jump
    // while walking. Resolve upward ceiling crossings before floor contact.
    const float previous_z = mPosition.z;
    const float proposed_z = previous_z + mVelocity.z * dt_sec;
    if (proposed_z > previous_z)
    {
        float ceiling_z = proposed_z + mHeight;
        for (const auto& c : mColliders)
        {
            const bool overlaps_xy =
                mPosition.x + mRadius > c.min_pt.x && mPosition.x - mRadius < c.max_pt.x &&
                mPosition.y + mRadius > c.min_pt.y && mPosition.y - mRadius < c.max_pt.y;
            const bool crosses_ceiling =
                previous_z + mHeight <= c.min_pt.z && proposed_z + mHeight > c.min_pt.z;
            if (overlaps_xy && crosses_ceiling)
                ceiling_z = std::min(ceiling_z, c.min_pt.z);
        }
        if (ceiling_z < proposed_z + mHeight)
        {
            mPosition.z = ceiling_z - mHeight;
            mVelocity.z = 0.0f;
        }
        else
        {
            mPosition.z = proposed_z;
        }
    }
    else
    {
        mPosition.z = proposed_z;
    }
    if (mFlying)
    {
        const float ground_z = sampleGroundHeight(mPosition);
        if (mPosition.z <= ground_z)
        {
            mPosition.z = ground_z;
            mVelocity.z = 0.0f;
            mGrounded = true;
        }
        else
        {
            mGrounded = false;
        }
    }
    else
    {
        // Sweep downward from the previous feet height. Sampling only at the
        // proposed position can miss thin/high platforms when falling quickly:
        // by then the platform may be more than one step-height above us.
        HWVec3 ground_probe = mPosition;
        ground_probe.z = previous_z;
        const GroundSurfaceSample ground_hit = sampleGroundSurfaceInternal(ground_probe, previous_z);
        const float crossed_surface_z = ground_hit.height;
        const bool crossed_surface = ground_hit.hit &&
            previous_z >= crossed_surface_z && mPosition.z <= crossed_surface_z;

        if (crossed_surface)
        {
            mPosition.z = crossed_surface_z;
            mVelocity.z = 0.0f;
            mGrounded = true;
        }
        else
        {
            mGrounded = false;
        }
    }

    if (mFlying)
    {
        mMotionState = MotionState::Fly;
    }
    else if (!mGrounded)
    {
        mMotionState = (mVelocity.z > 0.1f) ? MotionState::Jump : MotionState::Fall;
    }
    else if (!was_grounded && mGrounded)
    {
        mMotionState = MotionState::Land;
    }
    else if (std::abs(move_dir) > 0.01f || std::abs(strafe_dir) > 0.01f)
    {
        mMotionState = input.run ? MotionState::Run : MotionState::Walk;
    }
    else
    {
        mMotionState = MotionState::Idle;
    }
}

HybridTransform HybridWorldCharacterController::getTransform() const
{
    return {mPosition, HWQuat::fromYaw(mYawRad)};
}

} // namespace hybridworld
