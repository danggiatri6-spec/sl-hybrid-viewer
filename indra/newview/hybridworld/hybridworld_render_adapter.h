#pragma once

#include "hybridworld_settings.h"
#include "hybridworld_types.h"

namespace hybridworld
{

enum class RenderObjectCategory
{
    UnknownWorldObject = 0,
    Terrain,
    Water,
    SkyGeometry,
    Clouds,
    AvatarBody,
    AttachmentRigged,
    AttachmentNonRigged,
    AnimeshOnAvatar,
    AnimeshWorld,
    HUDAttachment,
    NameTag,
    AvatarShadow,
    LocalHybridScene
};

struct ObjectOwnershipDescriptor
{
    RenderObjectCategory category = RenderObjectCategory::UnknownWorldObject;
    bool is_avatar = false;
    bool is_attachment = false;
    bool is_hud = false;
    bool has_avatar_ancestor = false;
    bool is_control_avatar = false;
    bool is_owned_by_agent_on_self_owned_parcel = false;
};

class HybridWorldRenderAdapter
{
public:
    static bool shouldRenderObject(bool hybrid_active,
                                   const HybridWorldSettings& settings,
                                   const ObjectOwnershipDescriptor& desc);

    // Converts a glTF 2.0 (right-handed Y-up) position to SL/Otherlife (right-handed Z-up):
    // +90 deg rotation around X: (x, y, z)_gltf -> (x, -z, y)_sl
    static HWVec3 convertGltfYUpToZUp(const HWVec3& gltf_pos);

    // Inverse: SL Z-up -> glTF Y-up
    static HWVec3 convertZUpToGltfYUp(const HWVec3& zup_pos);
};

} // namespace hybridworld
