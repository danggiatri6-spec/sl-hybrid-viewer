#include "llviewerprecompiledheaders.h"
#include "hybridworld_viewer_bridge.h"
#include "hybridworld_controller.h"

#include "llviewerobject.h"
#include "lldrawpool.h"
#include "llface.h"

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

bool HybridWorldViewerBridge::shouldRenderDrawInfo(const LLDrawInfo* info)
{
    if (!HybridWorldController::instance().isActive() || !info)
    {
        return true;
    }
    if (info->mAvatar != nullptr)
    {
        return true;
    }
    if (info->mFace)
    {
        return shouldRenderViewerObject(info->mFace->getViewerObject());
    }
    return false;
}

} // namespace hybridworld
