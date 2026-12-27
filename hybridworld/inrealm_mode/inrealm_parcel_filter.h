/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

#pragma once

#include "inrealm_mode_types.h"
#include <array>
#include <string>

namespace hybridworld::inrealm {

// Evaluates visibility of native SL Objects and Avatars when InRealm Mode is active.
// All SL menus, scripts, chat, permissions, and SL ground physics continue running normally;
// only visual rendering of entities outside the active SL Parcel is suppressed.
class InRealmParcelFilter {
public:
    void setConfig(const ParcelIsolationConfig& config);
    const ParcelIsolationConfig& config() const { return config_; }

    // Returns true if a native SL Object (LLViewerObject) should be rendered.
    // Hook into LLPipeline::renderGeom / LLViewerObject::isVisibleInInRealmMode().
    bool shouldRenderSlObject(
        const std::string& object_uuid,
        const std::string& owner_avatar_uuid,
        int32_t object_parcel_local_id,
        const std::string& object_parcel_uuid,
        bool is_hud_or_attachment
    ) const;

    // Returns true if a native SL Avatar (LLVOAvatar) should be rendered.
    // Hook into LLVOAvatar::updateVisibility() / render pipeline.
    bool shouldRenderSlAvatar(
        const std::string& avatar_uuid,
        int32_t avatar_parcel_local_id,
        const std::string& avatar_parcel_uuid
    ) const;

private:
    bool isInsideActiveParcel(int32_t local_id, const std::string& parcel_uuid) const;
    ParcelIsolationConfig config_;
};

} // namespace hybridworld::inrealm
