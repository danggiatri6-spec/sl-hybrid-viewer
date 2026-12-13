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
#include <deque>
#include <mutex>
#include <sstream>
#include <unordered_map>

namespace hybridworld::inrealm {

void setLiveOceanWaveHeight(float h);
void setLiveOceanWaveSpeed(float s);
void setLiveOceanFoamScale(float f);
void setLiveOceanShoreWidth(float w);
void setLiveOceanOpacity(float o);
void setLiveOceanReflectivity(float r);
void setLiveOceanEnvironment(
    const float zenith[3],
    const float horizon[3],
    const float sun_col[3],
    const float sun_dir[3]);
void applyLiveOceanPreset(const std::string& preset);

namespace {

struct LiveEnvState {
    float cloud_density = 0.72f;
    float star_density = 0.65f;
    float moon_phase = 0.50f;
    float sun_elev = 0.62f;      // -0.30 (night) .. 0.98 (noon)
    float sun_azim = 0.65f;
    int weather_mode = 0;        // 0=clear, 1=overcast, 2=rain, 3=snow, 4=storm
    float zenith_rgb[3] = {0.08f, 0.26f, 0.58f};
    float horizon_rgb[3] = {0.42f, 0.62f, 0.78f};
    float sun_rgb[3] = {1.0f, 0.95f, 0.86f};
};

LiveEnvState& liveEnvState()
{
    static LiveEnvState state;
    return state;
}

void computeSunDirFromAngles(float elev, float azim, float out_dir[3])
{
    const float clamped_e = std::clamp(elev, -0.35f, 0.99f);
    const float pitch = clamped_e * 1.48f;
    const float cp = std::cos(pitch);
    out_dir[0] = cp * std::cos(azim);
    out_dir[1] = cp * std::sin(azim);
    out_dir[2] = std::sin(pitch);
}

void syncEnvToOcean()
{
    const LiveEnvState& env = liveEnvState();
    float sdir[3];
    computeSunDirFromAngles(env.sun_elev, env.sun_azim, sdir);
    setLiveOceanEnvironment(env.zenith_rgb, env.horizon_rgb, env.sun_rgb, sdir);
}

void applyWorldFilter(const std::string& name)
{
    LiveEnvState& env = liveEnvState();
    if (name == "anime")
    {
        // web3duvm: Anime 清透 (Shinkai-inspired crisp cyan-blue sky & soft airy glow)
        env.sun_elev = 0.52f;
        env.star_density = 0.20f;
        env.cloud_density = 0.82f;
        env.zenith_rgb[0] = 0.06f; env.zenith_rgb[1] = 0.30f; env.zenith_rgb[2] = 0.72f;
        env.horizon_rgb[0] = 0.54f; env.horizon_rgb[1] = 0.76f; env.horizon_rgb[2] = 0.88f;
        env.sun_rgb[0] = 1.0f; env.sun_rgb[1] = 0.98f; env.sun_rgb[2] = 0.94f;
    }
    else if (name == "golden")
    {
        env.sun_elev = 0.14f;
        env.star_density = 0.45f;
        env.cloud_density = 0.80f;
        env.zenith_rgb[0] = 0.16f; env.zenith_rgb[1] = 0.24f; env.zenith_rgb[2] = 0.48f;
        env.horizon_rgb[0] = 0.82f; env.horizon_rgb[1] = 0.50f; env.horizon_rgb[2] = 0.30f;
        env.sun_rgb[0] = 1.0f; env.sun_rgb[1] = 0.68f; env.sun_rgb[2] = 0.38f;
    }
    else if (name == "cyberpunk")
    {
        // web3duvm: 赛博朋克 (neon teal/magenta duotone night sky)
        env.sun_elev = -0.22f;
        env.star_density = 0.80f;
        env.moon_phase = 0.55f;
        env.cloud_density = 0.95f;
        env.zenith_rgb[0] = 0.05f; env.zenith_rgb[1] = 0.06f; env.zenith_rgb[2] = 0.20f;
        env.horizon_rgb[0] = 0.42f; env.horizon_rgb[1] = 0.14f; env.horizon_rgb[2] = 0.46f;
        env.sun_rgb[0] = 0.18f; env.sun_rgb[1] = 0.88f; env.sun_rgb[2] = 0.95f;
    }
    else if (name == "dark")
    {
        // web3duvm: 暗黑奇幻 (gothic deep purple shadows & muted gold haze)
        env.sun_elev = -0.14f;
        env.star_density = 0.95f;
        env.moon_phase = 0.72f;
        env.cloud_density = 1.35f;
        env.zenith_rgb[0] = 0.04f; env.zenith_rgb[1] = 0.03f; env.zenith_rgb[2] = 0.09f;
        env.horizon_rgb[0] = 0.18f; env.horizon_rgb[1] = 0.14f; env.horizon_rgb[2] = 0.22f;
        env.sun_rgb[0] = 0.88f; env.sun_rgb[1] = 0.74f; env.sun_rgb[2] = 0.44f;
    }
    else if (name == "night")
    {
        env.sun_elev = -0.24f;
        env.star_density = 1.40f;
        env.moon_phase = 0.50f;
        env.cloud_density = 0.35f;
        env.zenith_rgb[0] = 0.02f; env.zenith_rgb[1] = 0.04f; env.zenith_rgb[2] = 0.12f;
        env.horizon_rgb[0] = 0.07f; env.horizon_rgb[1] = 0.12f; env.horizon_rgb[2] = 0.22f;
        env.sun_rgb[0] = 0.65f; env.sun_rgb[1] = 0.72f; env.sun_rgb[2] = 0.88f;
    }
    else if (name == "dream")
    {
        // web3duvm: 梦核 (pastel violet-pink dreamcore haze)
        env.sun_elev = 0.28f;
        env.star_density = 0.85f;
        env.moon_phase = 0.35f;
        env.cloud_density = 0.88f;
        env.zenith_rgb[0] = 0.24f; env.zenith_rgb[1] = 0.18f; env.zenith_rgb[2] = 0.52f;
        env.horizon_rgb[0] = 0.78f; env.horizon_rgb[1] = 0.52f; env.horizon_rgb[2] = 0.68f;
        env.sun_rgb[0] = 1.0f; env.sun_rgb[1] = 0.80f; env.sun_rgb[2] = 0.90f;
    }
    else if (name == "storm")
    {
        env.sun_elev = 0.30f;
        env.star_density = 0.0f;
        env.cloud_density = 2.15f;
        env.zenith_rgb[0] = 0.08f; env.zenith_rgb[1] = 0.12f; env.zenith_rgb[2] = 0.20f;
        env.horizon_rgb[0] = 0.22f; env.horizon_rgb[1] = 0.28f; env.horizon_rgb[2] = 0.36f;
        env.sun_rgb[0] = 0.70f; env.sun_rgb[1] = 0.74f; env.sun_rgb[2] = 0.82f;
    }
    else
    {
        // day (原画)
        env.sun_elev = 0.62f;
        env.star_density = 0.35f;
        env.cloud_density = 0.72f;
        env.zenith_rgb[0] = 0.08f; env.zenith_rgb[1] = 0.26f; env.zenith_rgb[2] = 0.58f;
        env.horizon_rgb[0] = 0.42f; env.horizon_rgb[1] = 0.62f; env.horizon_rgb[2] = 0.78f;
        env.sun_rgb[0] = 1.0f; env.sun_rgb[1] = 0.95f; env.sun_rgb[2] = 0.86f;
    }
    syncEnvToOcean();
}

void applyWeatherMode(const std::string& name)
{
    LiveEnvState& env = liveEnvState();
    if (name == "overcast")
    {
        env.weather_mode = 1;
        env.cloud_density = 1.45f;
        env.horizon_rgb[0] = 0.46f; env.horizon_rgb[1] = 0.50f; env.horizon_rgb[2] = 0.56f;
        env.zenith_rgb[0]  = 0.26f; env.zenith_rgb[1]  = 0.30f; env.zenith_rgb[2]  = 0.36f;
    }
    else if (name == "rain")
    {
        env.weather_mode = 2;
        env.cloud_density = 1.75f;
        env.horizon_rgb[0] = 0.32f; env.horizon_rgb[1] = 0.38f; env.horizon_rgb[2] = 0.46f;
        env.zenith_rgb[0]  = 0.14f; env.zenith_rgb[1]  = 0.18f; env.zenith_rgb[2]  = 0.26f;
    }
    else if (name == "snow")
    {
        env.weather_mode = 3;
        env.cloud_density = 1.35f;
        env.horizon_rgb[0] = 0.68f; env.horizon_rgb[1] = 0.72f; env.horizon_rgb[2] = 0.78f;
        env.zenith_rgb[0]  = 0.40f; env.zenith_rgb[1]  = 0.48f; env.zenith_rgb[2]  = 0.58f;
    }
    else if (name == "storm")
    {
        env.weather_mode = 4;
        env.cloud_density = 2.25f;
        env.horizon_rgb[0] = 0.20f; env.horizon_rgb[1] = 0.24f; env.horizon_rgb[2] = 0.32f;
        env.zenith_rgb[0]  = 0.06f; env.zenith_rgb[1]  = 0.09f; env.zenith_rgb[2]  = 0.16f;
    }
    else
    {
        env.weather_mode = 0;
        env.cloud_density = 0.72f;
        env.zenith_rgb[0] = 0.08f; env.zenith_rgb[1] = 0.26f; env.zenith_rgb[2] = 0.58f;
        env.horizon_rgb[0] = 0.42f; env.horizon_rgb[1] = 0.62f; env.horizon_rgb[2] = 0.78f;
    }
    syncEnvToOcean();
}

std::mutex& pendingTipsMutex()
{
    static std::mutex mtx;
    return mtx;
}

std::deque<std::string>& pendingTipsQueue()
{
    static std::deque<std::string> q;
    return q;
}

void showSystemTipSafe(const std::string& message)
{
    if (message.empty())
    {
        return;
    }
    if (LLCoros::on_main_coro())
    {
        LLSD args;
        args["MESSAGE"] = message;
        LLNotificationsUtil::add("SystemMessageTip", args);
        return;
    }
    std::lock_guard<std::mutex> lock(pendingTipsMutex());
    if (pendingTipsQueue().size() < 16)
    {
        pendingTipsQueue().push_back(message);
    }
}

void flushPendingSystemTips()
{
    if (!LLCoros::on_main_coro())
    {
        return;
    }
    std::deque<std::string> local;
    {
        std::lock_guard<std::mutex> lock(pendingTipsMutex());
        local.swap(pendingTipsQueue());
    }
    for (const std::string& msg : local)
    {
        LLSD args;
        args["MESSAGE"] = msg;
        LLNotificationsUtil::add("SystemMessageTip", args);
    }
}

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
    // Hide SL's native water in InRealmParcelMode; InRealm renders its own
    // unified sky dome + expansive tropical ocean together.
    return controller_.mode() != ViewerRenderMode::InRealmParcelMode;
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

namespace {

const char* kSkyDomeVertexShader = R"GLSL(
#version 150 core

in vec3 a_dir;

uniform mat4 u_modelview;
uniform mat4 u_projection;
uniform vec3 u_camera_pos;
uniform float u_radius;

out vec3 v_dir;

void main()
{
    v_dir = a_dir;
    vec3 world_pos = u_camera_pos + a_dir * u_radius;
    gl_Position = u_projection * u_modelview * vec4(world_pos, 1.0);
}
)GLSL";

const char* kSkyDomeFragmentShader = R"GLSL(
#version 150 core

in vec3 v_dir;

uniform float u_time;
uniform vec3 u_sun_dir;
uniform vec3 u_moon_dir;
uniform vec3 u_sun_color;
uniform vec3 u_zenith_color;
uniform vec3 u_horizon_color;
uniform float u_cloud_density;
uniform float u_star_density;
uniform float u_moon_phase;

out vec4 frag_color;

float hash21(vec2 p)
{
    p = fract(p * vec2(127.1, 311.7));
    p += dot(p, p + 34.5);
    return fract(p.x * p.y);
}

vec3 hash33(vec3 p3)
{
    p3 = fract(p3 * vec3(0.1031, 0.1030, 0.0973));
    p3 += dot(p3, p3.yxz + 33.33);
    return fract((p3.xxy + p3.yxx) * p3.zyx);
}

float valueNoise(vec2 p)
{
    vec2 i = floor(p);
    vec2 f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    float a = hash21(i);
    float b = hash21(i + vec2(1.0, 0.0));
    float c = hash21(i + vec2(0.0, 1.0));
    float d = hash21(i + vec2(1.0, 1.0));
    return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}

float fbm(vec2 p)
{
    float v = 0.0;
    float a = 0.5;
    mat2 rot = mat2(0.8, 0.6, -0.6, 0.8);
    for (int i = 0; i < 4; i++)
    {
        v += a * valueNoise(p);
        p = rot * p * 2.02 + vec2(11.3, 5.7);
        a *= 0.5;
    }
    return v;
}

vec3 starLayer(vec3 dir, float scale, float threshold, float timeSec)
{
    vec3 grid = dir * scale;
    vec3 cell = floor(grid);
    vec3 f = fract(grid) - 0.5;
    vec3 rnd = hash33(cell);
    if (rnd.x < threshold) return vec3(0.0);

    vec3 offset = (rnd - 0.5) * 0.55;
    float d = length(f - offset);
    float radius = mix(0.055, 0.145, rnd.y);
    float core = smoothstep(radius, radius * 0.12, d);
    float twinkle = 0.68 + 0.32 * sin(timeSec * (1.8 + rnd.z * 3.4) + rnd.x * 42.0);
    vec3 tint = mix(vec3(0.76, 0.88, 1.0), vec3(1.0, 0.92, 0.78), rnd.y);
    return tint * core * twinkle * mix(0.55, 1.45, rnd.z);
}

void main()
{
    // Z-up for Second Life
    vec3 dir = normalize(v_dir);
    vec3 sun_dir = normalize(u_sun_dir);
    vec3 moon_dir = normalize(u_moon_dir);

    // 1. Rayleigh zenith-to-horizon atmospheric gradient (from web3duvm SkyAtmosphere.tsx)
    float sky_t = pow(clamp(dir.z, 0.0, 1.0), 0.58);
    vec3 sky = mix(u_horizon_color, u_zenith_color, sky_t);

    // Subtle Milky Way + Twinkling 3D Starfield (brightens automatically at dusk/night)
    if (dir.z > 0.01 && u_star_density > 0.01)
    {
        float horizon_fade = smoothstep(0.01, 0.22, dir.z);
        float sky_darkness = clamp(1.15 - dot(u_zenith_color, vec3(0.3, 0.59, 0.11)) * 2.4, 0.0, 1.0);
        float star_vis = u_star_density * horizon_fade * sky_darkness;
        if (star_vis > 0.01)
        {
            float band = exp(-pow((dir.x * 0.65 - dir.y * 0.55 + dir.z * 0.45) * 3.2, 2.0));
            float band_noise = fbm(dir.xy * 4.5 + dir.zz * 2.2);
            sky += vec3(0.10, 0.15, 0.25) * band * band_noise * star_vis * 0.75;

            float thresh1 = mix(0.992, 0.915, clamp(u_star_density, 0.0, 1.0));
            float thresh2 = mix(0.996, 0.935, clamp(u_star_density, 0.0, 1.0));
            vec3 stars = starLayer(dir, 135.0, thresh1, u_time) * 1.15;
            stars += starLayer(dir, 260.0, thresh2, u_time * 1.15) * 0.75;
            sky += stars * star_vis;
        }
    }

    // Warm horizon scattering band toward the sun
    float sun_amt = max(dot(dir, sun_dir), 0.0);
    float sun_above = smoothstep(-0.10, 0.06, sun_dir.z);
    float horizon_band = pow(1.0 - clamp(abs(dir.z), 0.0, 1.0), 4.0);
    sky += u_sun_color * horizon_band * (0.05 + 0.16 * pow(sun_amt, 3.0)) * smoothstep(-0.20, 0.05, sun_dir.z);

    // 2. Mutually exclusive Sun (day) vs Moon (night) — never both visible together!
    float sun_is_day = smoothstep(-0.04, 0.06, sun_dir.z);
    if (sun_dir.z > -0.04)
    {
        float halo = pow(sun_amt, 18.0) * 0.26 + pow(sun_amt, 160.0) * 0.40;
        float disc = smoothstep(0.9985, 0.9994, sun_amt) * 0.85;
        sky += u_sun_color * (halo + disc) * sun_is_day * smoothstep(-0.04, 0.08, dir.z);
    }

    // 3. Procedural Lunar Disc (ONLY shown at dusk/night when sun is below horizon) with subtle, soft craters
    if (sun_dir.z <= 0.02)
    {
        float moon_night_mix = 1.0 - smoothstep(-0.04, 0.02, sun_dir.z);
        float moon_above = smoothstep(-0.08, 0.04, moon_dir.z) * moon_night_mix;
        float moon_cos = dot(dir, moon_dir);
        float moon_amt = max(moon_cos, 0.0);
        float moon_ang_radius = 0.042;
        float moon_sin_radius = sin(moon_ang_radius);
        float phase_brightness = 0.25 + 0.75 * sin(clamp(u_moon_phase, 0.0, 1.0) * 3.14159265);
        sky += vec3(0.74, 0.84, 0.98) * pow(moon_amt, 36.0) * 0.22 * phase_brightness * moon_above * smoothstep(-0.02, 0.08, dir.z);
        if (moon_cos > cos(moon_ang_radius + 0.01) && dir.z > -0.02 && moon_above > 0.01)
        {
            vec3 world_up = abs(moon_dir.z) > 0.96 ? vec3(0.0, 1.0, 0.0) : vec3(0.0, 0.0, 1.0);
            vec3 m_right = normalize(cross(world_up, moon_dir));
            vec3 m_up = normalize(cross(moon_dir, m_right));
            vec2 local_uv = vec2(dot(dir, m_right), dot(dir, m_up)) / max(moon_sin_radius, 0.001);
            float r2 = dot(local_uv, local_uv);
            if (r2 <= 1.0)
            {
                float nz = sqrt(max(0.0, 1.0 - r2));
                vec3 sphere_n = normalize(vec3(local_uv.x, local_uv.y, nz));
                // Subtle, gentle lunar surface shading (much softer craters)
                float maria = fbm(local_uv * 2.4 + vec2(3.1, 7.4));
                float craters = valueNoise(local_uv * 6.5 - vec2(1.7, 2.3));
                vec3 lunar_albedo = mix(vec3(0.75, 0.77, 0.81), vec3(0.90, 0.91, 0.93), smoothstep(0.30, 0.78, maria) * 0.72 + craters * 0.28);

                float phase_angle = (u_moon_phase - 0.5) * 6.2831853;
                vec3 phase_light_dir = normalize(vec3(sin(phase_angle), 0.14, cos(phase_angle)));
                float lit = smoothstep(-0.08, 0.16, dot(sphere_n, phase_light_dir));
                float edge_aa = smoothstep(1.0, 0.86, sqrt(r2));
                vec3 moon_final = mix(sky + lunar_albedo * 0.025, sky * 0.16 + lunar_albedo * 0.92, lit);
                sky = mix(sky, moon_final, edge_aa * moon_above * smoothstep(-0.02, 0.05, dir.z));
            }
        }
    }

    // 4. Drifting multi-layer FBM clouds with heavy storm cloud transition
    if (dir.z > 0.02 && u_cloud_density > 0.01)
    {
        vec2 cloud_uv = dir.xy / (dir.z + 0.18) * 1.35 + vec2(u_time * 0.014, u_time * 0.006);
        float c = fbm(cloud_uv);
        float c_detail = fbm(cloud_uv * 2.3 - vec2(u_time * 0.007, 0.0));
        float c_billow = fbm(cloud_uv * 1.55 + vec2(u_time * 0.019, -u_time * 0.011));
        float thickness = clamp(u_cloud_density, 0.0, 2.5);
        float storm_factor = smoothstep(1.15, 2.45, thickness);
        float threshold_low = mix(0.50, 0.04, clamp(thickness * 0.48, 0.0, 1.0));
        float cloud_field = mix(c * 0.74 + c_detail * 0.26, c * 0.50 + c_detail * 0.22 + c_billow * 0.28, storm_factor);
        float cloud_mask = clamp(
            smoothstep(threshold_low, mix(0.78, 0.58, storm_factor), cloud_field) * smoothstep(0.02, 0.18, dir.z) * thickness,
            0.0, 1.0
        );

        vec3 cloud_bright = mix(mix(vec3(0.82, 0.85, 0.88), u_horizon_color * 1.15, 0.25), u_sun_color * 0.92, pow(sun_amt, 4.0) * 0.55);
        vec3 cloud_shade  = mix(u_horizon_color * 0.72, u_zenith_color * 0.85, 0.45);
        cloud_bright = mix(cloud_bright, vec3(0.24, 0.27, 0.34), storm_factor);
        cloud_shade  = mix(cloud_shade,  vec3(0.06, 0.08, 0.12), storm_factor);
        float billow = mix(smoothstep(0.42, 0.76, c), smoothstep(0.26, 0.72, c * 0.55 + c_billow * 0.45), storm_factor);
        vec3 cloud_col = mix(cloud_shade, cloud_bright, billow);
        float sky_dim = mix(1.0, 0.48, storm_factor * smoothstep(0.02, 0.25, dir.z));
        sky = mix(sky * sky_dim, cloud_col, cloud_mask * mix(0.82, 0.96, storm_factor));
    }

    // 5. Soft below-horizon mist matching ocean horizon fog for seamless reflections
    if (dir.z < 0.0)
    {
        sky = mix(u_horizon_color, u_horizon_color * 0.55, clamp(-dir.z * 3.2, 0.0, 1.0));
    }

    sky = clamp(sky, vec3(0.0), vec3(0.88));
    frag_color = vec4(sky, 1.0);
}
)GLSL";

struct SkyDomeGlState {
    GLuint program = 0;
    GLuint vao = 0;
    GLuint vbo = 0;
    GLuint ebo = 0;
    GLsizei index_count = 0;
    bool attempted_init = false;

