#include "llviewerprecompiledheaders.h"

#include "llinrealmvisibility.h"

#include "lldrawable.h"
#include "llviewerobject.h"
#include "llvoavatar.h"
#include "llbbox.h"

namespace InRealm
{
    bool shouldRenderDrawable(const LLDrawable* drawable)
    {
        if (!drawable)
        {
            return true;
        }

        const LLViewerObject* object = drawable->getVObj();
        if (!object)
        {
            return true;
        }

        // Attachments inherit their owner's visibility, never their own
        // attachment origin. This keeps all attachments with an in-parcel AV.
        if (object->isAttachment())
        {
            const LLVOAvatar* owner = object->getAvatar();
            if (!owner)
            {
                return true;
            }

            const LLVector3& position = owner->getPositionAgent();
            return isAvatarVisibleForActivePolicy(
                { position.mV[VX], position.mV[VY] },
                position.mV[VZ],
                owner->isSelf());
        }

        if (object->isAvatar())
        {
            const LLVOAvatar* avatar = static_cast<const LLVOAvatar*>(object);
            const LLVector3& position = avatar->getPositionAgent();
            return isAvatarVisibleForActivePolicy(
                { position.mV[VX], position.mV[VY] },
                position.mV[VZ],
                avatar->isSelf());
        }

        // getBoundingBoxAgent() is an oriented box in region-local Agent
        // coordinates; convert it to an axis-aligned world-space envelope
        // before testing polygon intersection.
        const LLBBox bounds = object->getBoundingBoxAgent().getAxisAligned();
        const LLVector3 min = bounds.getMinAgent();
        const LLVector3 max = bounds.getMaxAgent();

        return isObjectVisibleForActivePolicy({
            min.mV[VX], min.mV[VY], min.mV[VZ],
            max.mV[VX], max.mV[VY], max.mV[VZ]
        });
    }
}
