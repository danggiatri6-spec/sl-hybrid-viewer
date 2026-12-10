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
#include "llsd.h"

#include <cmath>
#include <cstddef>


namespace
{
    bool readFiniteNumber(const LLSD& value, double& result)
    {
        if (!value.isReal() && !value.isInteger())
        {
            return false;
        }

        result = value.asReal();
        return std::isfinite(result);
    }
}

namespace InRealm
{

    bool applyVisibilityConfigFromSceneDescriptor(const LLSD& descriptor)
    {
        const LLSD visibility = descriptor.get("visibility");
        if (!visibility.isMap() || !visibility.has("enabled") ||
            !visibility["enabled"].isBoolean())
        {
            clearActiveVisibilityConfig();
            return false;
        }

        if (!visibility["enabled"].asBoolean())
        {
            clearActiveVisibilityConfig();
            return true;
        }

        VisibilityConfig config;
        config.enabled = true;

        const LLSD footprint = visibility.get("parcel_footprint");
        if (!footprint.isArray() || footprint.size() < 3 ||
            !visibility.has("reference_plane_z") ||
            !visibility.has("min_height_below") ||
            !visibility.has("max_height_above"))
        {
            clearActiveVisibilityConfig();
            return false;
        }

        if (!readFiniteNumber(visibility["reference_plane_z"], config.reference_plane_z) ||
            !readFiniteNumber(visibility["min_height_below"], config.min_height_below) ||
            !readFiniteNumber(visibility["max_height_above"], config.max_height_above))
        {
            clearActiveVisibilityConfig();
            return false;
        }

        if (visibility.has("tolerance") &&
            !readFiniteNumber(visibility["tolerance"], config.tolerance))
        {
            clearActiveVisibilityConfig();
            return false;
        }

        config.parcel_footprint.reserve(footprint.size());
        for (std::size_t index = 0; index < footprint.size(); ++index)
        {
            const LLSD point = footprint[index];
            Vec2 vertex;
            if (!point.isMap() ||
                !point.has("x") || !point.has("y") ||
                !readFiniteNumber(point["x"], vertex.x) ||
                !readFiniteNumber(point["y"], vertex.y))
            {
                clearActiveVisibilityConfig();
                return false;
            }
            config.parcel_footprint.push_back(vertex);
        }

        const VisibilityPolicy candidate(config);
        if (!candidate.isValid())
        {
            clearActiveVisibilityConfig();
            return false;
        }

        setActiveVisibilityConfig(config);
        return true;
    }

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
