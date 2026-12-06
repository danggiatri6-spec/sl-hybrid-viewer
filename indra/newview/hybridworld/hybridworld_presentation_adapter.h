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
