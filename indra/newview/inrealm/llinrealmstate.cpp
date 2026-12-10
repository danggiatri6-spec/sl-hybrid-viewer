/**
 * @file llinrealmstate.cpp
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

/**
 * @file llinrealmstate.cpp
 * @brief Lifecycle transitions for the optional InRealm Viewer feature.
 */

#include "llinrealmstate.h"
#include "llinrealmvisibility.h"

bool LLInRealmState::beginConnect()
{
    if (mState != EInRealmState::DISABLED)
    {
        return false;
    }

    InRealm::clearActiveVisibilityConfig();
    advanceSceneContextRevision();
    mFailureReason.clear();
    mState = EInRealmState::CONNECTING;
    return true;
}

bool LLInRealmState::connectionSucceeded()
{
    if (mState != EInRealmState::CONNECTING)
    {
        return false;
    }

    mFailureReason.clear();
    mState = EInRealmState::ACTIVE;
    return true;
}

bool LLInRealmState::applySceneDescriptor(
    const LLSD& descriptor,
    std::uint64_t expected_revision)
{
    if (mState != EInRealmState::ACTIVE)
    {
        InRealm::clearActiveVisibilityConfig();
        return false;
    }

    // A late response for an earlier region/session must never replace the
    // current Scene policy. In particular, do not clear a newer valid policy.
    if (expected_revision != mSceneContextRevision)
    {
        return false;
    }

    return InRealm::applyVisibilityConfigFromSceneDescriptor(descriptor);
}

void LLInRealmState::advanceSceneContextRevision()
{
    ++mSceneContextRevision;
    if (mSceneContextRevision == 0)
    {
        ++mSceneContextRevision;
    }
}

void LLInRealmState::invalidateSceneContext()
{
    // Region-local parcel coordinates are not portable across SL regions.
    // Keep the InRealm transport/session state unchanged, but fail open until
    // a fresh descriptor for the new region context is supplied.
    InRealm::clearActiveVisibilityConfig();
    advanceSceneContextRevision();
}

bool LLInRealmState::sessionFailed(const std::string& reason)
{
    if (mState != EInRealmState::CONNECTING &&
        mState != EInRealmState::ACTIVE)
    {
        return false;
    }

    // A transport loss or Scene failure must restore the full SL world
    // immediately, even if a visibility policy was already active.
    InRealm::clearActiveVisibilityConfig();
    advanceSceneContextRevision();
    mFailureReason = reason;
    mState = EInRealmState::FAILED;
    return true;
}

bool LLInRealmState::connectionFailed(const std::string& reason)
{
    return sessionFailed(reason);
}

bool LLInRealmState::beginExit()
{
    if (mState != EInRealmState::ACTIVE &&
        mState != EInRealmState::CONNECTING)
    {
        return false;
    }

    InRealm::clearActiveVisibilityConfig();
    advanceSceneContextRevision();
    mState = EInRealmState::EXITING;
    return true;
}

bool LLInRealmState::finishExit()
{
    if (mState != EInRealmState::EXITING)
    {
        return false;
    }

    InRealm::clearActiveVisibilityConfig();
    advanceSceneContextRevision();
    mFailureReason.clear();
    mState = EInRealmState::DISABLED;
    return true;
}

bool LLInRealmState::resetFailure()
{
    if (mState != EInRealmState::FAILED)
    {
        return false;
    }

    InRealm::clearActiveVisibilityConfig();
    advanceSceneContextRevision();
    mFailureReason.clear();
    mState = EInRealmState::DISABLED;
    return true;
}
