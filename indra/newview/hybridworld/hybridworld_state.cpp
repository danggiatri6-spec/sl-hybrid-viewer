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

#include "hybridworld_state.h"

#include <algorithm>
#include <cmath>

namespace hybridworld
{

namespace
{

HWQuat normalized(const HWQuat& q)
{
    const float length_sq = q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w;
    if (!std::isfinite(length_sq) || length_sq < 1e-8f)
    {
        return {};
    }
    const float inverse_length = 1.0f / std::sqrt(length_sq);
    return {q.x * inverse_length, q.y * inverse_length,
            q.z * inverse_length, q.w * inverse_length};
}

HWQuat slerp(const HWQuat& from, const HWQuat& to, float alpha)
{
    HWQuat a = normalized(from);
    HWQuat b = normalized(to);
    float dot = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
    if (dot < 0.0f)
    {
        dot = -dot;
        b = {-b.x, -b.y, -b.z, -b.w};
    }
    dot = std::clamp(dot, -1.0f, 1.0f);

    if (dot > 0.9995f)
    {
        return normalized({
            a.x + alpha * (b.x - a.x),
            a.y + alpha * (b.y - a.y),
            a.z + alpha * (b.z - a.z),
            a.w + alpha * (b.w - a.w)});
    }

    const float angle = std::acos(dot);
    const float sin_angle = std::sin(angle);
    if (std::abs(sin_angle) < 1e-6f)
    {
        return b;
    }
    const float from_weight = std::sin((1.0f - alpha) * angle) / sin_angle;
    const float to_weight = std::sin(alpha * angle) / sin_angle;
    return normalized({
        from_weight * a.x + to_weight * b.x,
        from_weight * a.y + to_weight * b.y,
        from_weight * a.z + to_weight * b.z,
        from_weight * a.w + to_weight * b.w});
}

} // namespace

HybridModeState HybridWorldState::getMode() const
{
    std::lock_guard<std::mutex> lock(mMutex);
    return mMode;
}

bool HybridWorldState::beginEnter()
{
    std::lock_guard<std::mutex> lock(mMutex);
    if (mMode != HybridModeState::Disabled && mMode != HybridModeState::Failed)
    {
        return false;
    }
    mLastError.clear();
    mMode = HybridModeState::Entering;
    return true;
}

bool HybridWorldState::completeEnter()
{
    std::lock_guard<std::mutex> lock(mMutex);
    if (mMode != HybridModeState::Entering)
    {
        return false;
    }
    mMode = HybridModeState::Active;
    return true;
}

bool HybridWorldState::beginExit()
{
    std::lock_guard<std::mutex> lock(mMutex);
    if (mMode != HybridModeState::Active && mMode != HybridModeState::Entering && mMode != HybridModeState::Failed)
    {
        return false;
    }
    mMode = HybridModeState::Exiting;
    return true;
}

bool HybridWorldState::completeExit()
{
    std::lock_guard<std::mutex> lock(mMutex);
    if (mMode != HybridModeState::Exiting)
    {
        return false;
    }
    mMode = HybridModeState::Disabled;
    return true;
}

void HybridWorldState::fail(const std::string& reason)
{
    std::lock_guard<std::mutex> lock(mMutex);
    mLastError = reason;
    mMode = HybridModeState::Failed;
}

void HybridWorldState::resetToDisabled()
{
    std::lock_guard<std::mutex> lock(mMutex);
    mMode = HybridModeState::Disabled;
    mAvatars.clear();
}

void HybridWorldState::updateSLAuthoritativePose(const std::string& avatar_id,
                                                 const HybridTransform& sl_pose,
                                                 bool presence_valid)
{
    std::lock_guard<std::mutex> lock(mMutex);
    auto& entry = mAvatars[avatar_id];
    entry.avatar_id = avatar_id;
    entry.sl_transform = sl_pose;
    entry.sl_presence_valid = presence_valid;
    if (!entry.use_world_transform)
    {
        entry.presentation_transform = sl_pose;
    }
}

void HybridWorldState::setWorldPose(const std::string& avatar_id,
                                    const HybridTransform& world_pose,
                                    bool use_world)
{
    std::lock_guard<std::mutex> lock(mMutex);
    auto& entry = mAvatars[avatar_id];
    entry.avatar_id = avatar_id;
    entry.world_transform = world_pose;
    entry.use_world_transform = use_world;
    entry.presentation_transform = use_world ? world_pose : entry.sl_transform;
}

void HybridWorldState::setPresentationPose(const std::string& avatar_id,
                                           const HybridTransform& presentation_pose)
{
    std::lock_guard<std::mutex> lock(mMutex);
    auto& entry = mAvatars[avatar_id];
    entry.avatar_id = avatar_id;
    entry.presentation_transform = presentation_pose;
}

void HybridWorldState::updateRemoteSyncPose(
    const std::string& avatar_id,
    const HybridTransform& world_pose,
    uint64_t sequence,
    uint64_t timestamp_ms,
    MotionState motion_state,
    bool grounded)
{
    std::lock_guard<std::mutex> lock(mMutex);
    auto& entry = mAvatars[avatar_id];
    if (entry.last_sync_sequence == 0 || timestamp_ms <= entry.last_update_ms)
    {
        entry.previous_world_transform = world_pose;
        entry.previous_sync_timestamp_ms = timestamp_ms;
    }
    else
    {
        entry.previous_world_transform = entry.world_transform;
        entry.previous_sync_timestamp_ms = entry.last_update_ms;
    }
    entry.avatar_id = avatar_id;
    entry.world_transform = world_pose;
    entry.use_world_transform = true;
    entry.presentation_transform = world_pose;
    entry.last_sync_sequence = sequence;
    entry.last_update_ms = timestamp_ms;
    entry.remote_motion_state = motion_state;
    entry.remote_grounded = grounded;
}

void HybridWorldState::interpolateRemotePoses(uint64_t now_ms, uint64_t interpolation_delay_ms)
{
    std::lock_guard<std::mutex> lock(mMutex);
    const uint64_t sample_time = now_ms > interpolation_delay_ms
        ? now_ms - interpolation_delay_ms
        : 0;

    for (auto& avatar_entry : mAvatars)
    {
        auto& entry = avatar_entry.second;
        if (entry.last_sync_sequence == 0)
        {
            continue;
        }

        const uint64_t previous_time = entry.previous_sync_timestamp_ms;
        const uint64_t target_time = entry.last_update_ms;
        if (target_time <= previous_time || sample_time >= target_time)
        {
            entry.presentation_transform = entry.world_transform;
            continue;
        }

        if (sample_time <= previous_time)
        {
            entry.presentation_transform = entry.previous_world_transform;
            continue;
        }

        const float alpha = static_cast<float>(sample_time - previous_time) /
                            static_cast<float>(target_time - previous_time);
        const HWVec3& from = entry.previous_world_transform.position;
        const HWVec3& to = entry.world_transform.position;
        entry.presentation_transform.position = {
            from.x + (to.x - from.x) * alpha,
            from.y + (to.y - from.y) * alpha,
            from.z + (to.z - from.z) * alpha};
        entry.presentation_transform.rotation =
            slerp(entry.previous_world_transform.rotation, entry.world_transform.rotation, alpha);
    }
}

void HybridWorldState::markSLPresenceInvalid(const std::string& avatar_id)
{
    std::lock_guard<std::mutex> lock(mMutex);
    auto it = mAvatars.find(avatar_id);
    if (it != mAvatars.end())
    {
        it->second.sl_presence_valid = false;
        it->second.use_world_transform = false;
    }
}

bool HybridWorldState::getAvatarState(const std::string& avatar_id, AvatarWorldState& out_state) const
{
    std::lock_guard<std::mutex> lock(mMutex);
    auto it = mAvatars.find(avatar_id);
    if (it == mAvatars.end())
    {
        return false;
    }
    out_state = it->second;
    return true;
}

std::vector<AvatarWorldState> HybridWorldState::getAllAvatarStates() const
{
    std::lock_guard<std::mutex> lock(mMutex);
    std::vector<AvatarWorldState> result;
    result.reserve(mAvatars.size());
    for (const auto& kv : mAvatars)
    {
        result.push_back(kv.second);
    }
    return result;
}

void HybridWorldState::removeAvatar(const std::string& avatar_id)
{
    std::lock_guard<std::mutex> lock(mMutex);
    mAvatars.erase(avatar_id);
}

void HybridWorldState::clearAvatars()
{
    std::lock_guard<std::mutex> lock(mMutex);
    mAvatars.clear();
}

} // namespace hybridworld
