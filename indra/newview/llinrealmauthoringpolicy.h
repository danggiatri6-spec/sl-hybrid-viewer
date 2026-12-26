/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

#pragma once

#include <string>

// Dependency-free Player-mode authoring classification rules shared by native
// menu listeners, inventory actions and the standalone C++ policy unit tests
// (tests/creator_player_guard). Player mode is read-only for world authoring;
// normal Player capabilities (outfits, wearables, categories, notecards,
// gestures, sky/water presets, chat) are deliberately NOT classified here.
namespace inrealm_authoring
{
    inline bool isInventoryAuthoringType(const std::string& type_name)
    {
        return type_name == "lsl" || type_name == "material";
    }

    inline bool isUploadLocationAction(const std::string& action)
    {
        // Personal inventory assets remain available in Player Mode. Scene
        // assets and unknown future upload types default to Full Mode.
        return action.compare(0, 7, "upload_") == 0
            && action != "upload_texture"
            && action != "upload_sound"
            && action != "upload_animation";
    }

    inline bool canPerformAuthoring(bool full_mode_enabled, bool is_authoring_action)
    {
        return !is_authoring_action || full_mode_enabled;
    }

    // Server-computed parcel build permission (GET /api/v1/inrealm/parcels/{id}/build-permission).
    enum class ServerBuildPermission
    {
        Unknown = 0, // pending or failed lookup while a managed parcel may be active: deny Full Mode
        Allowed = 1, // server says this avatar can build on the active InRealm parcel
        Denied = 2   // server says this avatar is a Player here: Full Mode must stay off
    };

    // Viewer can work offline / standalone without InRealm cloud: when no server
    // gate applies (cloud not configured or no active InRealm parcel), the local
    // Full Mode toggle behaves exactly like a stock Firestorm build entitlement.
    // When the gate applies, only an explicit Allowed permits Full Mode.
    inline bool canEnterAuthoringMode(bool server_gate_active, ServerBuildPermission permission)
    {
        return !server_gate_active || permission == ServerBuildPermission::Allowed;
    }

    // The persisted Full Mode setting is only a UI preference, never an authorization grant.
    inline bool effectiveCreatorModeEnabled(
        bool full_mode_setting_enabled,
        bool server_gate_active,
        ServerBuildPermission permission)
    {
        return full_mode_setting_enabled && canEnterAuthoringMode(server_gate_active, permission);
    }

    // Whether a denied or unresolved active parcel permission should force-exit Full Mode.
    inline bool shouldForceExitAuthoring(bool full_mode_enabled, bool server_gate_active, ServerBuildPermission permission)
    {
        return full_mode_enabled && server_gate_active && permission != ServerBuildPermission::Allowed;
    }
}
