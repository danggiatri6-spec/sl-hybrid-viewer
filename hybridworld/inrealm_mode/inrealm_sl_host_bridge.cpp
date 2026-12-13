#include "llviewerprecompiledheaders.h"
#include "inrealm_sl_host_bridge.h"

#include "llagent.h"
#include "llcorehttputil.h"
#include "llcoros.h"
#include "llenvironment.h"
#include "llgl.h"
#include "llglslshader.h"
#include "llnotificationsutil.h"
#include "llparcel.h"
#include "llrender.h"
#include "lluri.h"
#include "llviewercontrol.h"
#include "llviewerobject.h"
#include "llviewerparcelmgr.h"
#include "llviewerregion.h"
#include "llviewertexture.h"
#include "llvoavatar.h"
#include "llvoavatarself.h"
#include "llworld.h"

#include <boost/json.hpp>
#include <sstream>
#include <unordered_map>

namespace hybridworld::inrealm {

namespace {

float json_to_float(const boost::json::value& v, float def = 0.0f)
{
    if (v.is_double()) return static_cast<float>(v.as_double());
    if (v.is_int64()) return static_cast<float>(v.as_int64());
    if (v.is_uint64()) return static_cast<float>(v.as_uint64());
    return def;
}

std::string json_get_string(const boost::json::object& o, const char* key, const std::string& def = "")
{
    const auto* v = o.if_contains(key);
    return (v && v->is_string()) ? std::string(v->as_string().c_str(), v->as_string().size()) : def;
}

bool json_get_bool(const boost::json::object& o, const char* key, bool def = false)
{
    const auto* v = o.if_contains(key);
    return (v && v->is_bool()) ? v->as_bool() : def;
}

int json_get_int(const boost::json::object& o, const char* key, int def = 0)
{
    const auto* v = o.if_contains(key);
    if (!v) return def;
    if (v->is_int64()) return static_cast<int>(v->as_int64());
    if (v->is_uint64()) return static_cast<int>(v->as_uint64());
    return def;
}

float json_get_float(const boost::json::object& o, const char* key, float def = 0.0f)
{
    const auto* v = o.if_contains(key);
    return v ? json_to_float(*v, def) : def;
}

int32_t getAgentParcelLocalIdAtGlobal(const LLVector3d& pos_global)
{
    LLViewerRegion* region = gAgent.getRegion();
    LLParcel* agent_parcel = LLViewerParcelMgr::getInstance()->getAgentParcel();
    if (!region || !agent_parcel)
    {
        return -1;
    }
    const LLVector3 pos_region = region->getPosRegionFromGlobal(pos_global);
    const LLVector3& pmin = agent_parcel->getAABBMin();
    const LLVector3& pmax = agent_parcel->getAABBMax();
    if (pos_region.mV[VX] >= pmin.mV[VX] && pos_region.mV[VX] <= pmax.mV[VX] &&
        pos_region.mV[VY] >= pmin.mV[VY] && pos_region.mV[VY] <= pmax.mV[VY])
    {
        return agent_parcel->getLocalID();
    }
    return -1;
}

} // namespace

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

    LL_INFOS("InRealm") << "InRealmSlHostBridge::initialize api=" << cloud_api_base_
                        << " token_set=" << (!gateway_token_.empty())
                        << " self=" << self_avatar_id_ << LL_ENDL;

    if (!initialized_)
    {
        parcel_changed_conn_ = gAgent.addParcelChangedCallback(
            [this]() { this->onAgentParcelChanged(); }
        );
        initialized_ = true;
    }

    onAgentParcelChanged();
}

