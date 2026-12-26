/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

#pragma once

#include "inrealm_asset_loader.h"
#include "inrealm_local_scene_pack.h"
#include "inrealm_mode_controller.h"
#include "inrealm_scene_builder.h"
#include "llsingleton.h"
#include "lluuid.h"
#include "v3math.h"
#include <boost/signals2/connection.hpp>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

class LLViewerObject;
class LLVOAvatar;
class LLParcel;

namespace hybridworld::inrealm {

struct InRealmInventoryEntry
{
    std::string id;
    std::string asset_id;
    std::string asset_url;
    std::string name;
    std::string category;
    bool allow_copy{true};
    int deployed_count{0};
};

// Vertical extent (region-local Z) of the scene content loaded for one layer:
// terrain height range + skirt, water level, and GLB model bounds. Used to
// derive that layer's own visibility range instead of a shared fixed band.
struct InRealmLayerContentBounds
{
    bool valid{false};
    float min_z{0.0f};
    float max_z{0.0f};
};

class InRealmSlHostBridge : public LLSingleton<InRealmSlHostBridge>
{
    LLSINGLETON(InRealmSlHostBridge);
    ~InRealmSlHostBridge() override = default;

public:
    void initialize(
        const std::string& cloud_api_base,
        const std::string& gateway_token,
        const LLUUID& self_avatar_id
    );
    void shutdown();
    bool isInitialized() const { return initialized_; }
    // Lazily initialize once per logged-in agent/region session on main thread.
    void ensureRuntimeInitialized();

    void onAgentParcelChanged();
    void processPendingGpuDeletes();

    bool shouldRenderObject(const LLViewerObject* obj) const;
    bool shouldRenderObjectBoundsAgent(const LLVector3& min_agent, const LLVector3& max_agent) const;
    bool shouldRenderAvatar(const LLVOAvatar* avatar) const;
    bool handleChatCommand(const std::string& utf8_text, int32_t channel);
    bool shouldRenderSlNativeWater() const;
    bool shouldRenderSlNativeTerrain() const;
    bool shouldRenderSlNativeSky() const;

    void renderSkyPass(double elapsed_seconds, const LLVector3& camera_pos_agent);
    void renderWorldPass(double elapsed_seconds, const LLVector3& camera_pos_agent);
    void renderPostAlphaPass(double elapsed_seconds, const LLVector3& camera_pos_agent);

    void exitToStandardSlManually();
    void enableInRealmModeManually();
    void toggleModeManually();

    // ---- InRealm Local: offline ".inrealm" scene packages -------------------
    // Opening a pack imports it into the local library (replacing a previous
    // revision with the same scene id) and loads it without any cloud API,
    // gateway token or InRealm sign-in. Closing restores the parcel's cloud /
    // standard SL state.
    bool openLocalScenePackFile(const std::string& pack_path);
    bool openInstalledLocalScene(const std::string& scene_id);
    bool closeLocalScenePack();
    bool isLocalScenePackActive() const { return local_pack_active_; }
    const std::string& activeLocalSceneId() const { return local_pack_scene_id_; }
    std::string localSceneLibraryRoot() const;
    std::string describeLocalSceneLibrary() const;
    bool importLocalScenePackFile(const std::string& pack_path, std::string& out_message);
    bool removeInstalledLocalScene(const std::string& scene_id, std::string& out_message);

    // ---- Creator save flows: local export is separate from cloud publish --------
    // Export the current Creator scene as an offline ".inrealm" pack. Purely
    // local: no cloud API base, owner key or network; requires Creator mode.
    bool exportLocalScenePackToFile(const std::string& title, const std::string& out_path, std::string& out_message);
    // Cross-platform default export directory (LL_PATH_USER_SETTINGS/inrealm_exports).
    std::string defaultLocalExportDirectory() const;
    // Publish the current Creator scene to InRealm Cloud using the configured
    // per-owner credential (InRealmOwnerApiKey); success is reported only after
    // the server confirms the persisted scene/revision.
    void submitCurrentSceneForReview(const std::string& title);


    InRealmModeController& controller() { return controller_; }
    const InRealmModeController& controller() const { return controller_; }