    GLint u_modelview = -1;
    GLint u_projection = -1;
    GLint u_camera_pos = -1;
    GLint u_radius = -1;
    GLint u_time = -1;
    GLint u_sun_dir = -1;
    GLint u_moon_dir = -1;
    GLint u_sun_color = -1;
    GLint u_zenith_color = -1;
    GLint u_horizon_color = -1;
    GLint u_cloud_density = -1;
    GLint u_star_density = -1;
    GLint u_moon_phase = -1;
};

SkyDomeGlState& skyDomeGl()
{
    static SkyDomeGlState state;
    return state;
}

GLuint compileSkyShader(GLenum type, const char* src, const char* label)
{
    GLuint shader = glCreateShader(type);
    glShaderSource(shader, 1, &src, nullptr);
    glCompileShader(shader);
    GLint ok = GL_FALSE;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok)
    {
        char log[1024] = {};
        glGetShaderInfoLog(shader, sizeof(log) - 1, nullptr, log);
        LL_WARNS("InRealm") << "Sky shader compile failed (" << label << "): " << log << LL_ENDL;
        glDeleteShader(shader);
        return 0;
    }
    return shader;
}

bool ensureSkyDomeProgram()
{
    SkyDomeGlState& st = skyDomeGl();
    if (st.program != 0)
    {
        return true;
    }
    if (st.attempted_init)
    {
        return false;
    }
    st.attempted_init = true;

    GLuint vs = compileSkyShader(GL_VERTEX_SHADER, kSkyDomeVertexShader, "VS");
    GLuint fs = compileSkyShader(GL_FRAGMENT_SHADER, kSkyDomeFragmentShader, "FS");
    if (!vs || !fs)
    {
        if (vs) glDeleteShader(vs);
        if (fs) glDeleteShader(fs);
        return false;
    }

    GLuint prog = glCreateProgram();
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glBindAttribLocation(prog, 0, "a_dir");
    glLinkProgram(prog);
    glDeleteShader(vs);
    glDeleteShader(fs);

    GLint linked = GL_FALSE;
    glGetProgramiv(prog, GL_LINK_STATUS, &linked);
    if (!linked)
    {
        char log[1024] = {};
        glGetProgramInfoLog(prog, sizeof(log) - 1, nullptr, log);
        LL_WARNS("InRealm") << "Sky shader link failed: " << log << LL_ENDL;
        glDeleteProgram(prog);
        return false;
    }

    st.program = prog;
    st.u_modelview     = glGetUniformLocation(prog, "u_modelview");
    st.u_projection    = glGetUniformLocation(prog, "u_projection");
    st.u_camera_pos    = glGetUniformLocation(prog, "u_camera_pos");
    st.u_radius        = glGetUniformLocation(prog, "u_radius");
    st.u_time          = glGetUniformLocation(prog, "u_time");
    st.u_sun_dir       = glGetUniformLocation(prog, "u_sun_dir");
    st.u_moon_dir      = glGetUniformLocation(prog, "u_moon_dir");
    st.u_sun_color     = glGetUniformLocation(prog, "u_sun_color");
    st.u_zenith_color  = glGetUniformLocation(prog, "u_zenith_color");
    st.u_horizon_color = glGetUniformLocation(prog, "u_horizon_color");
    st.u_cloud_density = glGetUniformLocation(prog, "u_cloud_density");
    st.u_star_density  = glGetUniformLocation(prog, "u_star_density");
    st.u_moon_phase    = glGetUniformLocation(prog, "u_moon_phase");

    constexpr int kSlices = 48;
    constexpr int kStacks = 24;
    constexpr float kPi = 3.14159265f;

    std::vector<float> verts;
    verts.reserve((kStacks + 1) * (kSlices + 1) * 3);
    for (int st_i = 0; st_i <= kStacks; ++st_i)
    {
        const float phi = -0.35f + (static_cast<float>(st_i) / static_cast<float>(kStacks)) * (kPi * 0.5f + 0.35f);
        const float cp = std::cos(phi);
        const float sp = std::sin(phi);
        for (int sl = 0; sl <= kSlices; ++sl)
        {
            const float th = (static_cast<float>(sl) / static_cast<float>(kSlices)) * 2.0f * kPi;
            verts.push_back(cp * std::cos(th));
            verts.push_back(cp * std::sin(th));
            verts.push_back(sp);
        }
    }

    std::vector<GLuint> indices;
    indices.reserve(kStacks * kSlices * 6);
    const int stride = kSlices + 1;
    for (int st_i = 0; st_i < kStacks; ++st_i)
    {
        for (int sl = 0; sl < kSlices; ++sl)
        {
            const GLuint i0 = static_cast<GLuint>(st_i * stride + sl);
            const GLuint i1 = i0 + 1;
            const GLuint i2 = static_cast<GLuint>((st_i + 1) * stride + sl);
            const GLuint i3 = i2 + 1;
            indices.push_back(i0);
            indices.push_back(i1);
            indices.push_back(i2);
            indices.push_back(i1);
            indices.push_back(i3);
            indices.push_back(i2);
        }
    }
    st.index_count = static_cast<GLsizei>(indices.size());

    GLint prev_vao = 0;
    GLint prev_array_buf = 0;
    GLint prev_elem_buf = 0;
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prev_vao);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prev_array_buf);
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &prev_elem_buf);

    glGenVertexArrays(1, &st.vao);
    glBindVertexArray(st.vao);

    glGenBuffers(1, &st.vbo);
    glBindBuffer(GL_ARRAY_BUFFER, st.vbo);
    glBufferData(GL_ARRAY_BUFFER, verts.size() * sizeof(float), verts.data(), GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 3 * sizeof(float), nullptr);

    glGenBuffers(1, &st.ebo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, st.ebo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, indices.size() * sizeof(GLuint), indices.data(), GL_STATIC_DRAW);

    // Restore SL's global Core-Profile VAO and buffer bindings!
    glBindVertexArray(static_cast<GLuint>(prev_vao));
    glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(prev_array_buf));
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLuint>(prev_elem_buf));
    LL_INFOS("InRealm") << "Compiled custom InRealm Rayleigh sky dome GLSL shader successfully." << LL_ENDL;
    return true;
}

} // namespace

