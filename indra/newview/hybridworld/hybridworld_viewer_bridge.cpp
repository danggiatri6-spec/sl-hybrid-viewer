/**
 * @file hybridworld_viewer_bridge.cpp
 *
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * Second Life Viewer Source Code
 * Copyright (C) 2026, Linden Research, Inc.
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

#include "../llviewerprecompiledheaders.h"
#include "hybridworld_viewer_bridge.h"
#include "hybridworld_controller.h"
#include "../llagent.h"
#include "../llviewercamera.h"
#include "../llviewerjoystick.h"

#include "../llviewerobject.h"
#include "../llviewerregion.h"
#include "../llspatialpartition.h"
#include "../lldrawable.h"
#include "../inrealm/inrealm_parcel_visibility.h"

namespace hybridworld
{

bool HybridWorldViewerBridge::updateCamera()
{
    auto& controller = HybridWorldController::instance();
    if (!controller.isActive() || !controller.hasSpaceTransform() || !controller.hasCameraPose())
        return false;

    const auto& pose = controller.cameraPose();
    HybridTransform realm_camera;
    realm_camera.position = pose.position;
    HybridTransform realm_focus;
    realm_focus.position = pose.focus;
    HybridTransform sl_camera;
    HybridTransform sl_focus;
    const auto& frame = controller.spaceTransform();
    if (!frame.realmToSL(realm_camera, sl_camera) || !frame.realmToSL(realm_focus, sl_focus))
        return false;

    const LLVector3 camera_position(sl_camera.position.x, sl_camera.position.y, sl_camera.position.z);
    const LLVector3 focus_position(sl_focus.position.x, sl_focus.position.y, sl_focus.position.z);
    LLViewerJoystick::getInstance()->setCameraNeedsUpdate(true);
    return LLViewerCamera::getInstance()->updateCameraLocation(camera_position, LLVector3(0.f, 0.f, 1.f), focus_position);
}

bool HybridWorldViewerBridge::pickSceneAtScreen(S32 x, S32 y)
{
    auto& controller = HybridWorldController::instance();
    if (!controller.isActive())
    {
        return false;
    }

    HybridWorldScene* scene = controller.getHybridWorldScene();
    if (!scene || !controller.hasSpaceTransform())
    {
        if (scene) scene->clearSelection();
        return true;
    }

    // projectScreenToPosAgent() and camera origin are both in SL agent-region space.
    // Convert the absolute ray through the immutable entry anchor; do not subtract
    // the current Agent position, which would discard the anchor frame.
    LLVector3 screen_point;
    LLViewerCamera::getInstance()->projectScreenToPosAgent(x, y, &screen_point);
    const LLVector3 camera_origin = LLViewerCamera::getInstance()->getOrigin();
    const LLVector3 direction = screen_point - camera_origin;

    HybridWorldRay sl_ray;
    sl_ray.origin = HWVec3(camera_origin.mV[VX], camera_origin.mV[VY], camera_origin.mV[VZ]);
    sl_ray.direction = HWVec3(direction.mV[VX], direction.mV[VY], direction.mV[VZ]);

    HybridWorldRay realm_ray;
    float realm_max_distance = 0.0f;
    const auto& frame = controller.spaceTransform();
    // Preserve the scene's historical 10,000 InRealm-unit picking range.
    const float sl_max_distance = 10000.0f * frame.getScale();
    if (!frame.slRayToRealm(sl_ray, sl_max_distance, realm_ray, realm_max_distance) ||
        !scene->pickObject(realm_ray, realm_max_distance))
    {
        scene->clearSelection();
    }
    return true;
}

ObjectOwnershipDescriptor HybridWorldViewerBridge::classifyObject(const LLViewerObject* vobj)
{
    ObjectOwnershipDescriptor desc;
    if (!vobj)
    {
        return desc;
    }

    desc.is_avatar = vobj->isAvatar();
    desc.is_attachment = vobj->isAttachment();
    desc.is_hud = vobj->isHUDAttachment();
    desc.is_control_avatar = (vobj->getControlAvatar() != nullptr);
    desc.has_avatar_ancestor = (vobj->getAvatar() != nullptr) ||
                               (const_cast<LLViewerObject*>(vobj)->getAvatarAncestor() != nullptr);

    if (desc.is_hud)
    {
        desc.category = RenderObjectCategory::HUDAttachment;
    }
    else if (desc.is_avatar)
    {
        desc.category = RenderObjectCategory::AvatarBody;
    }
    else if (desc.is_control_avatar && desc.has_avatar_ancestor)
    {
        desc.category = RenderObjectCategory::AnimeshOnAvatar;
    }
    else if (desc.is_attachment || desc.has_avatar_ancestor)
    {
        desc.category = vobj->isRiggedMesh()
                            ? RenderObjectCategory::AttachmentRigged
                            : RenderObjectCategory::AttachmentNonRigged;
    }
    else if (desc.is_control_avatar)
    {
        desc.category = RenderObjectCategory::AnimeshWorld;
    }
    else
    {
        desc.category = RenderObjectCategory::UnknownWorldObject;
    }

    return desc;
}

bool HybridWorldViewerBridge::shouldRenderViewerObject(const LLViewerObject* vobj)
{
    const bool visibility_active = HybridWorldController::instance().isActive() ||
                                   inrealm::ParcelVisibilityPolicy::isEnabled();
    if (!visibility_active)
    {
        return true;
    }
    if (vobj && vobj->getPCode() == LLViewerObject::LL_VO_SURFACE_PATCH)
    {
        // Terrain triangles are clipped against the configured parcel in the
        // terrain geometry path; do not suppress the entire patch draw-info.
        return true;
    }
    if (inrealm::ParcelVisibilityPolicy::shouldApplyTo(vobj))
    {
        return inrealm::ParcelVisibilityPolicy::shouldRender(vobj);
    }

    const ObjectOwnershipDescriptor desc = classifyObject(vobj);
    if (desc.is_hud || desc.is_avatar || desc.is_attachment || desc.has_avatar_ancestor)
    {
        return true;
    }
    if (desc.category == RenderObjectCategory::UnknownWorldObject ||
        desc.category == RenderObjectCategory::AnimeshWorld)
    {
        // Only known ordinary SL world objects are parcel-filtered. Unknown or
        // specialized objects remain visible by default.
        return true;
    }
    return HybridWorldController::instance().isActive()
               ? HybridWorldController::instance().shouldRenderViewerObject(desc)
               : true;
}

bool HybridWorldViewerBridge::shouldRenderSpatialGroup(LLSpatialGroup* group)
{
    if ((!HybridWorldController::instance().isActive() &&
         !inrealm::ParcelVisibilityPolicy::isEnabled()) || !group)
    {
        return true;
    }

    LLSpatialPartition* part = group->getSpatialPartition();
    if (!part)
    {
        return true;
    }

    const U32 ptype = part->mPartitionType;
    if (ptype == LLViewerRegion::PARTITION_HUD ||
        ptype == LLViewerRegion::PARTITION_AVATAR ||
        ptype == LLViewerRegion::PARTITION_HUD_PARTICLE)
    {
        return true;
    }

    if (ptype == LLViewerRegion::PARTITION_BRIDGE)
    {
        LLSpatialBridge* bridge = part->asBridge();
        if (bridge && bridge->mDrawable != nullptr)
        {
            return shouldRenderViewerObject(bridge->mDrawable->getVObj());
        }
        return true; // Safe default: preserve if bridge owner cannot be classified
    }

    if (ptype == LLViewerRegion::PARTITION_CONTROL_AV)
    {
        for (auto it = group->getDataBegin(); it != group->getDataEnd(); ++it)
        {
            if ((*it)->hasDrawable())
            {
                LLDrawable* drawablep = (LLDrawable*)(*it)->getDrawable();
                if (drawablep && shouldRenderViewerObject(drawablep->getVObj()))
                {
                    return true;
                }
            }
        }
        return false;
    }

    if (ptype == LLViewerRegion::PARTITION_VOLUME ||
        ptype == LLViewerRegion::PARTITION_GRASS ||
        ptype == LLViewerRegion::PARTITION_TREE)
    {
        // Alpha objects are filtered individually by shouldRenderDrawInfo().
        return true;
    }

    if (ptype == LLViewerRegion::PARTITION_TERRAIN ||
        ptype == LLViewerRegion::PARTITION_WATER ||
        ptype == LLViewerRegion::PARTITION_VOIDWATER)
    {
        return false;
    }

    return true;
}

bool HybridWorldViewerBridge::shouldRenderDrawInfo(LLSpatialGroup* group, const LLDrawInfo* info)
{
    if (!HybridWorldController::instance().isActive() &&
        !inrealm::ParcelVisibilityPolicy::isEnabled())
    {
        return true;
    }
    if (info && info->mAvatar != nullptr)
    {
        return true;
    }
    if (info && info->mDrawable != nullptr)
    {
        return shouldRenderViewerObject(info->mDrawable->getVObj());
    }
    return shouldRenderSpatialGroup(group);
}

} // namespace hybridworld
