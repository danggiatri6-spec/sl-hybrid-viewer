/**
 * @file
 * @brief InRealm HybridWorld source code
 *
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm HybridWorld Source Code
 * Copyright (C) 2026 InRealm contributors.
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

#pragma once

#include "hybridworld_render_adapter.h"

class LLViewerObject;
class LLSpatialGroup;
class LLDrawInfo;

namespace hybridworld
{

class HybridWorldViewerBridge
{
public:
    // Consume screen clicks while HybridWorld is active, even when no object is hit.
    static bool pickSceneAtScreen(int x, int y);
    // Apply the InRealm camera pose after the native SL camera update.
    static bool updateCamera();
    static ObjectOwnershipDescriptor classifyObject(const LLViewerObject* vobj);
    static bool shouldRenderViewerObject(const LLViewerObject* vobj);
    static bool shouldRenderSpatialGroup(LLSpatialGroup* group);
    static bool shouldRenderDrawInfo(LLSpatialGroup* group, const LLDrawInfo* info);
};

} // namespace hybridworld
