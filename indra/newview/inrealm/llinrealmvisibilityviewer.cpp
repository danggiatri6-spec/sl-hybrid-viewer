/**
 * @file llinrealmvisibilityviewer.cpp
 * @brief InRealm Viewer integration.
 *
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer integration for the Second Life Viewer.
 * Copyright (C) 2026, InRealm contributors.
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

        if (drawable->isAvatar())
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