void InRealmSlHostBridge::renderSkyPass(double elapsed_seconds, const LLVector3& camera_pos_agent)
{
    if (controller_.mode() != ViewerRenderMode::InRealmParcelMode)
    {
        return;
    }

    if (!ensureSkyDomeProgram())
    {
        return;
    }

    LLVector3 sun_dir(0.45f, 0.35f, 0.82f);
    LLColor4 sun_diffuse(1.0f, 0.94f, 0.84f, 1.0f);
    if (LLSettingsSky::ptr_t sky = LLEnvironment::instance().getCurrentSky())
    {
        sun_dir = sky->getSunDirection();
        sun_diffuse = LLColor4(sky->getSunDiffuse(), 1.0f);
    }
    if (sun_dir.magVecSquared() > 1e-6f)
    {
        sun_dir.normVec();
    }
    else
    {
        sun_dir.setVec(0.45f, 0.35f, 0.82f);
        sun_dir.normVec();
    }

    SkyDomeGlState& st = skyDomeGl();
    LLGLState blend_state(GL_BLEND, GL_FALSE);
    LLGLState cull_state(GL_CULL_FACE, GL_FALSE);
    LLGLDepthTest depth_test(GL_TRUE, GL_FALSE, GL_LEQUAL);
    // Keep alpha/glow buffer untouched in SL HDR pipeline!
    gGL.setColorMask(true, false);

    gGL.flush();
    GLint prev_prog = 0;
    GLint prev_vao = 0;
    GLint prev_array_buf = 0;
    GLint prev_elem_buf = 0;
    glGetIntegerv(GL_CURRENT_PROGRAM, &prev_prog);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prev_vao);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prev_array_buf);
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &prev_elem_buf);

    const LiveEnvState& env = liveEnvState();
    float sdir[3];
    computeSunDirFromAngles(env.sun_elev, env.sun_azim, sdir);
    // Moon rides opposite the sun across the sky dome (slightly offset for pleasant visibility)
    float mdir[3] = {-sdir[0] * 0.85f, -sdir[1] * 0.85f, std::max(0.18f, -sdir[2] * 0.85f + 0.35f)};
    const float mlen = std::sqrt(mdir[0] * mdir[0] + mdir[1] * mdir[1] + mdir[2] * mdir[2]);
    if (mlen > 1e-4f) { mdir[0] /= mlen; mdir[1] /= mlen; mdir[2] /= mlen; }

    glUseProgram(st.program);
    glBindVertexArray(st.vao);
    glUniformMatrix4fv(st.u_modelview, 1, GL_FALSE, gGLModelView);
    glUniformMatrix4fv(st.u_projection, 1, GL_FALSE, gGLProjection);
    glUniform3f(st.u_camera_pos, camera_pos_agent.mV[VX], camera_pos_agent.mV[VY], camera_pos_agent.mV[VZ]);
    glUniform1f(st.u_radius, 480.0f);
    glUniform1f(st.u_time, static_cast<float>(elapsed_seconds));
    glUniform3f(st.u_sun_dir, sdir[0], sdir[1], sdir[2]);
    glUniform3f(st.u_moon_dir, mdir[0], mdir[1], mdir[2]);
    glUniform3f(st.u_sun_color, env.sun_rgb[0], env.sun_rgb[1], env.sun_rgb[2]);
    glUniform3f(st.u_zenith_color, env.zenith_rgb[0], env.zenith_rgb[1], env.zenith_rgb[2]);
    glUniform3f(st.u_horizon_color, env.horizon_rgb[0], env.horizon_rgb[1], env.horizon_rgb[2]);
    glUniform1f(st.u_cloud_density, env.cloud_density);
    glUniform1f(st.u_star_density, env.star_density);
    glUniform1f(st.u_moon_phase, env.moon_phase);

    glDrawElements(GL_TRIANGLES, st.index_count, GL_UNSIGNED_INT, nullptr);

    glBindVertexArray(static_cast<GLuint>(prev_vao));
    glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(prev_array_buf));
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLuint>(prev_elem_buf));
    glUseProgram(static_cast<GLuint>(prev_prog));
}

