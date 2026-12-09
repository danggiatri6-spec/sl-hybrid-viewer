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

#include "hybridworld_state.h"
#include "hybridworld_types.h"

namespace hybridworld
{

class HybridWorldPresentationAdapter
{
public:
    // Computes the presentation offset (presentation_pos - sl_pos) without mutating sl_transform.
    static bool computePresentationOffset(const HybridWorldState& state,
                                          const std::string& avatar_id,
                                          HWVec3& out_offset);

    // Returns the active presentation pose if use_world_transform is true, else SL authoritative pose.
    static HybridTransform resolveEffectivePose(const AvatarWorldState& av_state);

    // Determines whether an avatar should bypass SL anchor frustum/distance culling.
    static bool shouldBypassSLAnchorCulling(bool hybrid_active,
                                            const HybridWorldState& state,
                                            const std::string& avatar_id);
};

} // namespace hybridworld
