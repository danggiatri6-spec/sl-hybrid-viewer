/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

#pragma once

// Owns InRealmCleanFeedController and binds CleanFeedHost callbacks to real
// Firestorm window/setting APIs and a durable on-disk recovery marker.

#include "inrealm_clean_feed_controller.h"
#include "inrealm_clean_feed_policy.h"
#include <string>

namespace hybridworld::companion
{
class InRealmCleanFeedRuntime
{
public:
    static InRealmCleanFeedRuntime& instance();

    bool enterCleanFeed(StreamQualityPreset preset);
    bool exitCleanFeed();
    bool setQualityPreset(StreamQualityPreset preset);
    bool applyLocalQualityPreset(StreamQualityPreset preset);
    bool isActive() const { return controller_.isCleanFeedActive(); }

    void processFrameTick(); // one-shot crash recovery after main UI views are built
    std::string statusSummary() const;

private:
    InRealmCleanFeedRuntime();
    InRealmCleanFeedController controller_;
    unsigned int frame_ticks_{0};
    bool startup_recovery_checked_{false};
};
} // namespace hybridworld::companion