    InRealmSceneBuilder& sceneBuilder() { return scene_builder_; }
    const InRealmSceneBuilder& sceneBuilder() const { return scene_builder_; }
    const std::string& cloudApiBase() const { return cloud_api_base_; }

private:
    void fetchAndApplyParcelLayersAsync(
        const std::string& region_name,
        const std::string& region_corner,
        const std::string& parcel_uuid,
        int32_t parcel_local_id
    );

    void applyAnchorChatCommandAsync(
        const std::string& region_name,
        const std::string& region_corner,
        const std::string& command_message
    );

    bool loadDownloadedLayerAssets(
        const std::string& scene_id,
        int revision_number,
        const std::array<float, 3>& anchor_pos,
        const std::string& manifest_json,
        const std::string& assets_json,
        std::string& out_error,
        InRealmLayerContentBounds* out_content_bounds = nullptr,
        const std::string& local_asset_root = std::string()
    );

    bool loadLocalSceneEntry(const local_pack::LocalSceneEntry& entry, std::string& out_error);
    void clearLocalScenePackState();

    void updateViewerHudBanner(const InRealmHudBannerState& state);
    std::vector<std::pair<std::string, std::string>> buildSlIdentityHeaders() const;
    // Confirms with the backend that the configured viewer session token is
    // bound to the currently logged-in SL avatar before any SL identity
    // request is sent. Reads only the server-returned bound avatar UUID.
    void verifyViewerSessionAsync();
    void fetchInventoryAsync();
    void fetchParcelInstancesAsync(const std::string& parcel_uuid);
    void fetchParcelBuildPermissionAsync(const std::string& parcel_uuid);
    void copyParcelInstanceAsync(const std::string& source_instance_id, const std::string& local_item_id, const std::array<float, 3>& offset);
    void updateParcelInstanceAsync(const SceneBuilderItem& item);
    void deleteParcelInstanceAsync(const std::string& local_item_id, const std::string& cloud_instance_id);
    std::vector<InRealmInventoryEntry> inventorySnapshot() const;
    void rezInventoryItemAsync(const std::string& inventory_item_id, const std::array<float, 3>& world_position);
    void refreshInventory() { fetchInventoryAsync(); }
    void setInventoryUpdatedCallback(std::function<void()> callback) { inventory_updated_callback_ = std::move(callback); }
    void setBuilderUpdatedCallback(std::function<void()> callback) { builder_updated_callback_ = std::move(callback); }
    void syncNativeOceanHeight();
    bool isLifecycleCurrent(uint64_t generation) const;

    std::string cloud_api_base_;
    std::string gateway_token_;
    LLUUID self_avatar_id_;
    std::string sl_username_;
    // Per-user server-issued viewer session token (no shared HMAC secret).
    std::string viewer_session_token_;
    // Lowercased avatar UUID confirmed by GET /api/v1/viewer/session.
    std::string viewer_session_bound_avatar_;
    bool viewer_session_verified_{false};
    bool viewer_session_warning_shown_{false};
    std::string active_parcel_uuid_;
    // Server-approved active scene bound to the current parcel; used for Full Mode writes.
    std::string active_scene_id_;
    mutable std::mutex inventory_mtx_;
    std::vector<InRealmInventoryEntry> inventory_items_;
    std::function<void()> inventory_updated_callback_;
    std::function<void()> builder_updated_callback_;
    boost::signals2::connection avatar_name_conn_;
    bool initialized_{false};
    // LLCoros fibers are cooperatively resumed on the launching thread. This generation
    // invalidates suspended work across shutdown/reinitialize without cross-thread access.
    uint64_t lifecycle_generation_{0};
    uint64_t parcel_request_generation_{0};
    // Invalidates stale ACL replies even when the avatar leaves a parcel and later returns to the same UUID.
    uint64_t build_permission_request_generation_{0};
    boost::signals2::connection parcel_changed_conn_;

    // InRealm Local offline scene pack state (main thread only).
    bool local_pack_active_{false};
    bool local_pack_hide_outside_{true};
    std::string local_pack_scene_id_;
    std::string local_pack_title_;
    std::string local_pack_dir_;

    bool water_override_active_{false};
    float active_water_z_{20.0f};
    std::unordered_map<uint64_t, float> saved_region_water_heights_;

    InRealmModeController controller_;
    InRealmSceneBuilder scene_builder_;
};

} // namespace hybridworld::inrealm
