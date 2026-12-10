/**
 * @file llinrealmstate.h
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
 * @file llinrealmstate.h
 * @brief Isolated lifecycle state for the optional InRealm Viewer feature.
 *
 * This class deliberately has no dependency on LLAgent, LLViewerInput,
 * LLViewerCamera, simulator objects, or avatar coordinates.
 */

#ifndef LL_LLINREALMSTATE_H
#define LL_LLINREALMSTATE_H

#include <cstdint>
#include <string>

class LLSD;

enum class EInRealmState
{
    DISABLED,
    CONNECTING,
    ACTIVE,
    EXITING,
    FAILED
};

/**
 * Small, deterministic state machine for the InRealm client feature.
 *
 * The owner (to be added after the clean Viewer baseline is validated) is
 * responsible for networking, scene resources, and UI notifications.
 * This class only validates lifecycle transitions and stores an error string.
 */
class LLInRealmState
{
public:
    LLInRealmState() = default;

    EInRealmState getState() const { return mState; }
    bool isEnabled() const { return mState == EInRealmState::ACTIVE; }
    bool isBusy() const
    {
        return mState == EInRealmState::CONNECTING ||
               mState == EInRealmState::EXITING;
    }

    const std::string& getFailureReason() const { return mFailureReason; }

    // DISABLED -> CONNECTING
    bool beginConnect();

    // CONNECTING -> ACTIVE
    bool connectionSucceeded();

    // Capture this token before starting an asynchronous region-scoped
    // descriptor request. The response must present the same token when applied.
    std::uint64_t getSceneContextRevision() const { return mSceneContextRevision; }

    // Apply only while ACTIVE and only for the context revision captured by
    // the request. A stale response is rejected without clearing a newer policy.
    bool applySceneDescriptor(const LLSD& descriptor, std::uint64_t expected_revision);

    // Invalidate the region-scoped descriptor while keeping the InRealm
    // session ACTIVE. A fresh descriptor is required for the new SL region.
    void invalidateSceneContext();

    // CONNECTING or ACTIVE -> FAILED (connection/session loss).
    bool sessionFailed(const std::string& reason);

    // Legacy API name; accepts connection or active-session failure.
    bool connectionFailed(const std::string& reason);

    // ACTIVE or CONNECTING -> EXITING
    bool beginExit();

    // EXITING -> DISABLED
    bool finishExit();

    // FAILED -> DISABLED, allowing a later explicit retry.
    bool resetFailure();

private:
    void advanceSceneContextRevision();

    EInRealmState mState{ EInRealmState::DISABLED };
    std::string mFailureReason;
    std::uint64_t mSceneContextRevision{ 0 };
};

#endif // LL_LLINREALMSTATE_H
