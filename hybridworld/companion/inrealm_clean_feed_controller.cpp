/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

#include "inrealm_clean_feed_controller.h"

#include <utility>

namespace hybridworld::companion
{
void InRealmCleanFeedController::setHost(CleanFeedHost host)
{
    host_ = std::move(host);
}

bool InRealmCleanFeedController::restoreSnapshot(const CleanFeedSnapshot& snapshot)
{
    if (!snapshot.valid || !host_.restore)
    {
        return false;
    }
    return host_.restore(snapshot);
}

bool InRealmCleanFeedController::enterCleanFeed(StreamQualityPreset preset)
{
    if (active_)
    {
        return setQualityPreset(preset);
    }

    if (!host_.capture || !host_.persist)
    {
        return false;
    }

    CleanFeedSnapshot snapshot;
    if (!host_.capture(snapshot) || !snapshot.valid)
    {
        return false;
    }

    // Write-ahead recovery record: never mutate the desktop before this succeeds.
    if (!host_.persist(snapshot))
    {
        return false;
    }

    const bool quality_applied = !host_.quality || host_.quality(preset);
    const bool ui_hidden = quality_applied && (!host_.ui || host_.ui(false));
    if (!quality_applied || !ui_hidden)
    {
        // Best-effort rollback. Keep the persisted marker if restore fails so
        // startup recovery can retry instead of silently losing the snapshot.
        if (restoreSnapshot(snapshot))
        {
            host_.persist(CleanFeedSnapshot{});
        }
        return false;
    }

    saved_ = snapshot;
    preset_ = preset;
    idle_ = false;
    active_ = true;
    return true;
}

bool InRealmCleanFeedController::exitCleanFeed()
{
    if (!saved_.valid)
    {
        return !active_;
    }

    if (!restoreSnapshot(saved_))
    {
        return false;
    }

    // Clear the marker only after the desktop state has been restored.
    if (!host_.persist || !host_.persist(CleanFeedSnapshot{}))
    {
        return false;
    }

    saved_ = {};
    active_ = false;
    idle_ = false;
    return true;
}

bool InRealmCleanFeedController::setQualityPreset(StreamQualityPreset preset)
{
    if (active_ && !idle_ && host_.quality && !host_.quality(preset))
    {
        return false;
    }

    preset_ = preset;
    return true;
}

bool InRealmCleanFeedController::setIdleThrottle(bool idle)
{
    if (active_ && host_.quality)
    {
        const auto target = idle ? StreamQualityPreset::Idle_5fps : preset_;
        if (!host_.quality(target))
        {
            return false;
        }
    }

    idle_ = idle;
    return true;
}

bool InRealmCleanFeedController::recoverAfterRestart()
{
    if (!host_.load || !host_.persist)
    {
        return false;
    }

    CleanFeedSnapshot snapshot;
    if (!host_.load(snapshot) || !snapshot.valid)
    {
        return false;
    }

    if (!restoreSnapshot(snapshot))
    {
        return false;
    }

    if (!host_.persist(CleanFeedSnapshot{}))
    {
        return false;
    }

    saved_ = {};
    active_ = false;
    idle_ = false;
    return true;
}
} // namespace hybridworld::companion
