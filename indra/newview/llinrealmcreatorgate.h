/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

#pragma once

#include "llinrealmauthoringpolicy.h"

// Runtime bridge between server parcel build-permission and the Viewer's
// InRealmCreatorMode setting. Implemented in llviewermenu.cpp next to the
// Full Mode / Player Mode UI teardown so all authoring guards (which read
// gSavedSettings "InRealmCreatorMode") stay consistent.
namespace inrealm_gate
{
    // Server answer for the active parcel. Unknown = no gate (offline / pending).
    void applyServerPermission(inrealm_authoring::ServerBuildPermission permission,
                               bool server_gate_active);

    inrealm_authoring::ServerBuildPermission serverPermission();
    bool serverGateActive();
    // Effective Full Mode capability; also enforces the active server parcel gate.
    bool isCreatorModeActive();

    // UI toggle: refuses to enter Full Mode when the server denied building.
    void toggleCreatorMode();

    // Force Player mode now: clears InRealmCreatorMode, leaves Build mode,
    // restores the pie/selection tool and hides Full-Mode-only floaters.
    void forcePlayerMode();

    void reset();
}