void InRealmSlHostBridge::syncNativeOceanHeight()
{
    // Disabled while InRealm renders its own unified sky dome and expansive ocean.
}

void renderWeatherParticles(double elapsed_seconds, const LLVector3& camera_pos_agent)
{
    const int mode = liveEnvState().weather_mode;
    if (mode < 2 || !gUIProgram.mProgramObject)
    {
        return;
    }

    const bool is_snow = (mode == 3);
    const bool is_storm = (mode == 4);
    const int count = is_storm ? 320 : (is_snow ? 200 : 240);
    const float t = static_cast<float>(elapsed_seconds);
    const float area = 36.0f;
    const float height = 18.0f;
    const float fall_speed = is_snow ? 1.8f : (is_storm ? 16.0f : 12.0f);
    const float streak_len = is_snow ? 0.14f : (is_storm ? 0.95f : 0.65f);
    const float slant_x = is_storm ? -0.35f : (is_snow ? 0.08f : -0.06f);
    const LLColor4U col = is_snow
        ? LLColor4U(LLColor4(0.92f, 0.95f, 1.0f, 0.72f))
        : LLColor4U(LLColor4(0.72f, 0.88f, 0.92f, is_storm ? 0.42f : 0.34f));

    LLGLState blend_state(GL_BLEND, GL_TRUE);
    gGL.setSceneBlendType(LLRender::BT_ALPHA);
    LLGLDepthTest depth_test(GL_TRUE, GL_FALSE, GL_LEQUAL);
    gGL.setColorMask(true, false);

    gGL.matrixMode(LLRender::MM_MODELVIEW);
    gGL.pushMatrix();
    gGL.loadMatrix(gGLModelView);

    gUIProgram.bind();
    if (LLViewerFetchedTexture::sWhiteImagep.notNull())
    {
        gGL.getTexUnit(0)->bind(LLViewerFetchedTexture::sWhiteImagep, true);
    }

    gGL.begin(LLRender::LINES);
    for (int i = 0; i < count; ++i)
    {
        const float seed1 = std::sin(static_cast<float>(i) * 12.9898f) * 43758.5453f;
        const float seed2 = std::sin(static_cast<float>(i) * 78.233f) * 24634.6345f;
        const float seed3 = std::sin(static_cast<float>(i) * 39.425f) * 19371.1234f;
        const float fx = (seed1 - std::floor(seed1)) - 0.5f;
        const float fy = (seed2 - std::floor(seed2)) - 0.5f;
        const float fz = (seed3 - std::floor(seed3));

        const float drift = is_snow ? std::sin(t * 0.9f + static_cast<float>(i)) * 0.6f : 0.0f;
        const float x = camera_pos_agent.mV[VX] + fx * area + drift;
        const float y = camera_pos_agent.mV[VY] + fy * area;
        const float z_norm = std::fmod(fz - t * (fall_speed / height), 1.0f);
        const float z_wrap = (z_norm < 0.0f) ? (z_norm + 1.0f) : z_norm;
        const float z = camera_pos_agent.mV[VZ] + (z_wrap - 0.35f) * height;

        gGL.color4ubv(col.mV);
        gGL.texCoord2f(0.5f, 0.5f);
        gGL.vertex3f(x, y, z);
        gGL.color4ubv(col.mV);
        gGL.texCoord2f(0.5f, 0.5f);
        gGL.vertex3f(x + slant_x, y, z - streak_len);
    }
    gGL.end();

    gGL.flush();
    gUIProgram.unbind();
    gGL.popMatrix();
}

