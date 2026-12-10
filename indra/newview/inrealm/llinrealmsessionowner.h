/**
 * @file llinrealmsessionowner.h
 * @brief Owns Viewer-side InRealm session lifecycle and SL region observation.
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

#ifndef LL_LLINREALMSESSIONOWNER_H
#define LL_LLINREALMSESSIONOWNER_H

#include "llinrealmstate.h"

#include <cstdint>

#include <boost/signals2/connection.hpp>

#include "lluuid.h"

class LLInRealmSessionOwner
{
public:
    LLInRealmSessionOwner() = default;
    ~LLInRealmSessionOwner();

    LLInRealmSessionOwner(const LLInRealmSessionOwner&) = delete;
    LLInRealmSessionOwner& operator=(const LLInRealmSessionOwner&) = delete;

    // Subscribe to the Viewer-native region notification. Safe to call once.
    void start();

    // Disconnect before LLAgent::cleanup(); safe to call repeatedly.
    void stop();

    LLInRealmState& getState() { return mState; }
    const LLInRealmState& getState() const { return mState; }

private:
    void observeCurrentRegion();
    void onRegionChanged();

    bool mStarted{ false };
    bool mHasRegionContext{ false };
    LLUUID mRegionID;
    std::uint64_t mRegionHandle{ 0 };
    boost::signals2::connection mRegionChangedConnection;
    LLInRealmState mState;
};

#endif // LL_LLINREALMSESSIONOWNER_H
