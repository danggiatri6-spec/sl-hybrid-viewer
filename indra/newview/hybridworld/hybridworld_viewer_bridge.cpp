#include "../llviewerprecompiledheaders.h"
#include "hybridworld_viewer_bridge.h"
#include "hybridworld_controller.h"

#include "../llviewerobject.h"
#include "../llviewerregion.h"
#include "../llviewerparcelmgr.h"
#include "../llgroupmgr.h"
#include "../llspatialpartition.h"
#include "../lldrawable.h"

namespace hybridworld
{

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

    // Reuse native SL render resources only when the linkset root's actual
    // parcel owner/group and the object's authoritative owner are verified.
    // The parcel lookup is asynchronous and does not alter Viewer selection.
    if (!desc.is_avatar &&
        !desc.is_attachment &&
        !desc.has_avatar_ancestor)
    {
        LLViewerObject* root = vobj->getRootEdit();
        if (root && root->mOwnerID.notNull() && root->getRegion() != nullptr)
        {
            LLUUID parcel_owner;
            LLUUID parcel_group;
            bool parcel_is_group_owned = false;
            if (LLViewerParcelMgr::getInstance()->getParcelOwnershipAt(
                    root->getPositionGlobal(), parcel_owner, parcel_group, parcel_is_group_owned))
            {
                bool eligible = false;

                if (root->flagObjectGroupOwned())
                {
                    // A deeded object is eligible only when deeded to this exact parcel group.
                    eligible = parcel_group.notNull() && root->mOwnerID == parcel_group;
                }
                else if (!parcel_is_group_owned && !root->flagObjectGroupOwned() &&
                         parcel_owner.notNull() && root->mOwnerID == parcel_owner)
                {
                    // The parcel owner's personally owned objects are explicitly allowed.
                    eligible = true;
                }
                else if (!root->flagObjectGroupOwned() && parcel_group.notNull())
                {
                    // Personal objects of actual members of the parcel's group are allowed.
                    LLGroupMgr* group_mgr = LLGroupMgr::getInstance();
                    LLGroupMgrGroupData* group_data = group_mgr->getGroupData(parcel_group);
                    if (!group_mgr->hasFreshHybridWorldMemberRoster(parcel_group))
                    {
                        group_mgr->requestHybridWorldMemberRoster(parcel_group);
                    }
                    else if (group_data)
                    {
                        auto member = group_data->mMembers.find(root->mOwnerID);
                        eligible = member != group_data->mMembers.end() && member->second != nullptr;
                    }
                }

                desc.is_allowed_by_parcel_ownership_policy = eligible;
            }
        }
    }

    return desc;
}

bool HybridWorldViewerBridge::shouldRenderViewerObject(const LLViewerObject* vobj)
{
    if (!HybridWorldController::instance().isActive())
    {
        return true;
    }
    return HybridWorldController::instance().shouldRenderViewerObject(classifyObject(vobj));
}

bool HybridWorldViewerBridge::shouldRenderSpatialGroup(LLSpatialGroup* group)
{
    if (!HybridWorldController::instance().isActive() || !group)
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

    if (ptype == LLViewerRegion::PARTITION_VOLUME)
    {
        // Alpha groups are admitted when they contain at least one eligible
        // drawable. LLDrawPoolAlpha applies the same whitelist to each
        // LLDrawInfo immediately before drawing, so mixed groups remain safe.
        for (auto it = group->getDataBegin(); it != group->getDataEnd(); ++it)
        {
            if (!(*it)->hasDrawable())
            {
                continue;
            }

            LLDrawable* drawablep = (LLDrawable*)(*it)->getDrawable();
            if (drawablep && !drawablep->getVObj().isNull() &&
                shouldRenderViewerObject(drawablep->getVObj()))
            {
                return true;
            }
        }
        return false;
    }

    if (ptype == LLViewerRegion::PARTITION_TERRAIN ||
        ptype == LLViewerRegion::PARTITION_WATER ||
        ptype == LLViewerRegion::PARTITION_VOIDWATER ||
        ptype == LLViewerRegion::PARTITION_GRASS ||
        ptype == LLViewerRegion::PARTITION_TREE)
    {
        return false;
    }

    return true;
}

bool HybridWorldViewerBridge::shouldRenderDrawInfo(LLSpatialGroup* group, const LLDrawInfo* info)
{
    if (!HybridWorldController::instance().isActive())
    {
        return true;
    }
    if (info)
    {
        if (info->mAvatar != nullptr)
        {
            return true;
        }
        if (info->mDrawable != nullptr)
        {
            return shouldRenderViewerObject(info->mDrawable->getVObj());
        }

        // Missing per-draw ownership metadata must never inherit a mixed
        // spatial group's allow decision.
        return false;
    }
    return shouldRenderSpatialGroup(group);
}

} // namespace hybridworld
