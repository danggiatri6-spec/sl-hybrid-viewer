#pragma once

#include "inrealm_asset_loader.h"
#include "inrealm_mode_controller.h"
#include "llsingleton.h"
#include "lluuid.h"
#include "v3math.h"
#include <boost/signals2/connection.hpp>
#include <string>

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
    bool shouldRenderAvatar(const LLVOAvatar* avatar) const;
    bool shouldRenderSlNativeWater() const;
    bool shouldRenderSlNativeSky() const;

    void renderSkyPass(double elapsed_seconds, const LLVector3& camera_pos_agent);
    void renderWorldPass(double elapsed_seconds, const LLVector3& camera_pos_agent);

    void exitToStandardSlManually();
    void enableInRealmModeManually();
    void toggleModeManually();

    InRealmModeController& controller() { return controller_; }
    const InRealmModeController& controller() const { return controller_; }

private:
    void fetchAndApplyParcelLayersAsync(
        const std::string& region_name,
        const std::string& region_corner,
        const std::string& parcel_uuid,
        int32_t parcel_local_id
    );

    bool loadDownloadedLayerAssets(
        const std::string& scene_id,
        int revision_number,
        const std::array<float, 3>& anchor_pos,
        const std::string& manifest_json,
        const std::string& assets_json,
        std::string& out_error
    );

    void updateViewerHudBanner(const InRealmHudBannerState& state);

    std::string cloud_api_base_;
    std::string gateway_token_;
    LLUUID self_avatar_id_;
    bool initialized_{false};
    uint64_t parcel_request_generation_{0};
    boost::signals2::connection parcel_changed_conn_;

    InRealmModeController controller_;
};

} // namespace hybridworld::inrealm
