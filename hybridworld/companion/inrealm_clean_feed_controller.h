/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

#pragma once

#include "inrealm_companion_types.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace hybridworld::companion
{
struct CleanFeedSnapshot
{
    std::uint32_t schema_version{ 1 };
    int width{};
    int height{};
    int fps{};
    int frame_rate_limit{};
    bool maximized{};
    bool fullscreen{};
    bool ui_visible{ true };
    bool idle_throttle{};
    bool hide_ui_controls_setting{ false };
    bool auto_tune_fps{ false };
    std::uint32_t render_divisor{ 1 };
    std::string quality;
    std::vector<std::string> visible_companion_floaters;
    bool valid{};
};

struct CleanFeedHost
{
    std::function<bool(CleanFeedSnapshot&)> capture;
    std::function<bool(CleanFeedSnapshot&)> load;
    std::function<bool(const CleanFeedSnapshot&)> restore;
    std::function<bool(const CleanFeedSnapshot&)> persist;
    std::function<bool(StreamQualityPreset)> quality;
    std::function<bool(bool)> ui;
};

class InRealmCleanFeedController
{
public:
    void setHost(CleanFeedHost host);

    // The snapshot must be durably persisted before any desktop state changes.
    bool enterCleanFeed(StreamQualityPreset preset);

    // Returns false and retains the recovery snapshot when restoration or
    // clearing the persisted recovery marker fails.
    bool exitCleanFeed();

    bool setQualityPreset(StreamQualityPreset preset);
    bool setIdleThrottle(bool idle);

    bool isCleanFeedActive() const { return active_; }
    bool recoverAfterRestart();

private:
    bool restoreSnapshot(const CleanFeedSnapshot& snapshot);

    CleanFeedHost host_;
    CleanFeedSnapshot saved_;
    StreamQualityPreset preset_{ StreamQualityPreset::P480_24fps };
    bool active_{};
    bool idle_{};
};
} // namespace hybridworld::companion
