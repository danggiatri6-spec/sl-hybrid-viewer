#include "hybridworld_render_adapter.h"

namespace hybridworld
{

bool HybridWorldRenderAdapter::shouldRenderObject(bool hybrid_active,
                                                  const HybridWorldSettings& settings,
                                                  const ObjectOwnershipDescriptor& desc)
{
    if (!hybrid_active)
    {
        // Never suppress local hybrid scene if caller asks, but in Disabled mode normal SL renders everything
        return desc.category != RenderObjectCategory::LocalHybridScene;
    }

    if (desc.category == RenderObjectCategory::LocalHybridScene)
    {
        return true;
    }

    if (desc.is_hud || desc.category == RenderObjectCategory::HUDAttachment)
    {
        return settings.preserve_hud;
    }

    if (desc.category == RenderObjectCategory::NameTag)
    {
        return settings.preserve_name_tags;
    }

    if (desc.category == RenderObjectCategory::AvatarShadow)
    {
        return settings.preserve_avatar_shadows;
    }

    // Preserve Avatar body, rigged/non-rigged attachments, and Animesh worn by an Avatar
    if (desc.is_avatar ||
        desc.is_attachment ||
        desc.has_avatar_ancestor ||
        desc.category == RenderObjectCategory::AvatarBody ||
        desc.category == RenderObjectCategory::AttachmentRigged ||
        desc.category == RenderObjectCategory::AttachmentNonRigged ||
        desc.category == RenderObjectCategory::AnimeshOnAvatar)
    {
        return true;
    }

    // Explicitly allow the agent's own objects on land owned by the agent.
    // This is a narrow runtime-render whitelist; it does not export or duplicate assets.
    if (desc.is_owned_by_agent_on_self_owned_parcel)
    {
        return true;
    }

    switch (desc.category)
    {
        case RenderObjectCategory::Terrain:
            return !settings.hide_sl_terrain;
        case RenderObjectCategory::Water:
            return !settings.hide_sl_water;
        case RenderObjectCategory::SkyGeometry:
        case RenderObjectCategory::Clouds:
            return !settings.hide_sl_sky_geometry;
        case RenderObjectCategory::AnimeshWorld:
        case RenderObjectCategory::UnknownWorldObject:
        default:
            return !settings.hide_sl_world_objects;
    }
}

HWVec3 HybridWorldRenderAdapter::convertGltfYUpToZUp(const HWVec3& gltf_pos)
{
    return {gltf_pos.x, -gltf_pos.z, gltf_pos.y};
}

HWVec3 HybridWorldRenderAdapter::convertZUpToGltfYUp(const HWVec3& zup_pos)
{
    return {zup_pos.x, zup_pos.z, -zup_pos.y};
}

} // namespace hybridworld
