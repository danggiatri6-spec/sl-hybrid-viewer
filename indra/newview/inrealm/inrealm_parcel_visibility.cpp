/**
 * @file inrealm_parcel_visibility.cpp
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

#include "llviewerprecompiledheaders.h"

#include "inrealm_parcel_visibility.h"

#include "llagent.h"
#include "lldrawable.h"
#include "llpipeline.h"
#include "llviewerobject.h"
#include "llviewerparcelmgr.h"
#include "llworld.h"
#include "llviewerregion.h"

namespace inrealm
{
namespace
{
ParcelIdentity sConfiguredParcel;
bool sEnabled = false;

bool sameParcel(const ParcelIdentity& lhs, const ParcelIdentity& rhs)
{
    return lhs.isValid() && rhs.isValid() &&
           lhs.grid_id == rhs.grid_id &&
           lhs.region_id == rhs.region_id &&
           lhs.region_handle == rhs.region_handle &&
           lhs.parcel_id == rhs.parcel_id &&
           lhs.parcel_local_id == rhs.parcel_local_id;
}
}

void ParcelVisibilityPolicy::setConfiguredParcel(const ParcelIdentity& identity)
{
    if (!identity.isValid())
    {
        clear();
        return;
    }

    sConfiguredParcel = identity;
    sEnabled = true;
    for (LLViewerRegion* region : LLWorld::getInstance()->getRegionList())
    {
        if (region) region->dirtyAllPatches();
    }
}

void ParcelVisibilityPolicy::clear()
{
    sConfiguredParcel = ParcelIdentity{};
    sEnabled = false;
    for (LLViewerRegion* region : LLWorld::getInstance()->getRegionList())
    {
        if (region) region->dirtyAllPatches();
    }
}

bool ParcelVisibilityPolicy::isEnabled()
{
    return sEnabled;
}

void ParcelVisibilityPolicy::refresh()
{
    if (sEnabled && !isConfiguredParcelCurrent())
    {
        // Parcel/region changed while InRealm was active. Fail open and rebuild
        // every terrain patch so the ordinary SL world is restored immediately.
        clear();
    }
}

bool ParcelVisibilityPolicy::isOrdinaryWorldObject(const LLViewerObject* object)
{
    if (!object || object->isAvatar() || object->isAttachment() ||
        object->getAvatar() != nullptr ||
        const_cast<LLViewerObject*>(object)->getAvatarAncestor() != nullptr ||
        object->getControlAvatar() != nullptr ||
        object->isHUDAttachment() || object->mDrawable.isNull())
    {
        return false;
    }

    const U32 render_type = object->mDrawable->getRenderType();
    return render_type == LLPipeline::RENDER_TYPE_VOLUME ||
           render_type == LLPipeline::RENDER_TYPE_TREE ||
           render_type == LLPipeline::RENDER_TYPE_GRASS;
}

bool ParcelVisibilityPolicy::shouldApplyTo(const LLViewerObject* object)
{
    return sEnabled && isOrdinaryWorldObject(object);
}

bool ParcelVisibilityPolicy::isConfiguredParcelCurrent()
{
    if (!sEnabled)
    {
        return false;
    }

    ParcelIdentity current;
    return ParcelIdentityAdapter::captureCurrent(current) &&
           sameParcel(sConfiguredParcel, current);
}

bool ParcelVisibilityPolicy::isTerrainFilteringActive()
{
    return sEnabled;
}

bool ParcelVisibilityPolicy::isPositionInsideConfiguredParcel(
    const LLViewerRegion* region, const LLVector3& region_position)
{
    if (!sEnabled || !region || region != gAgent.getRegion())
    {
        return false;
    }

    const F32 width = region->getWidth();
    if (region_position.mV[VX] < 0.f || region_position.mV[VY] < 0.f ||
        region_position.mV[VX] >= width || region_position.mV[VY] >= width)
    {
        return false;
    }

    const LLVector3d global_position = region->getPosGlobalFromRegion(region_position);
    return LLViewerParcelMgr::instance().inAgentParcel(global_position);
}

bool ParcelVisibilityPolicy::shouldRender(const LLViewerObject* object)
{
    if (!shouldApplyTo(object))
    {
        // Fail open if the current SL parcel cannot be verified. Never hide objects
        // based on stale or incomplete parcel identity.
        return true;
    }

    LLViewerRegion* region = object->getRegion();
    LLViewerRegion* agent_region = gAgent.getRegion();
    if (!region || !agent_region || region != agent_region)
    {
        return false;
    }

    const LLVector3 position = object->getPositionRegion();
    const F32 region_width = region->getWidth();
    if (position.mV[VX] < 0.f || position.mV[VY] < 0.f ||
        position.mV[VX] >= region_width || position.mV[VY] >= region_width)
    {
        return false;
    }

    return LLViewerParcelMgr::instance().inAgentParcel(object->getPositionGlobal());
}

} // namespace inrealm
