#pragma once

#include "inrealm_asset_loader.h"
#include "inrealm_mode_controller.h"
#include "inrealm_portrait_controller.h"
#include "inrealm_scene_builder.h"
#include "llsingleton.h"
#include "lluuid.h"
#include "v3math.h"
#include <boost/signals2/connection.hpp>
#include <cstdint>
#include <string>
#include <unordered_map>

class LLViewerObject;
class LLVOAvatar;
class LLParcel;

namespace hybridworld::inrealm {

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

    void onAgentParcelChanged();

    bool shouldRenderObject(const LLViewerObject* obj) const;
    bool shouldRenderObjectBoundsAgent(const LLVector3& min_agent, const LLVector3& max_agent) const;
    bool shouldRenderAvatar(const LLVOAvatar* avatar) const;
    bool shouldRenderSlNativeWater() const;
    bool shouldRenderSlNativeTerrain() const;
    bool shouldRenderSlNativeSky() const;

    void renderSkyPass(double elapsed_seconds, const LLVector3& camera_pos_agent);
    void renderWorldPass(double elapsed_seconds, const LLVector3& camera_pos_agent);
    void renderPostAlphaPass(double elapsed_seconds, const LLVector3& camera_pos_agent);

    void exitToStandardSlManually();
    void enableInRealmModeManually();
    void toggleModeManually();

    // Intercepts local chat commands (/inrealm up|down|z ... or /88 up|down|z ...)
    // and forwards them directly to POST /api/v1/sl/anchor-command without
    // broadcasting to SL public chat. Returns true if consumed.
    bool handleChatCommand(const std::string& utf8_text, int32_t channel);

    InRealmModeController& controller() { return controller_; }
    const InRealmModeController& controller() const { return controller_; }

    InRealmSceneBuilder& sceneBuilder() { return scene_builder_; }
    const InRealmSceneBuilder& sceneBuilder() const { return scene_builder_; }

    // Portrait optics (50/85/135mm anti-distortion + Dolly Zoom) & 3-point face auto-lighting
    InRealmPortraitConfig& portraitConfig() { return portrait_controller_.config(); }
    const InRealmPortraitConfig& portraitConfig() const { return portrait_controller_.config(); }
    InRealmPortraitController& portraitController() { return portrait_controller_; }
    const InRealmPortraitOutput& getPortraitOutput() const { return portrait_controller_.output(); }
    void setPortraitTargetUUID(const std::string& uuid) { portrait_controller_.setTargetAvatarUUID(uuid); }
    void resetPortraitTargetToSelf() { portrait_controller_.resetTargetToSelf(); }
    void syncWaterAnchorFromBuilder();
    bool canCurrentUserModifyScene() const;
    const std::string& cloudApiBase() const { return cloud_api_base_; }
    const std::string& gatewayToken() const { return gateway_token_; }

    struct CloudSceneSummary
    {
        std::string id;
        std::string title;
        std::string status;
        std::string visibility = "public";
        bool cap_sky = true;
        bool cap_ocean = true;
        bool cap_lake = false;
        bool cap_river = false;
        bool cap_river_lake = false;
        bool cap_season = false;
        bool cap_wind = false;
        bool cap_foliage_scale = false;
    };

    void fetchScenesListAsync(
        std::function<void(bool, const std::vector<CloudSceneSummary>&, const std::string&)> callback
    );
    void activateCloudSceneAsync(
        const std::string& scene_id,
        std::function<void(bool, const std::string&)> callback,
        std::optional<float> override_anchor_z = std::nullopt,
        bool confirm_extra_slot = false
    );
    void deletePrivateSceneAsync(
        const std::string& scene_id,
        std::function<void(bool, const std::string&)> callback
    );
    struct AccountLicenseSummary {
        std::string id;
        std::string region_name;
        std::string parcel_id;
        float base_anchor_z = 0.0f;
        bool has_base_z = false;
        std::string plan_tier;
    };
    void fetchAccountSummaryAsync(
        std::function<void(bool, int, const std::vector<AccountLicenseSummary>&, const std::string&)> callback
    );
    void switchParcelLicenseTierAsync(
        const std::string& license_id,
        const std::string& plan_tier,
        std::function<void(bool, const std::string&)> callback
    );
    void revokeParcelLicenseAsync(
        const std::string& license_id,
        std::function<void(bool, const std::string&)> callback
    );
    std::string currentSceneTitle() const { return current_scene_title_; }
    bool isCurrentScenePublic() const { return current_scene_is_public_; }
    bool isCurrentUserCreator() const { return current_user_is_creator_; }
    void setSurfaceWalkEnabled(bool enabled) { surface_walk_enabled_ = enabled; }
    bool isSurfaceWalkEnabled() const { return surface_walk_enabled_; }
    void updateSurfaceWalk();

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
        float root_yaw_rad,
        const std::string& manifest_json,
        const std::string& assets_json,
        std::string& out_error
    );

    void updateViewerHudBanner(const InRealmHudBannerState& state);
    void syncNativeOceanHeight();

    std::string cloud_api_base_;
    std::string gateway_token_;
    LLUUID self_avatar_id_;
    bool initialized_{false};
    uint64_t parcel_request_generation_{0};
    boost::signals2::connection parcel_changed_conn_;

    bool water_override_active_{false};
    float active_water_z_{20.0f};
    std::unordered_map<uint64_t, float> saved_region_water_heights_;

    InRealmModeController controller_;
    InRealmSceneBuilder scene_builder_;
    InRealmPortraitController portrait_controller_;
    std::string current_scene_title_;
    bool current_scene_is_public_{false};
    bool current_user_is_creator_{false};
    bool surface_walk_enabled_{true};
};

} // namespace hybridworld::inrealm
