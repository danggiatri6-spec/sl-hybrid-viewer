/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

#include "../../indra/newview/llviewerprecompiledheaders.h"
#include "inrealm_clean_feed_runtime.h"
#include "llerror.h"
#include "lldir.h"
#include "../../indra/newview/llviewerwindow.h"
#include "../../indra/newview/llviewercontrol.h"
#include <cstdio>
#include <filesystem>
#include <fstream>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace hybridworld::companion
{
namespace
{
std::string recoveryMarkerPath()
{
    // Copy immediately: getExpandedFilename returns a shared reference buffer.
    const std::string path = gDirUtilp->getExpandedFilename(
        LL_PATH_USER_SETTINGS, "inrealm_clean_feed_recovery.json");
    return path;
}

bool writeRecoveryMarkerAtomically(const std::string& path, const std::string& content)
{
    const std::string tmp_path = path + ".tmp";
    {
        std::ofstream out(tmp_path, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
        out.flush();
        if (!out.good()) return false;
    }
#ifdef _WIN32
    if (!MoveFileExA(tmp_path.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    {
        std::remove(tmp_path.c_str());
        return false;
    }
    return true;
#else
    if (std::rename(tmp_path.c_str(), path.c_str()) != 0)
    {
        std::remove(tmp_path.c_str());
        return false;
    }
    return true;
#endif
}

bool persistRecoveryMarker(const CleanFeedSnapshot& snapshot)
{
    const std::string path = recoveryMarkerPath();
    if (!snapshot.valid)
    {
        std::error_code ec;
        std::filesystem::remove(path, ec);
        std::filesystem::remove(path + ".tmp", ec);
        return true;
    }
    return writeRecoveryMarkerAtomically(path, policy::serializeCleanFeedSnapshot(snapshot));
}

bool loadRecoveryMarker(CleanFeedSnapshot& snapshot)
{
    const std::string path = recoveryMarkerPath();
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::string content(32768, '\0');
    in.read(content.data(), static_cast<std::streamsize>(content.size()));
    content.resize(static_cast<std::size_t>(in.gcount()));
    snapshot = CleanFeedSnapshot{};
    return policy::parseCleanFeedSnapshot(content, snapshot);
}

bool captureViewerSnapshot(CleanFeedSnapshot& snapshot)
{
    if (!gViewerWindow) return false;
    snapshot = CleanFeedSnapshot{};
    snapshot.width = gViewerWindow->getWindowWidthRaw();
    snapshot.height = gViewerWindow->getWindowHeightRaw();
    snapshot.ui_visible = gViewerWindow->getUIVisibility();
    snapshot.hide_ui_controls_setting = gSavedSettings.getBOOL("HideUIControls");
    snapshot.auto_tune_fps = gSavedSettings.getBOOL("AutoTuneFPS");
    const U32 div = gSavedSettings.getU32("RenderResolutionDivisor");
    snapshot.render_divisor = div >= 1 && div <= 16 ? div : 1;
    snapshot.valid = true;
    return true;
}

bool restoreViewerSnapshot(const CleanFeedSnapshot& snapshot)
{
    if (!gViewerWindow || !snapshot.valid) return false;
    // Restore resolution divisor first, then UI visibility through Firestorm's native
    // method (restores floaters, toolbars, status bar, chat bar and chiclet container).
    gSavedSettings.setU32("RenderResolutionDivisor", snapshot.render_divisor ? snapshot.render_divisor : 1);
    gViewerWindow->setUIVisibility(snapshot.ui_visible);
    gSavedSettings.setBOOL("HideUIControls", snapshot.hide_ui_controls_setting);
    gSavedSettings.setBOOL("AutoTuneFPS", snapshot.auto_tune_fps);
    return true;
}
} // namespace

InRealmCleanFeedRuntime::InRealmCleanFeedRuntime()
{
    CleanFeedHost host;
    host.capture = [](CleanFeedSnapshot& s) { return captureViewerSnapshot(s); };
    host.load = [](CleanFeedSnapshot& s) { return loadRecoveryMarker(s); };
    host.restore = [](const CleanFeedSnapshot& s) { return restoreViewerSnapshot(s); };
    host.persist = [](const CleanFeedSnapshot& s) { return persistRecoveryMarker(s); };
    host.quality = [](StreamQualityPreset preset) {
        if (!gViewerWindow) return false;
        gSavedSettings.setU32("RenderResolutionDivisor", policy::renderDivisorForPreset(preset));
        return true;
    };
    host.ui = [](bool visible) {
        if (!gViewerWindow) return false;
        gViewerWindow->setUIVisibility(visible);
        gSavedSettings.setBOOL("HideUIControls", !visible);
        return true;
    };
    controller_.setHost(host);
}

InRealmCleanFeedRuntime& InRealmCleanFeedRuntime::instance()
{
    static InRealmCleanFeedRuntime runtime;
    return runtime;
}

bool InRealmCleanFeedRuntime::enterCleanFeed(StreamQualityPreset preset)
{
    return controller_.enterCleanFeed(preset);
}

bool InRealmCleanFeedRuntime::exitCleanFeed()
{
    if (!controller_.isCleanFeedActive())
    {
        // No active session: nothing to restore in-process. Startup recovery file is
        // handled by recoverAfterRestart() separately and intentionally not wiped here.
        return true;
    }
    const bool ok = controller_.exitCleanFeed();
    if (!ok)
    {
        LL_WARNS("InRealmCleanFeed") << "Clean Feed exit restoration failed; recovery marker retained." << LL_ENDL;
    }
    return ok;
}

bool InRealmCleanFeedRuntime::setQualityPreset(StreamQualityPreset preset)
{
    return controller_.setQualityPreset(preset);
}

bool InRealmCleanFeedRuntime::applyLocalQualityPreset(StreamQualityPreset preset)
{
    if (controller_.isCleanFeedActive())
    {
        return controller_.setQualityPreset(preset);
    }
    if (!gViewerWindow) return false;
    gSavedSettings.setU32("RenderResolutionDivisor", policy::renderDivisorForPreset(preset));
    return true;
}

void InRealmCleanFeedRuntime::processFrameTick()
{
    ++frame_ticks_;
    if (startup_recovery_checked_ || frame_ticks_ < 300)
    {
        return;
    }
    startup_recovery_checked_ = true;
    // Window and chiclet root views are constructed long before frame 300. Restore
    // any persisted Clean Feed snapshot left behind by a crash or forced kill.
    if (gViewerWindow && controller_.recoverAfterRestart())
    {
        LL_WARNS("InRealmCleanFeed") << "Recovered desktop UI state from previous Clean Feed crash marker." << LL_ENDL;
    }
}

std::string InRealmCleanFeedRuntime::statusSummary() const
{
    return controller_.isCleanFeedActive() ? "clean_feed=active (UI hidden)" : "clean_feed=off (desktop UI normal)";
}
} // namespace hybridworld::companion
