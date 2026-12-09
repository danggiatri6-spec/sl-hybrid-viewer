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

#include "hybridworld_presentation_adapter.h"

namespace hybridworld
{

bool HybridWorldPresentationAdapter::computePresentationOffset(const HybridWorldState& state,
                                                               const std::string& avatar_id,
                                                               HWVec3& out_offset)
{
    AvatarWorldState av_state;
    if (!state.getAvatarState(avatar_id, av_state) || !av_state.use_world_transform || !av_state.sl_presence_valid)
    {
        out_offset = {0.0f, 0.0f, 0.0f};
        return false;
    }

    out_offset = av_state.presentation_transform.position - av_state.sl_transform.position;
    return true;
}

HybridTransform HybridWorldPresentationAdapter::resolveEffectivePose(const AvatarWorldState& av_state)
{
    // InRealm pose is authoritative for presentation whenever the world
    // transform is active, including standalone sessions without SL presence.
    if (av_state.use_world_transform)
    {
        return av_state.presentation_transform;
    }
    return av_state.sl_transform;
}

bool HybridWorldPresentationAdapter::shouldBypassSLAnchorCulling(bool hybrid_active,
                                                                 const HybridWorldState& state,
                                                                 const std::string& avatar_id)
{
    if (!hybrid_active)
    {
        return false;
    }
    AvatarWorldState av_state;
    if (!state.getAvatarState(avatar_id, av_state))
    {
        return false;
    }
    // Standalone InRealm avatars have no SL anchor to cull against.
    return av_state.use_world_transform;
}

} // namespace hybridworld
