#include "hybridworld_character_controller.h"

#include <algorithm>
#include <cmath>

namespace hybridworld
{

void HybridWorldCharacterController::reset(const HWVec3& spawn_pos, float yaw_rad)
{
    mPosition = spawn_pos;
    mVelocity = {0.0f, 0.0f, 0.0f};
    mYawRad = yaw_rad;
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
    mColliders = std::move(colliders);
}

float HybridWorldCharacterController::sampleGroundHeight(const HWVec3& pos) const
{
    float best_z = mDefaultGroundZ;
    for (const auto& c : mColliders)
    {
        if (pos.x + mRadius >= c.min_pt.x && pos.x - mRadius <= c.max_pt.x &&
            pos.y + mRadius >= c.min_pt.y && pos.y - mRadius <= c.max_pt.y)
        {
            float surface_z = c.max_pt.z;
            if (c.is_ramp && (c.max_pt.x - c.min_pt.x) > 0.001f)
            {
                float t = (pos.x - c.min_pt.x) / (c.max_pt.x - c.min_pt.x);
                t = std::clamp(t, 0.0f, 1.0f);
                surface_z = c.min_pt.z + t * (c.max_pt.z - c.min_pt.z);
            }

            // Only snap up if within step height or already above
            if (surface_z <= pos.z + mMaxStepHeight && surface_z > best_z)
            {
                best_z = surface_z;
            }
        }
    }
    return best_z;
}

bool HybridWorldCharacterController::overlapsWall(const HWVec3& pos) const
{
    for (const auto& c : mColliders)
    {
        if (c.is_ramp)
        {
            continue;
        }
        bool overlap_xy = (pos.x + mRadius > c.min_pt.x && pos.x - mRadius < c.max_pt.x &&
                           pos.y + mRadius > c.min_pt.y && pos.y - mRadius < c.max_pt.y);
        if (!overlap_xy)
        {
            continue;
        }
        // Step-up check: if top of collider is within step height above feet, it's walkable not a wall
        if (c.max_pt.z > pos.z + mMaxStepHeight && c.min_pt.z < pos.z + mHeight)
        {
            return true;
        }
    }
    return false;
}

void HybridWorldCharacterController::step(float dt_sec, const MovementInputState& input)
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
    if (input.left)  mYawRad += turn_speed * dt_sec;
    if (input.right) mYawRad -= turn_speed * dt_sec;

    float move_dir = 0.0f;
    if (input.forward)  move_dir += 1.0f;
    if (input.backward) move_dir -= 1.0f;

    const float speed = input.run ? mRunSpeed : mWalkSpeed;
    const float forward_x = std::cos(mYawRad);
    const float forward_y = std::sin(mYawRad);

    mVelocity.x = forward_x * move_dir * speed;
    mVelocity.y = forward_y * move_dir * speed;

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
    if (!overlapsWall(next_x))
    {
        mPosition.x = next_x.x;
    }

    HWVec3 next_y = {mPosition.x, mPosition.y + mVelocity.y * dt_sec, mPosition.z};
    if (!overlapsWall(next_y))
    {
        mPosition.y = next_y.y;
    }

    // Vertical motion has one owner: flight input while flying, gravity/jump
    // while walking. Both modes use the same local heightfield/collider floor.
    mPosition.z += mVelocity.z * dt_sec;
    const float ground_z = sampleGroundHeight(mPosition);

    if (mFlying)
    {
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
    else if (mPosition.z <= ground_z)
    {
        mPosition.z = ground_z;
        mVelocity.z = 0.0f;
        mGrounded = true;
    }
    else
    {
        mGrounded = false;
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
    else if (std::abs(move_dir) > 0.01f)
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
