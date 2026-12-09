/**
 * @file inrealm_parcel_identity.h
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

#pragma once

#include <string>

#include "llsd.h"
#include "lluuid.h"

class LLParcel;
class LLViewerRegion;

namespace inrealm
{

// Read-only identity for the parcel currently reported by the SL Viewer.
// This type deliberately contains no Avatar pose, movement, or simulator state.
struct ParcelIdentity
{
    std::string grid_id;
    LLUUID region_id;
    std::string region_handle;
    LLUUID parcel_id;
    S32 parcel_local_id = -1;

    bool isValid() const;
    LLSD toLLSD() const;
};

class ParcelIdentityAdapter
{
public:
    // Captures identity from existing SL Viewer objects. It never mutates them.
    static bool captureCurrent(ParcelIdentity& out);

    static bool capture(const LLViewerRegion* region,
                        const LLParcel* parcel,
                        const std::string& grid_id,
                        ParcelIdentity& out);
};

} // namespace inrealm
