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
#include <cmath>
#include <limits>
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

    bool isFiniteBounds(const InRealm::Bounds3& bounds)
    {
        return std::isfinite(bounds.min_x) &&
               std::isfinite(bounds.min_y) &&
               std::isfinite(bounds.min_z) &&
               std::isfinite(bounds.max_x) &&
               std::isfinite(bounds.max_y) &&
               std::isfinite(bounds.max_z) &&
               bounds.min_x <= bounds.max_x &&
               bounds.min_y <= bounds.max_y &&
               bounds.min_z <= bounds.max_z;
    }

    InRealm::Bounds3 invalidBounds()
    {
        const double invalid = std::numeric_limits<double>::quiet_NaN();
        return { invalid, invalid, invalid, invalid, invalid, invalid };
    }

    InRealm::Bounds3 getLinksetBounds(const LLViewerObject* object)
    {
        LLViewerObject* root = object->getRootEdit();
        if (!root)
        {
            return getObjectBounds(object);
        }

        if (root->isDead())
        {
            return invalidBounds();
        }

        std::vector<LLViewerObject*> linkset_objects;
        root->addThisAndAllChildren(linkset_objects);
        InRealm::Bounds3 combined = getObjectBounds(root);
        if (!isFiniteBounds(combined))
        {
            return invalidBounds();
        }

        for (LLViewerObject* member : linkset_objects)
        {
            if (!member || member == root || member->isDead())
            {
                continue;
            }

            const InRealm::Bounds3 bounds = getObjectBounds(member);
            // A malformed member makes the aggregate unknowable. Fail open for
            // the complete linkset instead of letting std::min/max silently
            // ignore NaN coordinates and potentially hide visible geometry.
            if (!isFiniteBounds(bounds))
            {
                return invalidBounds();
            }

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
        // attachment origin. getAvatarAncestor() also covers indirect children
        // and animated-object attachments whose getAvatar() may be a control AV.
        LLVOAvatar* attachment_owner =
            const_cast<LLViewerObject*>(object)->getAvatarAncestor();
        if (attachment_owner)
        {
            const LLVector3& position = attachment_owner->getPositionAgent();
            return isAvatarVisibleForActivePolicy(
                { position.mV[VX], position.mV[VY] },
                position.mV[VZ],
                attachment_owner->isSelf());
        }

        if (drawable->isAvatar())
        {
            const LLVOAvatar* avatar = static_cast<const LLVOAvatar*>(object);

            // Animesh attached to an avatar has its own Control Avatar
            // Drawable. Its visibility belongs to the wearer, not the
            // Control Avatar's independently maintained position.
            const LLVOAvatar* attached_avatar = avatar->getAttachedAvatar();
            if (attached_avatar)
            {
                const LLVector3& owner_position = attached_avatar->getPositionAgent();
                return isAvatarVisibleForActivePolicy(
                    { owner_position.mV[VX], owner_position.mV[VY] },
                    owner_position.mV[VZ],
                    attached_avatar->isSelf());
            }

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