void InRealmSlHostBridge::shutdown()
{
    ++parcel_request_generation_;
    if (parcel_changed_conn_.connected())
    {
        parcel_changed_conn_.disconnect();
    }
    initialized_ = false;
    water_override_active_ = false;
    for (const auto& kv : saved_region_water_heights_)
    {
        if (LLViewerRegion* region = LLWorld::getInstance()->getRegionFromHandle(kv.first))
        {
            region->setWaterHeight(kv.second);
        }
    }
    saved_region_water_heights_.clear();
    if (gAgent.getRegion())
    {
        LLWorld::getInstance()->updateWaterObjects();
    }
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

    if (cloud_api_base_.empty())
    {
        controller_.onParcelChanged(parcel_uuid, parcel_local_id, false, "");
        LL_INFOS("InRealm") << "Skipping InRealm scene fetch on parcel " << parcel_local_id
                            << " (" << region_name << "): InRealmCloudApiBase is empty."
                            << LL_ENDL;
        return;
    }

    // Keep the active scene/ocean visible while fetching the updated parcel state
    // so crossing parcel boundaries inside the same region never flickers or drops water.

    const std::string region_corner = corner_ss.str();
    LLCoros::instance().launch(
        "InRealmRegionScenesCoro",
        [this, region_name, region_corner, parcel_uuid, parcel_local_id]() {
            this->fetchAndApplyParcelLayersAsync(region_name, region_corner, parcel_uuid, parcel_local_id);
        }
    );
}

