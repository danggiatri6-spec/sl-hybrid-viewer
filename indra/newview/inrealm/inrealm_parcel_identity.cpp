/**
 * @file inrealm_parcel_identity.cpp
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

#include "inrealm_parcel_identity.h"

#include <iomanip>
#include <sstream>

#include "llagent.h"
#include "llparcel.h"
#include "llviewerparcelmgr.h"
#include "llviewernetwork.h"
#include "llviewerregion.h"

namespace inrealm
{

bool ParcelIdentity::isValid() const
{
    return !grid_id.empty() &&
           !region_id.isNull() &&
           !region_handle.empty() &&
           !parcel_id.isNull() &&
           parcel_local_id >= 0;
}

LLSD ParcelIdentity::toLLSD() const
{
    LLSD value;
    value["grid_id"] = grid_id;
    value["region_id"] = region_id.asString();
    value["region_handle"] = region_handle;
    value["parcel_id"] = parcel_id.asString();
    value["parcel_local_id"] = parcel_local_id;
    return value;
}

bool ParcelIdentityAdapter::captureCurrent(ParcelIdentity& out)
{
    LLViewerRegion* region = gAgent.getRegion();
    LLParcel* parcel = LLViewerParcelMgr::getInstance()->getAgentParcel();
    const std::string grid_id = LLGridManager::getInstance()->getGridId();
    return capture(region, parcel, grid_id, out);
}

bool ParcelIdentityAdapter::capture(const LLViewerRegion* region,
                                    const LLParcel* parcel,
                                    const std::string& grid_id,
                                    ParcelIdentity& out)
{
    out = ParcelIdentity{};
    if (!region || !parcel || grid_id.empty())
    {
        return false;
    }

    out.grid_id = grid_id;
    out.region_id = region->getRegionID();
    std::ostringstream handle;
    handle << std::hex << std::nouppercase << region->getHandle();
    out.region_handle = handle.str();
    out.parcel_id = parcel->getID();
    out.parcel_local_id = parcel->getLocalID();

    return out.isValid();
}

} // namespace inrealm
