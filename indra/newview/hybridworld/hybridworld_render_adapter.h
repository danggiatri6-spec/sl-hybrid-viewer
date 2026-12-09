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