void InRealmSlHostBridge::fetchAndApplyParcelLayersAsync(
    const std::string& region_name,
    const std::string& region_corner,
    const std::string& parcel_uuid,
    int32_t parcel_local_id)
{
    const uint64_t req_gen = ++parcel_request_generation_;
    std::string api_base = cloud_api_base_;
    while (!api_base.empty() && api_base.back() == '/') api_base.pop_back();
    const bool use_gateway_auth = !gateway_token_.empty();
    const std::string endpoint = use_gateway_auth ? "/api/v1/sl/region-scenes" : "/api/v1/public/region-scenes";
    const std::string url = api_base + endpoint + "?region_name=" +
                            LLURI::escape(region_name) + "&region_corner=" + LLURI::escape(region_corner);

    LLCore::HttpOptions::ptr_t options = std::make_shared<LLCore::HttpOptions>();
    options->setFollowRedirects(false);

    LLCore::HttpHeaders::ptr_t headers = std::make_shared<LLCore::HttpHeaders>();
    if (use_gateway_auth)
    {
        headers->append("X-InRealm-Gateway", gateway_token_);
    }
    headers->append("Accept", "application/json");

    LLCoreHttpUtil::HttpCoroutineAdapter::ptr_t adapter =
        std::make_shared<LLCoreHttpUtil::HttpCoroutineAdapter>("InRealmRegionScenes", LLCore::HttpRequest::DEFAULT_POLICY_ID);

    LLCore::HttpRequest::ptr_t http_request = std::make_shared<LLCore::HttpRequest>();
    LLSD result = adapter->getRawAndSuspend(http_request, url, options, headers);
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

    const LLSD::Binary& raw_bin = result[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_RAW].asBinary();
    const std::string raw_body(reinterpret_cast<const char*>(raw_bin.data()), raw_bin.size());
    LL_INFOS("InRealm") << "region-scenes HTTP OK bytes=" << raw_body.size()
                        << " region=" << region_name << " parcel=" << parcel_local_id << LL_ENDL;
    try
    {
        boost::json::value parsed = boost::json::parse(raw_body);
        if (!parsed.is_object())
        {
            controller_.onSceneAssetLoadFailed("Invalid region-scenes JSON: expected object");
            return;
        }
        const auto& doc = parsed.as_object();
        const auto* layers_val = doc.if_contains("layers");

        bool found_matching_parcel = false;
        std::string matched_title;
        bool hide_outside = true;

        controller_.terrainRenderer().clearAll();
        controller_.waterRenderer().clearAll();

        if (layers_val && layers_val->is_array())
        {
            for (const auto& layer_val : layers_val->as_array())
            {
                if (!layer_val.is_object())
                {
                    continue;
                }
                const auto& layer = layer_val.as_object();
                const std::string layer_parcel = json_get_string(layer, "parcel_id");
                if (!layer_parcel.empty() && layer_parcel != parcel_uuid)
                {
                    continue;
                }

                found_matching_parcel = true;
                matched_title = json_get_string(layer, "title", "InRealm Scene");
                hide_outside = json_get_bool(layer, "hide_outside_parcel", true);

                std::array<float, 3> anchor{128.0f, 128.0f, 0.0f};
                if (const auto* ap = layer.if_contains("anchor_position");
                    ap && ap->is_array() && ap->as_array().size() == 3)
                {
                    const auto& arr = ap->as_array();
                    anchor[0] = json_to_float(arr[0], 128.0f);
                    anchor[1] = json_to_float(arr[1], 128.0f);
                    anchor[2] = json_to_float(arr[2], 0.0f);
                }

                // Convert region-local anchor coordinates into Viewer Agent render space
                if (LLViewerRegion* cur_region = gAgent.getRegion())
                {
                    const LLVector3 anchor_agent = cur_region->getPosAgentFromRegion(
                        LLVector3(anchor[0], anchor[1], anchor[2])
                    );
                    anchor = {anchor_agent.mV[VX], anchor_agent.mV[VY], anchor_agent.mV[VZ]};
                    LL_INFOS("InRealm") << "Converted anchor to agent space: ("
                                        << anchor[0] << ", " << anchor[1] << ", " << anchor[2] << ")" << LL_ENDL;
                }

                const auto* man_val = layer.if_contains("manifest");
                const auto* assets_val = layer.if_contains("assets");
                const std::string manifest_str = man_val ? boost::json::serialize(*man_val) : "{}";
                const std::string assets_str = assets_val ? boost::json::serialize(*assets_val) : "[]";

                std::string load_err;
                if (!loadDownloadedLayerAssets(
                        json_get_string(layer, "scene_id"),
                        json_get_int(layer, "revision_number", 1),
                        anchor,
                        manifest_str,
                        assets_str,
                        load_err))
                {
                    controller_.onSceneAssetLoadFailed(load_err);
                    return;
                }
            }
        }

        ParcelIsolationConfig cfg = controller_.parcelFilter().config();
        cfg.hide_outside_objects = hide_outside;
        cfg.hide_outside_avatars = hide_outside;
        controller_.parcelFilter().setConfig(cfg);

        LL_INFOS("InRealm") << "Applying parcel state: parcel=" << parcel_local_id
                            << " matched=" << found_matching_parcel
                            << " title=" << matched_title << LL_ENDL;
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
        boost::json::value manifest_val = boost::json::parse(manifest_json);
        boost::json::value assets_val = boost::json::parse(assets_json);
        if (!manifest_val.is_object() || !assets_val.is_array())
        {
            out_error = "Invalid manifest/assets JSON payload";
            return false;
        }
        const auto& manifest = manifest_val.as_object();

        std::unordered_map<std::string, SignedAssetGrant> grants_by_path;
        for (const auto& a_val : assets_val.as_array())
        {
            if (!a_val.is_object()) continue;
            const auto& a = a_val.as_object();
            SignedAssetGrant g;
            g.path = json_get_string(a, "path");
            g.sha256 = json_get_string(a, "sha256");
            g.url = json_get_string(a, "url");
            g.media_type = json_get_string(a, "media_type");
            if (!g.path.empty())
            {
                grants_by_path[g.path] = std::move(g);
            }
        }

        TerrainLayerSpec terrain;
        terrain.scene_id = scene_id;
        terrain.revision_number = revision_number;
        terrain.anchor_position = anchor_pos;
        terrain.enable_local_collision = false;

        if (const auto* t_val = manifest.if_contains("terrain"); t_val && t_val->is_object())
        {
            const auto& t = t_val->as_object();
            if (const auto* sz = t.if_contains("sizeMeters"); sz && sz->is_array() && sz->as_array().size() == 2)
            {
                const auto& arr = sz->as_array();
                terrain.size_meters = {json_to_float(arr[0], 128.0f), json_to_float(arr[1], 128.0f)};
            }
            if (const auto* hr = t.if_contains("heightRangeMeters"); hr && hr->is_array() && hr->as_array().size() == 2)
            {
                const auto& arr = hr->as_array();
                terrain.height_range_meters = {json_to_float(arr[0], -4.0f), json_to_float(arr[1], 28.0f)};
            }
            terrain.skirt_depth_meters = json_get_float(t, "skirtDepthMeters", 8.0f);

            const std::string hm_path = json_get_string(t, "heightmap");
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

            const std::string sm_path = json_get_string(t, "splatmap");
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

        if (const auto* w_val = manifest.if_contains("water"); w_val && w_val->is_string())
        {
            const std::string water_path(w_val->as_string().c_str(), w_val->as_string().size());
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
    if (obj->mDrawable != nullptr && obj->getRootEdit() &&
        obj->getRootEdit()->isAvatar() &&
        static_cast<LLVOAvatar*>(obj->getRootEdit())->isSelf())
    {
        owner_uuid = self_avatar_id_.asString();
    }

    int32_t obj_parcel_local_id = -1;
    LLViewerRegion* region = obj->getRegion();
    if (region)
    {
        const LLVector3 pos_region = obj->getPositionRegion();
        obj_parcel_local_id = getAgentParcelLocalIdAtGlobal(region->getPosGlobalFromRegion(pos_region));
    }

    return controller_.parcelFilter().shouldRenderSlObject(
        obj->getID().asString(),
        owner_uuid,
        obj_parcel_local_id,
        "",
        is_hud_or_attachment
    );
}

bool InRealmSlHostBridge::shouldRenderObjectBoundsAgent(const LLVector3& min_agent, const LLVector3& max_agent) const
{
    if (controller_.mode() != ViewerRenderMode::InRealmParcelMode ||
        !controller_.parcelFilter().config().hide_outside_objects)
    {
        return true;
    }

    LLViewerRegion* region = gAgent.getRegion();
    LLParcel* agent_parcel = LLViewerParcelMgr::getInstance()->getAgentParcel();
    if (!region || !agent_parcel)
    {
        return true;
    }

    const LLVector3 rmin = region->getPosRegionFromAgent(min_agent);
    const LLVector3 rmax = region->getPosRegionFromAgent(max_agent);
    const LLVector3& pmin = agent_parcel->getAABBMin();
    const LLVector3& pmax = agent_parcel->getAABBMax();

    const float obj_min_x = llmin(rmin.mV[VX], rmax.mV[VX]);
    const float obj_max_x = llmax(rmin.mV[VX], rmax.mV[VX]);
    const float obj_min_y = llmin(rmin.mV[VY], rmax.mV[VY]);
    const float obj_max_y = llmax(rmin.mV[VY], rmax.mV[VY]);

    return (obj_max_x >= pmin.mV[VX] && obj_min_x <= pmax.mV[VX] &&
            obj_max_y >= pmin.mV[VY] && obj_min_y <= pmax.mV[VY]);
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

    const int32_t avatar_parcel_local_id = getAgentParcelLocalIdAtGlobal(avatar->getPositionGlobal());
    return controller_.parcelFilter().shouldRenderSlAvatar(
        avatar->getID().asString(),
        avatar_parcel_local_id,
        ""
    );
}

bool InRealmSlHostBridge::shouldRenderSlNativeWater() const
{
    // Always keep SL's native ocean & VoidWater enabled so every skybox layer
    // gets a seamless, infinite, reflective horizon ocean matching the EEP sky.
    return true;
}

bool InRealmSlHostBridge::shouldRenderSlNativeTerrain() const
{
    return controller_.mode() != ViewerRenderMode::InRealmParcelMode;
}

bool InRealmSlHostBridge::shouldRenderSlNativeSky() const
{
    // Preserve SL native gSky / LLEnvironment sky and atmospheric lighting.
    return true;
}

void InRealmSlHostBridge::renderSkyPass(double /*elapsed_seconds*/, const LLVector3& /*camera_pos_agent*/)
{
    // Use SL native WindLight/EEP sky so SL objects/avatars and InRealm
    // terrain/water always share the exact same sky, sun, clouds, and atmosphere.
}

void InRealmSlHostBridge::syncNativeOceanHeight()
{
    const bool want_override =
        (controller_.mode() == ViewerRenderMode::InRealmParcelMode) &&
        !controller_.waterRenderer().layers().empty();

    if (!want_override)
    {
        if (water_override_active_ || !saved_region_water_heights_.empty())
        {
            for (const auto& kv : saved_region_water_heights_)
            {
                if (LLViewerRegion* region = LLWorld::getInstance()->getRegionFromHandle(kv.first))
                {
                    region->setWaterHeight(kv.second);
                }
            }
            saved_region_water_heights_.clear();
            water_override_active_ = false;
            if (gAgent.getRegion())
            {
                LLWorld::getInstance()->updateWaterObjects();
            }
            LL_INFOS("InRealm") << "Restored SL native ocean heights." << LL_ENDL;
        }
        return;
    }

    const WaterLayerSpec& active_water = controller_.waterRenderer().layers().front();
    const float target_z = active_water.anchor_position[2] + active_water.local_water_level_offset;

    bool changed = !water_override_active_ || (std::abs(active_water_z_ - target_z) > 0.01f);
    for (LLViewerRegion* region : LLWorld::getInstance()->getRegionList())
    {
        if (!region)
        {
            continue;
        }
        const uint64_t handle = region->getHandle();
        if (saved_region_water_heights_.find(handle) == saved_region_water_heights_.end())
        {
            saved_region_water_heights_[handle] = region->getWaterHeight();
            changed = true;
        }
        if (std::abs(region->getWaterHeight() - target_z) > 0.01f)
        {
            region->setWaterHeight(target_z);
            changed = true;
        }
    }

    if (changed)
    {
        active_water_z_ = target_z;
        water_override_active_ = true;
        LLWorld::getInstance()->updateWaterObjects();
        LL_INFOS("InRealm") << "Synced SL native ocean + VoidWater to Z=" << target_z
                            << " across " << saved_region_water_heights_.size() << " region(s)." << LL_ENDL;
    }
}

void InRealmSlHostBridge::renderWorldPass(double elapsed_seconds, const LLVector3& camera_pos_agent)
{
    syncNativeOceanHeight();
    if (controller_.mode() != ViewerRenderMode::InRealmParcelMode)
    {
        return;
    }
    std::array<float, 3> cam{camera_pos_agent.mV[VX], camera_pos_agent.mV[VY], camera_pos_agent.mV[VZ]};
    controller_.terrainRenderer().renderAllLayers(cam);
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
    const std::string live_api = gSavedSettings.getString("InRealmCloudApiBase");
    const std::string live_token = gSavedSettings.getString("InRealmGatewayToken");
    const bool config_changed = (live_api != cloud_api_base_) || (live_token != gateway_token_);
    cloud_api_base_ = live_api;
    gateway_token_ = live_token;

    LL_INFOS("InRealm") << "toggleModeManually called: mode=" << static_cast<int>(controller_.mode())
                        << " has_scene=" << controller_.parcelHasInRealmScene()
                        << " api=" << cloud_api_base_
                        << " token_set=" << (!gateway_token_.empty()) << LL_ENDL;

    if (controller_.mode() == ViewerRenderMode::InRealmParcelMode)
    {
        controller_.exitToStandardSlManually();
        return;
    }

    if (controller_.parcelHasInRealmScene())
    {
        controller_.enableInRealmModeManually();
        return;
    }

    LLSD args;
    if (cloud_api_base_.empty())
    {
        args["MESSAGE"] = "InRealm: please configure InRealmCloudApiBase in Debug Settings first (no scene loaded).";
    }
    else if (config_changed)
    {
        args["MESSAGE"] = "InRealm: settings updated, re-querying current parcel scene...";
        onAgentParcelChanged();
    }
    else
    {
        args["MESSAGE"] = "InRealm: no bound scene on current parcel yet. Re-querying...";
        onAgentParcelChanged();
    }
    LLNotificationsUtil::add("SystemMessageTip", args);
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

bool InRealmSlHostBridge::handleChatCommand(const std::string& utf8_text, int32_t channel)
{
    std::string trimmed = utf8_text;
    while (!trimmed.empty() && (trimmed.front() == ' ' || trimmed.front() == '\t')) trimmed.erase(trimmed.begin());
    while (!trimmed.empty() && (trimmed.back() == ' ' || trimmed.back() == '\t')) trimmed.pop_back();
    if (trimmed.empty())
    {
        return false;
    }

    std::string command_payload;
    if (channel == 88)
    {
        command_payload = trimmed;
    }
    else if (channel == 0)
    {
        const std::string prefix = "/inrealm ";
        if (trimmed.size() > prefix.size() &&
            LLStringUtil::compareInsensitive(trimmed.substr(0, prefix.size()), prefix) == 0)
        {
            command_payload = trimmed.substr(prefix.size());
        }
        else if (trimmed.rfind("/88 ", 0) == 0)
        {
            command_payload = trimmed.substr(4);
        }
    }

    if (command_payload.empty())
    {
        return false;
    }

    const std::string live_api = gSavedSettings.getString("InRealmCloudApiBase");
    const std::string live_token = gSavedSettings.getString("InRealmGatewayToken");
    cloud_api_base_ = live_api;
    gateway_token_ = live_token;

    if (cloud_api_base_.empty() || gateway_token_.empty())
    {
        LLSD args;
        args["MESSAGE"] = "InRealm: configure InRealmCloudApiBase and InRealmGatewayToken in Debug Settings first.";
        LLNotificationsUtil::add("SystemMessageTip", args);
        return true;
    }

    LLViewerRegion* region = gAgent.getRegion();
    if (!region)
    {
        return true;
    }

    const std::string region_name = region->getName();
    const LLVector3d origin_global = region->getOriginGlobal();
    std::ostringstream corner_ss;
    corner_ss << "<" << origin_global.mdV[VX] << ", " << origin_global.mdV[VY] << ", 0>";
    const std::string region_corner = corner_ss.str();

    LL_INFOS("InRealm") << "Intercepted chat command on channel " << channel
                        << " region=" << region_name << " cmd=" << command_payload << LL_ENDL;

    LLCoros::instance().launch(
        "InRealmAnchorCmdCoro",
        [this, region_name, region_corner, command_payload]() {
            this->applyAnchorChatCommandAsync(region_name, region_corner, command_payload);
        }
    );
    return true;
}

void InRealmSlHostBridge::applyAnchorChatCommandAsync(
    const std::string& region_name,
    const std::string& region_corner,
    const std::string& command_message)
{
    std::string api_base = cloud_api_base_;
    while (!api_base.empty() && api_base.back() == '/') api_base.pop_back();
    const std::string url = api_base + "/api/v1/sl/anchor-command";

    boost::json::object payload;
    payload["region_name"] = region_name;
    payload["region_corner"] = region_corner;
    payload["speaker_uuid"] = self_avatar_id_.asString();
    payload["message"] = command_message;
    const std::string body_str = boost::json::serialize(payload);

    LLCore::BufferArray::ptr_t raw_body(new LLCore::BufferArray());
    raw_body->append(body_str.data(), body_str.size());

    LLCore::HttpOptions::ptr_t options = std::make_shared<LLCore::HttpOptions>();
    options->setFollowRedirects(false);

    LLCore::HttpHeaders::ptr_t headers = std::make_shared<LLCore::HttpHeaders>();
    headers->append("Content-Type", "application/json");
    headers->append("Accept", "application/json");
    headers->append("X-InRealm-Gateway", gateway_token_);

    LLCoreHttpUtil::HttpCoroutineAdapter::ptr_t adapter =
        std::make_shared<LLCoreHttpUtil::HttpCoroutineAdapter>("InRealmAnchorCmd", LLCore::HttpRequest::DEFAULT_POLICY_ID);
    LLCore::HttpRequest::ptr_t http_request = std::make_shared<LLCore::HttpRequest>();

    LLSD result = adapter->postRawAndSuspend(http_request, url, raw_body, options, headers);
    LLSD http_results = result[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS];
    LLCore::HttpStatus status = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(http_results);

    LLSD args;
    if (!status)
    {
        std::string err_msg = "InRealm height command failed (" + status.toString() + ")";
        if (result.has(LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_RAW))
        {
            const LLSD::Binary& bin = result[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_RAW].asBinary();
            if (!bin.empty())
            {
                err_msg += ": " + std::string(reinterpret_cast<const char*>(bin.data()), bin.size());
            }
        }
        LL_WARNS("InRealm") << err_msg << LL_ENDL;
        args["MESSAGE"] = err_msg;
        LLNotificationsUtil::add("SystemMessageTip", args);
        return;
    }

    std::string tip = "InRealm height updated.";
    try
    {
        const LLSD::Binary& bin = result[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_RAW].asBinary();
        const std::string resp_str(reinterpret_cast<const char*>(bin.data()), bin.size());
        boost::json::value parsed = boost::json::parse(resp_str);
        if (parsed.is_object())
        {
            const std::string server_msg = json_get_string(parsed.as_object(), "message");
            if (!server_msg.empty())
            {
                tip = "InRealm: " + server_msg;
            }
        }
    }
    catch (const std::exception&)
    {
    }

    LL_INFOS("InRealm") << tip << LL_ENDL;
    args["MESSAGE"] = tip;
    LLNotificationsUtil::add("SystemMessageTip", args);

    // Immediately re-fetch region scenes so terrain & water jump to the new anchor_z
    onAgentParcelChanged();
}

} // namespace hybridworld::inrealm
