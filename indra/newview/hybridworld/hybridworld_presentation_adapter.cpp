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
    if (av_state.use_world_transform && av_state.sl_presence_valid)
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
    return av_state.use_world_transform && av_state.sl_presence_valid;
}

} // namespace hybridworld
