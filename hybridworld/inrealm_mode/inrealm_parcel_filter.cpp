/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

#include "inrealm_parcel_filter.h"

namespace hybridworld::inrealm {

void InRealmParcelFilter::setConfig(const ParcelIsolationConfig& config) {
    config_ = config;
}

bool InRealmParcelFilter::isInsideActiveParcel(int32_t local_id, const std::string& parcel_uuid) const {
    if (!config_.active_parcel_uuid.empty() && !parcel_uuid.empty()) {
        return config_.active_parcel_uuid == parcel_uuid;
    }
    if (config_.active_parcel_local_id >= 0) {
        return local_id >= 0 && config_.active_parcel_local_id == local_id;
    }
    // Fail-closed while active parcel identity is unresolved (teleport / region switch).
    // Callers still unconditionally keep Standard SL mode, self avatar, self HUD and self attachments visible.
    return false;
}

bool InRealmParcelFilter::shouldRenderSlObject(
    const std::string& /*object_uuid*/,
    const std::string& owner_avatar_uuid,
    int32_t object_parcel_local_id,
    const std::string& object_parcel_uuid,
    bool is_hud_or_attachment
) const {
    if (!config_.enabled || !config_.hide_outside_objects) {
        return true;
    }
    // Always render self HUDs and worn attachments
    if (is_hud_or_attachment && !config_.self_avatar_uuid.empty() && owner_avatar_uuid == config_.self_avatar_uuid) {
        return true;
    }
    return isInsideActiveParcel(object_parcel_local_id, object_parcel_uuid);
}

bool InRealmParcelFilter::shouldRenderSlAvatar(
    const std::string& avatar_uuid,
    int32_t avatar_parcel_local_id,
    const std::string& avatar_parcel_uuid
) const {
    if (!config_.enabled || !config_.hide_outside_avatars) {
        return true;
    }
    // Never hide the local user's own avatar
    if (!config_.self_avatar_uuid.empty() && avatar_uuid == config_.self_avatar_uuid) {
        return true;
    }
    return isInsideActiveParcel(avatar_parcel_local_id, avatar_parcel_uuid);
}

} // namespace hybridworld::inrealm
