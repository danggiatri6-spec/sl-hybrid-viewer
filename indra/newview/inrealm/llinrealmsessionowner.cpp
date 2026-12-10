/**
 * @file llinrealmsessionowner.cpp
 * @brief Viewer-side owner for InRealm state and SL region context.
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

#include "llinrealmsessionowner.h"

#include "llagent.h"
#include "llviewerregion.h"

LLInRealmSessionOwner::~LLInRealmSessionOwner()
{
    stop();
}

void LLInRealmSessionOwner::start()
{
    if (mStarted)
    {
        return;
    }

    // Snapshot before subscribing so the initial context is known. Both this
    // method and LLAgent's region signal are expected to run on the Viewer
    // main thread; asynchronous Scene responses must be marshalled there too.
    observeCurrentRegion();
    mRegionChangedConnection = gAgent.addRegionChangedCallback(
        [this]()
        {
            onRegionChanged();
        });
    mStarted = true;
}

void LLInRealmSessionOwner::stop()
{
    if (!mStarted)
    {
        return;
    }

    // Clear region-local filtering before disconnect/shutdown, then release
    // the signal subscription before LLAgent::cleanup() destroys its signal.
    mState.invalidateSceneContext();
    gAgent.removeRegionChangedCallback(mRegionChangedConnection);
    mRegionChangedConnection.disconnect();
    mStarted = false;
    mHasRegionContext = false;
    mRegionID = LLUUID::null;
    mRegionHandle = 0;
}

void LLInRealmSessionOwner::observeCurrentRegion()
{
    LLViewerRegion* regionp = gAgent.getRegion();
    if (!regionp)
    {
        mHasRegionContext = false;
        mRegionID = LLUUID::null;
        mRegionHandle = 0;
        return;
    }

    mRegionID = regionp->getRegionID();
    mRegionHandle = regionp->getHandle();
    mHasRegionContext = true;
}

void LLInRealmSessionOwner::onRegionChanged()
{
    LLViewerRegion* regionp = gAgent.getRegion();
    if (!regionp)
    {
        if (mHasRegionContext)
        {
            mState.invalidateSceneContext();
        }
        mHasRegionContext = false;
        mRegionID = LLUUID::null;
        mRegionHandle = 0;
        return;
    }

    const LLUUID region_id = regionp->getRegionID();
    const std::uint64_t region_handle = regionp->getHandle();

    // LLAgent emits this signal even when setRegion() receives the same
    // region pointer. Compare both stable identity and coordinate context;
    // duplicate notifications must not discard a valid Scene descriptor.
    const bool context_changed =
        mHasRegionContext &&
        (region_id != mRegionID || region_handle != mRegionHandle);

    if (context_changed)
    {
        mState.invalidateSceneContext();
    }

    mRegionID = region_id;
    mRegionHandle = region_handle;
    mHasRegionContext = true;
}
