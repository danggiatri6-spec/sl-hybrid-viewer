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

#include "hybridworld_state.h"

namespace hybridworld
{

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

void HybridWorldState::updateRemoteSyncPose(const std::string& avatar_id,
                                            const HybridTransform& world_pose,
                                            uint64_t sequence,
                                            uint64_t timestamp_ms)
{
    std::lock_guard<std::mutex> lock(mMutex);
    auto& entry = mAvatars[avatar_id];
    entry.avatar_id = avatar_id;
    entry.world_transform = world_pose;
    entry.use_world_transform = true;
    entry.presentation_transform = world_pose;
    entry.last_sync_sequence = sequence;
    entry.last_update_ms = timestamp_ms;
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
