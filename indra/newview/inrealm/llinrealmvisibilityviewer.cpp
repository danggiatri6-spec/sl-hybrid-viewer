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

#include <algorithm>
#include <vector>

namespace
{
    InRealm::Bounds3 getObjectBounds(const LLViewerObject* object)
    {
        const LLBBox bounds = object->getBoundingBoxAgent().getAxisAligned();
        const LLVector3 min = bounds.getMinAgent();
        const LLVector3 max = bounds.getMaxAgent();
        return {
            min.mV[VX], min.mV[VY], min.mV[VZ],
            max.mV[VX], max.mV[VY], max.mV[VZ]
        };
    }

    InRealm::Bounds3 getLinksetBounds(const LLViewerObject* object)
    {
        const LLViewerObject* root = object->getRootEdit();
        if (!root)
        {
            return getObjectBounds(object);
        }

        std::vector<LLViewerObject*> linkset_objects;
        const_cast<LLViewerObject*>(root)->addThisAndAllChildren(linkset_objects);
        InRealm::Bounds3 combined = getObjectBounds(root);

        for (LLViewerObject* member : linkset_objects)
        {
            if (!member || member == root || member->isDead())
            {
                continue;
            }

            const InRealm::Bounds3 bounds = getObjectBounds(member);
            combined.min_x = std::min(combined.min_x, bounds.min_x);
            combined.min_y = std::min(combined.min_y, bounds.min_y);
            combined.min_z = std::min(combined.min_z, bounds.min_z);
            combined.max_x = std::max(combined.max_x, bounds.max_x);
            combined.max_y = std::max(combined.max_y, bounds.max_y);
            combined.max_z = std::max(combined.max_z, bounds.max_z);
        }
        return combined;
    }
}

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
            // Animated-object attachments may expose a control avatar through
            // getAvatar(); getAvatarAncestor() identifies the actual resident.
            const LLVOAvatar* owner = object->getAvatarAncestor();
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

        // Classify the complete SL linkset, not only the current prim. A
        // single root/child drawable crossing the Scene boundary keeps the
        // whole linkset visible, avoiding partial disappearance during edit.
        // Each prim's oriented bounds are converted to region-local AABBs.
        return isObjectVisibleForActivePolicy(getLinksetBounds(object));
    }
}