void InRealmSlHostBridge::renderWorldPass(double elapsed_seconds, const LLVector3& camera_pos_agent)
{
    flushPendingSystemTips();
    if (controller_.mode() != ViewerRenderMode::InRealmParcelMode)
    {
        return;
    }
    renderSkyPass(elapsed_seconds, camera_pos_agent);
    std::array<float, 3> cam{camera_pos_agent.mV[VX], camera_pos_agent.mV[VY], camera_pos_agent.mV[VZ]};
    controller_.renderFrame(elapsed_seconds, cam);
    renderWeatherParticles(elapsed_seconds, camera_pos_agent);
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
        showSystemTipSafe(state.status_message);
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

    // Local live water/sky/filter tuning commands (SILENT instant effect — no toast spam!)
    {
        std::istringstream iss(command_payload);
        std::string verb;
        iss >> verb;
        std::string lower_verb = verb;
        LLStringUtil::toLower(lower_verb);

        float val = 0.0f;
        if (lower_verb == "wave" || verb == "波浪")
        {
            if (iss >> val) setLiveOceanWaveHeight(std::clamp(val, 0.0f, 2.0f));
            return true;
        }
        if (lower_verb == "speed" || verb == "波速")
        {
            if (iss >> val) setLiveOceanWaveSpeed(std::clamp(val, 0.0f, 4.0f));
            return true;
        }
        if (lower_verb == "foam" || verb == "泡沫")
        {
            if (iss >> val) setLiveOceanFoamScale(std::clamp(val, 0.0f, 3.0f));
            return true;
        }
        if (lower_verb == "shore" || verb == "岸边泡沫")
        {
            if (iss >> val) setLiveOceanShoreWidth(std::clamp(val, 0.0f, 3.0f));
            return true;
        }
        if (lower_verb == "opacity" || verb == "透明度")
        {
            if (iss >> val) setLiveOceanOpacity(std::clamp(val, 0.15f, 1.0f));
            return true;
        }
        if (lower_verb == "reflect" || verb == "反光度")
        {
            if (iss >> val) setLiveOceanReflectivity(std::clamp(val, 0.0f, 1.5f));
            return true;
        }
        if (lower_verb == "cloud" || verb == "云")
        {
            if (iss >> val) liveEnvState().cloud_density = std::clamp(val, 0.0f, 2.5f);
            return true;
        }
        if (lower_verb == "sun" || verb == "太阳")
        {
            if (iss >> val)
            {
                liveEnvState().sun_elev = std::clamp(val, -0.30f, 0.98f);
                syncEnvToOcean();
            }
            return true;
        }
        if (lower_verb == "moon" || verb == "月亮")
        {
            if (iss >> val) liveEnvState().moon_phase = std::clamp(val, 0.0f, 1.0f);
            return true;
        }
        if (lower_verb == "stars" || verb == "星星")
        {
            if (iss >> val) liveEnvState().star_density = std::clamp(val, 0.0f, 2.0f);
            return true;
        }
        if (lower_verb == "weather" || verb == "天气")
        {
            std::string name;
            if (iss >> name)
            {
                LLStringUtil::toLower(name);
                applyWeatherMode(name);
            }
            return true;
        }
        if (lower_verb == "filter" || verb == "滤镜")
        {
            std::string name;
            if (iss >> name)
            {
                LLStringUtil::toLower(name);
                applyWorldFilter(name);
            }
            return true;
        }
        if (lower_verb == "preset" || verb == "预设")
        {
            std::string name;
            if (iss >> name)
            {
                LLStringUtil::toLower(name);
                applyLiveOceanPreset(name);
                if (name == "storm")
                {
                    applyWorldFilter("storm");
                }
                else if (name == "lake")
                {
                    applyWorldFilter("day");
                    liveEnvState().cloud_density = 0.45f;
                }
                else if (name == "river")
                {
                    applyWorldFilter("day");
                    liveEnvState().cloud_density = 0.65f;
                }
                else
                {
                    applyWorldFilter("day");
                }
            }
            return true;
        }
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
        showSystemTipSafe(err_msg);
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
    showSystemTipSafe(tip);

    // Immediately re-fetch region scenes so terrain & water jump to the new anchor_z
    onAgentParcelChanged();
}

} // namespace hybridworld::inrealm
