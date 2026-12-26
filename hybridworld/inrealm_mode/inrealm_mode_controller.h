/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

#pragma once

#include "inrealm_mode_types.h"
#include "inrealm_parcel_filter.h"
#include "inrealm_terrain_renderer.h"
#include "inrealm_water_renderer.h"
#include <functional>
#include <string>

namespace hybridworld::inrealm {

// Call from LLViewerWindow::shutdownGL() before pipeline/GL teardown, with the GL context current.
void releaseInRealmGpuResources();

// Coordinates InRealm Mode lifecycle in compliance with Second Life TPV Policy:
// 1. Auto-activates when entering a parcel bound to an active InRealm Scene (unless user disabled it).
// 2. Always allows immediate manual exit via HUD button, top menu toggle, or hotkey (`Ctrl+Alt+I`).
// 3. Locks out auto-re-activation while the user remains in the same parcel after a manual exit.
// 4. Automatically falls back to StandardSecondLife on cloud/asset errors or when leaving the parcel.
class InRealmModeController {
public:
    using HudStateCallback = std::function<void(const InRealmHudBannerState&)>;

    void setHudStateCallback(HudStateCallback cb);

    // User-initiated controls (HUD Exit button, menu checkbox, or Ctrl+Alt+I shortcut)
    void exitToStandardSlManually();
    void enableInRealmModeManually();
    void toggleModeManually();

    // Called by SL Viewer parcel observer when the avatar enters/leaves a parcel
    void onParcelChanged(
        const std::string& parcel_uuid,
        int32_t parcel_local_id,
        bool parcel_has_inrealm_scene,
        const std::string& scene_title
    );

    // Fail-safe fallback if cloud scene download or SHA-256 verification fails
    void onSceneAssetLoadFailed(const std::string& reason);

    ViewerRenderMode mode() const { return mode_; }
    bool parcelHasInRealmScene() const { return parcel_has_inrealm_scene_; }
    bool isManuallyDisabledForCurrentParcel() const { return user_manually_disabled_for_current_parcel_; }
    InRealmHudBannerState hudBannerState() const;

    InRealmParcelFilter& parcelFilter() { return parcel_filter_; }
    const InRealmParcelFilter& parcelFilter() const { return parcel_filter_; }

    InRealmTerrainRenderer& terrainRenderer() { return terrain_renderer_; }
    InRealmWaterRenderer& waterRenderer() { return water_renderer_; }

    void renderFrame(double elapsed_seconds, const std::array<float, 3>& camera_pos);

private:
    void applyModeInternal(ViewerRenderMode next_mode, ModeTransitionReason reason);
    void notifyHudChanged();

    ViewerRenderMode mode_{ViewerRenderMode::StandardSecondLife};
    ModeTransitionReason last_reason_{ModeTransitionReason::AutoLeaveParcel};
    bool parcel_has_inrealm_scene_{false};
    bool user_manually_disabled_for_current_parcel_{false};
    std::string active_scene_title_;
    std::string last_error_message_;

    HudStateCallback hud_callback_;
    InRealmParcelFilter parcel_filter_;
    InRealmTerrainRenderer terrain_renderer_;
    InRealmWaterRenderer water_renderer_;
};

} // namespace hybridworld::inrealm
