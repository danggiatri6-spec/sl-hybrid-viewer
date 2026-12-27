/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

// Standalone unit test for Player Mode / Full Mode authoring classification policy.
// Compiles without any Firestorm/LL libraries on Linux, Windows or macOS.
#include "llinrealmauthoringpolicy.h"

#include <cstdlib>
#include <iostream>

namespace
{
    void check(bool ok, const char* label)
    {
        if (!ok)
        {
            std::cerr << "FAIL: " << label << std::endl;
            std::exit(1);
        }
    }
}

int main()
{
    using namespace inrealm_authoring;

    // Player mode: script/material creation and upload actions are denied.
    check(!canPerformAuthoring(false, isInventoryAuthoringType("lsl")), "player blocked from new script");
    check(!canPerformAuthoring(false, isInventoryAuthoringType("material")), "player blocked from new material");

    const char* upload_actions[] = {
        "upload_model", "upload_pbr_material", "upload_bulk", "upload_script", "upload_future_mesh"
    };
    const char* personal_upload_actions[] = { "upload_texture", "upload_sound", "upload_animation" };
    for (const char* action : personal_upload_actions)
    {
        check(!isUploadLocationAction(action), "personal inventory upload remains available in Player Mode");
        check(canPerformAuthoring(false, isUploadLocationAction(action)), "player allowed personal inventory upload");
    }
    for (const char* action : upload_actions)
    {
        check(isUploadLocationAction(action), "upload action classified as authoring");
        check(!canPerformAuthoring(false, isUploadLocationAction(action)), "player blocked from upload action");
        check(canPerformAuthoring(true, isUploadLocationAction(action)), "Full Mode allowed upload action");
    }

    // Player capabilities must remain available: outfits, folders, wearables,
    // notecards, gestures, environment presets and default upload folders.
    const char* player_inventory_types[] = {
        "category", "inbox", "current", "outfit", "my_otfts", "notecard",
        "gesture", "sky", "water", "daycycle", "shirt", "shape", "hair", ""
    };
    for (const char* type : player_inventory_types)
    {
        check(!isInventoryAuthoringType(type), "non-authoring inventory type stays available");
        check(canPerformAuthoring(false, isInventoryAuthoringType(type)), "player allowed non-authoring item");
    }

    const char* folder_actions[] = {"def_model", "def_texture", "def_sound", "def_animation", "def_pbr_material", "upload", "Upload_model"};
    for (const char* action : folder_actions)
    {
        check(!isUploadLocationAction(action), "non-upload_* action not blocked by upload rule");
        check(canPerformAuthoring(false, isUploadLocationAction(action)), "player allowed folder setting action");
    }

    // Full Mode allows every authoring action in the policy.
    check(canPerformAuthoring(true, true), "Full Mode allowed lsl/material");

    // Server build-permission gate (offline / no cloud parcel => local toggle governs).
    using P = ServerBuildPermission;
    check(canEnterAuthoringMode(false, P::Unknown), "offline: local toggle allowed");
    check(canEnterAuthoringMode(false, P::Denied), "no active gate: stale Denied ignored");
    check(canEnterAuthoringMode(false, P::Allowed), "offline allowed");
    check(!canEnterAuthoringMode(true, P::Unknown), "pending server answer: Full Mode denied until explicitly allowed");
    check(canEnterAuthoringMode(true, P::Allowed), "server allowed: toggle allowed");
    check(!canEnterAuthoringMode(true, P::Denied), "server denied: cannot enter Full Mode");
    check(!effectiveCreatorModeEnabled(true, true, P::Unknown), "raw setting cannot bypass unresolved server gate");
    check(!effectiveCreatorModeEnabled(true, true, P::Denied), "raw setting cannot bypass server denial");
    check(effectiveCreatorModeEnabled(true, true, P::Allowed), "explicit server grant enables Full Mode state");
    check(!effectiveCreatorModeEnabled(false, true, P::Allowed), "disabled setting keeps Player state");
    check(effectiveCreatorModeEnabled(true, false, P::Unknown), "offline local Full Mode setting remains available");

    check(!shouldForceExitAuthoring(false, true, P::Denied), "player already off: nothing to force");
    check(!shouldForceExitAuthoring(true, false, P::Denied), "gate inactive: never force exit");
    check(!shouldForceExitAuthoring(true, true, P::Allowed), "allowed keeps Full Mode");
    check(shouldForceExitAuthoring(true, true, P::Unknown), "unknown permission forces Player during parcel transition");
    check(shouldForceExitAuthoring(true, true, P::Denied), "Full Mode on denied parcel: force exit");
    return 0;
}
