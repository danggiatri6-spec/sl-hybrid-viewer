/**
 * @file inrealm_parcel_visibility.h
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

#include "inrealm_parcel_identity.h"

class LLViewerObject;
class LLViewerRegion;
class LLVector3;

namespace inrealm
{

// Local-only visibility policy. It never changes Simulator state or object transforms.
class ParcelVisibilityPolicy
{
public:
    static void setConfiguredParcel(const ParcelIdentity& identity);
    static void clear();

    static bool isEnabled();
    static void refresh();
    static bool isOrdinaryWorldObject(const LLViewerObject* object);
    static bool shouldApplyTo(const LLViewerObject* object);
    static bool shouldRender(const LLViewerObject* object);
    static bool isConfiguredParcelCurrent();
    static bool isTerrainFilteringActive();
    static bool isPositionInsideConfiguredParcel(const LLViewerRegion* region, const LLVector3& region_position);
};

} // namespace inrealm
