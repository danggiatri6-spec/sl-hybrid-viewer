/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

#include "../../hybridworld/companion/inrealm_clean_feed_controller.h"
#include "../../hybridworld/companion/inrealm_clean_feed_policy.h"
#include <cassert>
#include <iostream>
#include <vector>
#include <string>

using namespace hybridworld::companion;

struct MockHostState
{
    std::vector<std::string> events;
    bool fail_persist_valid{false};
    bool fail_persist_clear{false};
    bool fail_ui_hide{false};
    bool fail_restore{false};
    CleanFeedSnapshot stored;
};

static CleanFeedHost makeHost(MockHostState& m)
{
    CleanFeedHost h;
    h.capture = [](CleanFeedSnapshot& s) {
        s = CleanFeedSnapshot{};
        s.width = 1920; s.height = 1080;
        s.ui_visible = true;
        s.hide_ui_controls_setting = false;
        s.auto_tune_fps = true;
        s.render_divisor = 1;
        s.valid = true;
        return true;
    };
    h.load = [&m](CleanFeedSnapshot& s) {
        if (!m.stored.valid) return false;
        s = m.stored;
        return true;
    };
    h.restore = [&m](const CleanFeedSnapshot& s) {
        m.events.push_back("restore");
        return !m.fail_restore && s.valid;
    };
    h.persist = [&m](const CleanFeedSnapshot& s) {
        if (s.valid)
        {
            m.events.push_back("persist_valid");
            if (m.fail_persist_valid) return false;
            m.stored = s;
            return true;
        }
        m.events.push_back("persist_clear");
        if (m.fail_persist_clear) return false;
        m.stored = CleanFeedSnapshot{};
        return true;
    };
    h.quality = [&m](StreamQualityPreset) {
        m.events.push_back("quality");
        return true;
    };
    h.ui = [&m](bool visible) {
        m.events.push_back(visible ? "ui_show" : "ui_hide");
        return visible || !m.fail_ui_hide;
    };
    return h;
}

static size_t indexOf(const std::vector<std::string>& v, const std::string& target)
{
    for (size_t i = 0; i < v.size(); ++i) if (v[i] == target) return i;
    return 999999;
}

int main()
{
    // 1. Policy mapping and recovery JSON round-trip
    using namespace hybridworld::companion::policy;
    assert(renderDivisorForPreset(StreamQualityPreset::P480_24fps) == 2);
    assert(renderDivisorForPreset(StreamQualityPreset::Idle_5fps) == 4);
    assert(renderDivisorForPreset(StreamQualityPreset::P720_30fps) == 1);

    CleanFeedSnapshot orig;
    orig.width = 2560; orig.height = 1440; orig.ui_visible = false;
    orig.hide_ui_controls_setting = true; orig.auto_tune_fps = false; orig.render_divisor = 3;
    orig.valid = true;
    const std::string wire = serializeCleanFeedSnapshot(orig);
    CleanFeedSnapshot parsed;
    assert(parseCleanFeedSnapshot(wire, parsed));
    assert(parsed.valid && parsed.width == 2560 && parsed.ui_visible == false
        && parsed.hide_ui_controls_setting == true && parsed.auto_tune_fps == false
        && parsed.render_divisor == 3);
    assert(!parseCleanFeedSnapshot("{}", parsed));
    assert(!parseCleanFeedSnapshot(wire + "x", parsed));
    assert(!parseCleanFeedSnapshot("{\"schema_version\":2,\"ui_visible\":true,\"hide_ui_controls_setting\":false,\"auto_tune_fps\":false,\"render_divisor\":1}", parsed));
    assert(!parseCleanFeedSnapshot("{\"schema_version\":1,\"ui_visible\":true,\"hide_ui_controls_setting\":false,\"auto_tune_fps\":false,\"render_divisor\":0}", parsed));

    // 2. Write-ahead persistence BEFORE hiding UI
    {
        MockHostState m;
        InRealmCleanFeedController c;
        c.setHost(makeHost(m));
        assert(c.enterCleanFeed(StreamQualityPreset::P480_24fps));
        assert(c.isCleanFeedActive());
        assert(indexOf(m.events, "persist_valid") < indexOf(m.events, "ui_hide"));
        assert(indexOf(m.events, "persist_valid") < indexOf(m.events, "quality"));

        // Idle throttle & restore on unidle
        m.events.clear();
        assert(c.setIdleThrottle(true));
        assert(c.setIdleThrottle(false));

        // Normal exit restores and clears marker
        m.events.clear();
        assert(c.exitCleanFeed());
        assert(!c.isCleanFeedActive());
        assert(indexOf(m.events, "restore") < indexOf(m.events, "persist_clear"));
        assert(!m.stored.valid);
    }

    // 3. Never hide UI when durable persist fails
    {
        MockHostState m;
        m.fail_persist_valid = true;
        InRealmCleanFeedController c;
        c.setHost(makeHost(m));
        assert(!c.enterCleanFeed(StreamQualityPreset::P480_24fps));
        assert(!c.isCleanFeedActive());
        assert(indexOf(m.events, "ui_hide") == 999999);
        assert(indexOf(m.events, "quality") == 999999);
    }

    // 4. UI hide failure rolls back and clears marker only if restore succeeds
    {
        MockHostState m;
        m.fail_ui_hide = true;
        InRealmCleanFeedController c;
        c.setHost(makeHost(m));
        assert(!c.enterCleanFeed(StreamQualityPreset::P480_24fps));
        assert(!c.isCleanFeedActive());
        assert(indexOf(m.events, "restore") < 999999);
        assert(!m.stored.valid);
    }

    // 5. Exit persist-clear failure retains snapshot for retry
    {
        MockHostState m;
        InRealmCleanFeedController c;
        c.setHost(makeHost(m));
        assert(c.enterCleanFeed(StreamQualityPreset::P540_30fps));
        m.fail_persist_clear = true;
        assert(!c.exitCleanFeed());
        m.fail_persist_clear = false;
        assert(c.exitCleanFeed());
        assert(!m.stored.valid);
    }

    // 6. Crash restart recovery restores persisted snapshot and clears marker
    {
        MockHostState m1;
        {
            InRealmCleanFeedController c1;
            c1.setHost(makeHost(m1));
            assert(c1.enterCleanFeed(StreamQualityPreset::P480_24fps));
            assert(m1.stored.valid);
            // Simulate process crash here: no exitCleanFeed called.
        }
        MockHostState m2 = m1;
        InRealmCleanFeedController c2;
        c2.setHost(makeHost(m2));
        assert(c2.recoverAfterRestart());
        assert(!m2.stored.valid);
        assert(!c2.isCleanFeedActive());
    }

    std::cout << "Clean Feed controller & policy unit tests OK\n";
    return 0;
}
