/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

#include "inrealm_mode_controller.h"
#include "inrealm_scene_builder.h"

namespace hybridworld::inrealm {

void releaseInRealmGpuResources() {
    releaseInRealmSceneBuilderGpuResources();
    releaseInRealmTerrainGpuResources();
    releaseInRealmWaterGpuResources();
}

void InRealmModeController::setHudStateCallback(HudStateCallback cb) {
    hud_callback_ = std::move(cb);
    notifyHudChanged();
}

void InRealmModeController::applyModeInternal(ViewerRenderMode next_mode, ModeTransitionReason reason) {
    mode_ = next_mode;
    last_reason_ = reason;

    ParcelIsolationConfig cfg = parcel_filter_.config();
    cfg.enabled = (mode_ == ViewerRenderMode::InRealmParcelMode);
    parcel_filter_.setConfig(cfg);

    if (mode_ == ViewerRenderMode::StandardSecondLife &&
        reason != ModeTransitionReason::UserManualExit) {
        terrain_renderer_.clearAll();
        water_renderer_.clearAll();
    }
    notifyHudChanged();
}

void InRealmModeController::exitToStandardSlManually() {
    user_manually_disabled_for_current_parcel_ = true;
    applyModeInternal(ViewerRenderMode::StandardSecondLife, ModeTransitionReason::UserManualExit);
}

void InRealmModeController::enableInRealmModeManually() {
    if (!parcel_has_inrealm_scene_) {
        return;
    }
    user_manually_disabled_for_current_parcel_ = false;
    last_error_message_.clear();
    applyModeInternal(ViewerRenderMode::InRealmParcelMode, ModeTransitionReason::UserManualEnable);
}

void InRealmModeController::toggleModeManually() {
    if (mode_ == ViewerRenderMode::InRealmParcelMode) {
        exitToStandardSlManually();
    } else if (parcel_has_inrealm_scene_) {
        enableInRealmModeManually();
    }
}

void InRealmModeController::onParcelChanged(
    const std::string& parcel_uuid,
    int32_t parcel_local_id,
    bool parcel_has_inrealm_scene,
    const std::string& scene_title
) {
    ParcelIsolationConfig cfg = parcel_filter_.config();
    const bool parcel_changed =
        (cfg.active_parcel_uuid != parcel_uuid) ||
        (cfg.active_parcel_local_id != parcel_local_id);

    cfg.active_parcel_uuid = parcel_uuid;
    cfg.active_parcel_local_id = parcel_local_id;
    parcel_filter_.setConfig(cfg);

    if (parcel_changed) {
        // Reset manual opt-out lock whenever the user moves to a different parcel
        user_manually_disabled_for_current_parcel_ = false;
        last_error_message_.clear();
    }

    parcel_has_inrealm_scene_ = parcel_has_inrealm_scene;
    active_scene_title_ = scene_title;

    if (!parcel_has_inrealm_scene_) {
        if (mode_ != ViewerRenderMode::StandardSecondLife) {
            applyModeInternal(ViewerRenderMode::StandardSecondLife, ModeTransitionReason::AutoLeaveParcel);
        } else {
            notifyHudChanged();
        }
        return;
    }

    // Parcel has an active InRealm Scene: auto-activate unless the user manually exited in this parcel
    if (!user_manually_disabled_for_current_parcel_ && mode_ != ViewerRenderMode::InRealmParcelMode) {
        applyModeInternal(ViewerRenderMode::InRealmParcelMode, ModeTransitionReason::AutoEnterParcel);
    } else {
        notifyHudChanged();
    }
}

void InRealmModeController::onSceneAssetLoadFailed(const std::string& reason) {
    last_error_message_ = reason;
    // Never leave outside-parcel SL objects/avatars hidden if the InRealm scene failed to load
    applyModeInternal(ViewerRenderMode::StandardSecondLife, ModeTransitionReason::AssetLoadFailureFallback);
}

InRealmHudBannerState InRealmModeController::hudBannerState() const {
    InRealmHudBannerState state;
    state.current_mode = mode_;
    state.active_scene_title = active_scene_title_;

    if (mode_ == ViewerRenderMode::InRealmParcelMode) {
        state.show_banner = true;
        state.can_exit_immediately = true;
        state.can_reenter_manually = false;
        state.status_message = "InRealm Mode Active (" + active_scene_title_ + ") — Outside-parcel objects/avatars hidden. Click Exit or press Ctrl+Shift+F9 to return to Standard SL.";
    } else if (parcel_has_inrealm_scene_ && user_manually_disabled_for_current_parcel_) {
        state.show_banner = true;
        state.can_exit_immediately = false;
        state.can_reenter_manually = true;
        state.status_message = "InRealm Mode Paused (Standard SL View) — Click Re-enter InRealm Mode to restore parcel scene.";
    } else if (!last_error_message_.empty()) {
        state.show_banner = true;
        state.can_exit_immediately = false;
        state.can_reenter_manually = parcel_has_inrealm_scene_;
        state.status_message = "InRealm Scene Fallback to Standard SL: " + last_error_message_;
    } else {
        state.show_banner = false;
    }
    return state;
}

void InRealmModeController::notifyHudChanged() {
    if (hud_callback_) {
        hud_callback_(hudBannerState());
    }
}

void InRealmModeController::renderFrame(double elapsed_seconds, const std::array<float, 3>& camera_pos) {
    // Drain GL objects retired by parcel/mode callbacks even while InRealm is inactive.
    terrain_renderer_.processPendingGpuDeletes();
    if (mode_ != ViewerRenderMode::InRealmParcelMode) {
        return;
    }
    terrain_renderer_.renderAllLayers(camera_pos);
    water_renderer_.renderWaterLayers(elapsed_seconds, camera_pos);
}

} // namespace hybridworld::inrealm
