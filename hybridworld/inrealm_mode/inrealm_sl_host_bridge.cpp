#include "llviewerprecompiledheaders.h"
#include "inrealm_sl_host_bridge.h"

#include "llagent.h"
#include "llcorehttputil.h"
#include "llnotificationsutil.h"
#include "llparcel.h"
#include "llrender.h"
#include "llviewerobject.h"
#include "llviewerparcelmgr.h"
#include "llviewerregion.h"
#include "llvoavatar.h"
#include "llvoavatarself.h"

#include <nlohmann/json.hpp>
#include <unordered_map>
#include <sstream>

namespace hybridworld::inrealm {

InRealmSlHostBridge::InRealmSlHostBridge() = default;

void InRealmSlHostBridge::initialize(
    const std::string& cloud_api_base,
    const std::string& gateway_token,
    const LLUUID& self_avatar_id)
{
    cloud_api_base_ = cloud_api_base;
    gateway_token_ = gateway_token;
    self_avatar_id_ = self_avatar_id;

    ParcelIsolationConfig cfg = controller_.parcelFilter().config();
    cfg.self_avatar_uuid = self_avatar_id_.asString();
    cfg.hide_outside_objects = true;
    cfg.hide_outside_avatars = true;
    controller_.parcelFilter().setConfig(cfg);

    controller_.setHudStateCallback([this](const InRealmHudBannerState& state) {
        this->updateViewerHudBanner(state);
    });

    if (!initialized_)
    {
        LLViewerParcelMgr::getInstance()->addAgentParcelChangedCallback(
            [this]() { this->onAgentParcelChanged(); }
        );
        initialized_ = true;
    }

    onAgentParcelChanged();
}

void InRealmSlHostBridge::shutdown()
{
    ++parcel_request_generation_;
    controller_.terrainRenderer().clearAll();
    controller_.waterRenderer().clearAll();
}

void InRealmSlHostBridge::onAgentParcelChanged()
{
    LLViewerRegion* region = gAgent.getRegion();
    LLParcel* parcel = LLViewerParcelMgr::getInstance()->getAgentParcel();
    if (!region || !parcel)
    {
        controller_.onParcelChanged("", -1, false, "");
        return;
    }

    const std::string region_name = region->getName();
    const LLVector3d origin_global = region->getOriginGlobal();
    std::ostringstream corner_ss;
    corner_ss << "<" << origin_global.mdV[VX] << ", " << origin_global.mdV[VY] << ", 0>";

    const std::string parcel_uuid = parcel->getID().asString();
    const int32_t parcel_local_id = parcel->getLocalID();

    controller_.onParcelChanged(parcel_uuid, parcel_local_id, false, "");

    if (cloud_api_base_.empty() || gateway_token_.empty())
    {
        return;
    }

    fetchAndApplyParcelLayersAsync(region_name, corner_ss.str(), parcel_uuid, parcel_local_id);
}

void InRealmSlHostBridge::fetchAndApplyParcelLayersAsync(
    const std::string& region_name,
    const std::string& region_corner,
    const std::string& parcel_uuid,
    int32_t parcel_local_id)
{
    const uint64_t req_gen = ++parcel_request_generation_;
    const std::string url = cloud_api_base_ + "/api/v1/sl/region-scenes?region_name=" +
                            LLURI::escape(region_name) + "&region_corner=" + LLURI::escape(region_corner);

    LLCore::HttpOptions::ptr_t options = std::make_shared<LLCore::HttpOptions>();
    options->setFollowRedirects(false);

    LLCore::HttpHeaders::ptr_t headers = std::make_shared<LLCore::HttpHeaders>();
    headers->append("X-InRealm-Gateway", gateway_token_);
    headers->append("Accept", "application/json");

    LLCoreHttpUtil::HttpCoroutineAdapter::ptr_t adapter =
        std::make_shared<LLCoreHttpUtil::HttpCoroutineAdapter>("InRealmRegionScenes", LLCore::HttpRequest::DEFAULT_POLICY_ID);

    LLSD result = adapter->getAndSuspend(url, options, headers);
    if (req_gen != parcel_request_generation_)
    {
        return;
    }

    LLSD http_results = result[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS];
    LLCore::HttpStatus status = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(http_results);
    if (!status)
    {
        controller_.onSceneAssetLoadFailed("Cloud region-scenes request failed (" + status.toString() + ")");
        return;
    }

    const std::string raw_body = result[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_RAW].asString();
    try
    {
        nlohmann::json doc = nlohmann::json::parse(raw_body);
        const auto& layers = doc.value("layers", nlohmann::json::array());

        bool found_matching_parcel = false;
        std::string matched_title;
        bool hide_outside = true;

        controller_.terrainRenderer().clearAll();
        controller_.waterRenderer().clearAll();

        for (const auto& layer : layers)
        {
            const std::string layer_parcel = layer.value("parcel_id", "");
            if (!layer_parcel.empty() && layer_parcel != parcel_uuid)
            {
                continue;
            }

            found_matching_parcel = true;
            matched_title = layer.value("title", "InRealm Scene");
            hide_outside = layer.value("hide_outside_parcel", true);

            std::array<float, 3> anchor{128.0f, 128.0f, 0.0f};
            if (layer.contains("anchor_position") && layer["anchor_position"].is_array() && layer["anchor_position"].size() == 3)
            {
                anchor[0] = layer["anchor_position"][0].get<float>();
                anchor[1] = layer["anchor_position"][1].get<float>();
                anchor[2] = layer["anchor_position"][2].get<float>();
            }

            std::string load_err;
            if (!loadDownloadedLayerAssets(
                    layer.value("scene_id", ""),
                    layer.value("revision_number", 1),
                    anchor,
                    layer.value("manifest", nlohmann::json::object()).dump(),
                    layer.value("assets", nlohmann::json::array()).dump(),
                    load_err))
            {
                controller_.onSceneAssetLoadFailed(load_err);
                return;
            }
        }

        ParcelIsolationConfig cfg = controller_.parcelFilter().config();
        cfg.hide_outside_objects = hide_outside;
        cfg.hide_outside_avatars = hide_outside;
        controller_.parcelFilter().setConfig(cfg);

        controller_.onParcelChanged(parcel_uuid, parcel_local_id, found_matching_parcel, matched_title);
    }
    catch (const std::exception& ex)
    {
        controller_.onSceneAssetLoadFailed(std::string("Invalid region-scenes JSON: ") + ex.what());
    }
}

bool InRealmSlHostBridge::loadDownloadedLayerAssets(
    const std::string& scene_id,
    int revision_number,
    const std::array<float, 3>& anchor_pos,
    const std::string& manifest_json,
    const std::string& assets_json,
    std::string& out_error)
{
    try
    {
        nlohmann::json manifest = nlohmann::json::parse(manifest_json);
        nlohmann::json assets_arr = nlohmann::json::parse(assets_json);

        std::unordered_map<std::string, SignedAssetGrant> grants_by_path;
        for (const auto& a : assets_arr)
        {
            SignedAssetGrant g;
            g.path = a.value("path", "");
            g.sha256 = a.value("sha256", "");
            g.url = a.value("url", "");
            g.media_type = a.value("media_type", "");
            if (!g.path.empty())
            {
                grants_by_path[g.path] = std::move(g);
            }
        }

        // 1. 解析并下载三材质 Terrain Layer（沙滩 / 草地 / 岩石）
        TerrainLayerSpec terrain;
        terrain.scene_id = scene_id;
        terrain.revision_number = revision_number;
        terrain.anchor_position = anchor_pos;
        terrain.enable_local_collision = false; // 角色仅在 SL 原生地面行走

        if (manifest.contains("terrain") && manifest["terrain"].is_object())
        {
            const auto& t = manifest["terrain"];
            if (t.contains("sizeMeters") && t["sizeMeters"].is_array() && t["sizeMeters"].size() == 2)
            {
                terrain.size_meters = {t["sizeMeters"][0].get<float>(), t["sizeMeters"][1].get<float>()};
            }
            if (t.contains("heightRangeMeters") && t["heightRangeMeters"].is_array() && t["heightRangeMeters"].size() == 2)
            {
                terrain.height_range_meters = {t["heightRangeMeters"][0].get<float>(), t["heightRangeMeters"][1].get<float>()};
            }
            terrain.skirt_depth_meters = t.value("skirtDepthMeters", 8.0f);

            const std::string hm_path = t.value("heightmap", "");
            auto hm_it = grants_by_path.find(hm_path);
            if (hm_it != grants_by_path.end())
            {
                std::vector<uint8_t> hm_bytes;
                if (!InRealmAssetLoader::downloadAndVerifyGrant(hm_it->second, hm_bytes, out_error))
                {
                    return false;
                }
                if (!InRealmAssetLoader::decodeHeightmapPng(
                        hm_bytes, terrain.grid_width, terrain.grid_height, terrain.normalized_heights, out_error))
                {
                    return false;
                }
            }

            const std::string sm_path = t.value("splatmap", "");
            if (!sm_path.empty())
            {
                auto sm_it = grants_by_path.find(sm_path);
                if (sm_it != grants_by_path.end())
                {
                    std::vector<uint8_t> sm_bytes;
                    if (!InRealmAssetLoader::downloadAndVerifyGrant(sm_it->second, sm_bytes, out_error))
                    {
                        return false;
                    }
                    if (!InRealmAssetLoader::decodeSplatmapPng(
                            sm_bytes, terrain.grid_width, terrain.grid_height, terrain.splat_weights, out_error))
                    {
                        return false;
                    }
                }
            }
        }

        if (terrain.grid_width < 2 || terrain.grid_height < 2)
        {
            terrain.grid_width = 2;
            terrain.grid_height = 2;
            terrain.normalized_heights = {0.2f, 0.2f, 0.2f, 0.2f};
        }
        controller_.terrainRenderer().upsertLayer(terrain);

        // 2. 解析并下载局部 Water Layer
        if (manifest.contains("water") && manifest["water"].is_string())
        {
            const std::string water_path = manifest["water"].get<std::string>();
            auto w_it = grants_by_path.find(water_path);
            if (w_it != grants_by_path.end())
            {
                std::vector<uint8_t> w_bytes;
                if (!InRealmAssetLoader::downloadAndVerifyGrant(w_it->second, w_bytes, out_error))
                {
                    return false;
                }
                WaterLayerSpec water;
                if (!InRealmAssetLoader::parseWaterJson(w_bytes, scene_id, anchor_pos, terrain.size_meters, water, out_error))
                {
                    return false;
                }
                controller_.waterRenderer().upsertWaterLayer(water);
            }
        }
        return true;
    }
    catch (const std::exception& ex)
    {
        out_error = ex.what();
        return false;
    }
}

bool InRealmSlHostBridge::shouldRenderObject(const LLViewerObject* obj) const
{
    if (!obj || controller_.mode() != ViewerRenderMode::InRealmParcelMode)
    {
        return true;
    }

    const bool is_hud_or_attachment = obj->isHUDAttachment() || obj->isAttachment();
    std::string owner_uuid;
    if (obj->mDrawable.notNull() && obj->getRootEdit() && isAvatarSelf(obj->getRootEdit()))
    {
        owner_uuid = self_avatar_id_.asString();
    }

    int32_t obj_parcel_local_id = -1;
    LLViewerRegion* region = obj->getRegion();
    if (region)
    {
        const LLVector3 pos_region = obj->getPositionRegion();
        obj_parcel_local_id = LLViewerParcelMgr::getInstance()->getParcelLocalIDAtPosition(
            region->getPosGlobalFromRegion(pos_region)
        );
    }

    return controller_.parcelFilter().shouldRenderSlObject(
        obj->getID().asString(),
        owner_uuid,
        obj_parcel_local_id,
        "",
        is_hud_or_attachment
    );
}

bool InRealmSlHostBridge::shouldRenderAvatar(const LLVOAvatar* avatar) const
{
    if (!avatar || controller_.mode() != ViewerRenderMode::InRealmParcelMode)
    {
        return true;
    }

    if (avatar->isSelf())
    {
        return true;
    }

    int32_t avatar_parcel_local_id = -1;
    LLViewerRegion* region = avatar->getRegion();
    if (region)
    {
        avatar_parcel_local_id = LLViewerParcelMgr::getInstance()->getParcelLocalIDAtPosition(
            avatar->getPositionGlobal()
        );
    }

    return controller_.parcelFilter().shouldRenderSlAvatar(
        avatar->getID().asString(),
        avatar_parcel_local_id,
        ""
    );
}

void InRealmSlHostBridge::renderWorldPass(double elapsed_seconds, const LLVector3& camera_pos_agent)
{
    if (controller_.mode() != ViewerRenderMode::InRealmParcelMode)
    {
        return;
    }
    std::array<float, 3> cam{camera_pos_agent.mV[VX], camera_pos_agent.mV[VY], camera_pos_agent.mV[VZ]};
    controller_.renderFrame(elapsed_seconds, cam);
}

void InRealmSlHostBridge::exitToStandardSlManually()
{
    controller_.exitToStandardSlManually();
}

void InRealmSlHostBridge::enableInRealmModeManually()
{
    controller_.enableInRealmModeManually();
}

void InRealmSlHostBridge::toggleModeManually()
{
    controller_.toggleModeManually();
}

void InRealmSlHostBridge::updateViewerHudBanner(const InRealmHudBannerState& state)
{
    if (state.show_banner)
    {
        LLSD args;
        args["MESSAGE"] = state.status_message;
        LLNotificationsUtil::add("SystemMessageTip", args);
    }
}

} // namespace hybridworld::inrealm
