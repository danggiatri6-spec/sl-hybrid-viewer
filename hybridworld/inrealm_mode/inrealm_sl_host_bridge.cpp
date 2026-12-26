/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

#include "../../indra/newview/llviewerprecompiledheaders.h"
#include "inrealm_sl_host_bridge.h"
#include "inrealm_asset_limits_policy.h"
#include "inrealm_visibility_policy.h"

#include "../../indra/newview/llagent.h"
#include "llavatarnamecache.h"
#include "llstring.h"
#include "llaudioengine.h"
#include "llcorehttputil.h"
#include "llcoros.h"
#include "../../indra/newview/llenvironment.h"
#include "lldir.h"
#include "llgl.h"
#include "llglslshader.h"
#include "llnotificationsutil.h"
#include "llparcel.h"
#include "llrender.h"
#include "../../indra/newview/llsurface.h"
#include "lluri.h"
#include "../../indra/newview/llviewercontrol.h"
#include "../../indra/newview/llviewerwindow.h"
#include "../companion/inrealm_companion_bridge.h"
#include "../companion/inrealm_local_transport.h"
#include "../companion/inrealm_companion_control_policy.h"
#include "../companion/inrealm_sidecar_host.h"
#include "../companion/inrealm_clean_feed_runtime.h"
#include <chrono>
#include <cstdlib>
#include <cstdint>
#include <fstream>
#include <filesystem>
#include "../../indra/newview/llviewerobject.h"
#include "../../indra/newview/llviewerparcelmgr.h"
#include "../../indra/newview/llviewerregion.h"
#include "../../indra/newview/llviewertexture.h"
#include "../../indra/newview/llvoavatar.h"
#include "../../indra/newview/llvoavatarself.h"
#include "../../indra/newview/llworld.h"

#include <boost/json.hpp>
#include <deque>
#include <memory>
#include <mutex>
#include <sstream>
#include <unordered_map>
#include <ctime>
#include <iomanip>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>

#include "inrealm_scene_pack_policy.h"
#include "../../indra/newview/llinrealmcreatorgate.h"

namespace hybridworld::inrealm {

void setLiveOceanWaveHeight(float h);
void setLiveOceanWaveSpeed(float s);
void setLiveOceanFoamScale(float f);
void setLiveOceanShoreWidth(float w);
void setLiveOceanOpacity(float o);
void setLiveOceanReflectivity(float r);
void setLiveOceanWaterHue(float h);
void setLiveOceanSkySync(float s);
void setLiveOceanGlassSea(float g);
float getLiveOceanGlassSea();
void setLiveOceanSeabedEnabled(float e);
float getLiveOceanSeabedEnabled();
void getLiveOceanColorTuning(float& out_hue, float& out_sky_sync);
void getLiveOceanTuningSnapshot(
    float& out_wave_h,
    float& out_wave_s,
    float& out_foam,
    float& out_shore,
    float& out_opacity,
    float& out_reflect);
void setLiveOceanEnvironment(
    const float zenith[3],
    const float horizon[3],
    const float sun_col[3],
    const float sun_dir[3]);
void applyLiveOceanPreset(const std::string& preset);
void setInRealmGroundBiome(int biome_mode);

namespace {

bool getCurrentViewerRegionContext(std::string& region_name, std::string& region_corner)
{
    region_name.clear();
    region_corner.clear();
    if (LLViewerRegion* active_region = gAgent.getRegion())
    {
        region_name = active_region->getName();
        const LLVector3d origin_global = active_region->getOriginGlobal();
        std::ostringstream corner_ss;
        corner_ss << "<" << origin_global.mdV[VX] << ", " << origin_global.mdV[VY] << ", 0>";
        region_corner = corner_ss.str();
    }
    return !region_name.empty() && !region_corner.empty();
}

struct FloorLayerInfo {
    float anchor_z_region = 0.0f;
    float layer_radius_z = 30.0f;
    // Per-layer vertical range (region-local Z). Derived from this layer's own
    // content (terrain height range + skirt, water level, GLB model bounds), an
    // explicit server hint (min_z / max_z), or the layer_radius_z fallback.
    // There is deliberately no shared anchor-relative band across layers.
    bool has_z_bounds = false;
    float min_z_region = 0.0f;
    float max_z_region = 0.0f;
    // Optional region-local XY footprint polygon; empty = no extra XY limit
    // beyond the active SL parcel (which may itself be irregular).
    std::vector<std::array<float, 2>> polygon_xy_region;
    std::string audio_stream_url;
};

struct FloorState {
    std::mutex mtx;
    std::vector<FloorLayerInfo> layers;
    // Immutable geometry snapshot for per-frame visibility checks; avoids
    // taking the mutex while evaluating many objects / avatars.
    std::shared_ptr<const std::vector<visibility::Layer>> visibility_layers;
    std::string active_stream_url;
    std::string local_override_url;
    double last_audio_check_sec = -1.0;
};

FloorState& floorState()
{
    static FloorState st;
    return st;
}

visibility::Layer visibilityLayerFromFloor(const FloorLayerInfo& info)
{
    visibility::Layer layer;
    layer.polygon_xy = info.polygon_xy_region;
    layer.min_z = info.min_z_region;
    layer.max_z = info.max_z_region;
    return layer;
}

// Rebuilds the immutable visibility snapshot. Caller must hold floorState().mtx.
void rebuildVisibilitySnapshotLocked(FloorState& fs)
{
    auto snapshot = std::make_shared<std::vector<visibility::Layer>>();
    snapshot->reserve(fs.layers.size());
    for (const FloorLayerInfo& l : fs.layers)
    {
        if (l.has_z_bounds && l.max_z_region > l.min_z_region)
        {
            snapshot->push_back(visibilityLayerFromFloor(l));
        }
    }
    fs.visibility_layers = std::move(snapshot);
}

void clearFloorVisibilityState()
{
    FloorState& fs = floorState();
    std::lock_guard<std::mutex> lock(fs.mtx);
    fs.layers.clear();
    rebuildVisibilitySnapshotLocked(fs);
}

std::shared_ptr<const std::vector<visibility::Layer>> snapshotVisibilityLayers()
{
    std::lock_guard<std::mutex> lock(floorState().mtx);
    return floorState().visibility_layers;
}

bool isRegionPointVisibleInActiveLayers(float x_region, float y_region, float z_region)
{
    const auto layers = snapshotVisibilityLayers();
    if (!layers || layers->empty())
    {
        return true;
    }
    return visibility::anyLayerContainsPoint(*layers, x_region, y_region, z_region);
}

bool isRegionBoundsVisibleInActiveLayers(float min_x_region, float min_y_region, float min_z_region,
                                         float max_x_region, float max_y_region, float max_z_region)
{
    const auto layers = snapshotVisibilityLayers();
    if (!layers || layers->empty())
    {
        return true;
    }
    return visibility::anyLayerIntersectsBounds(*layers,
        min_x_region, min_y_region, min_z_region, max_x_region, max_y_region, max_z_region);
}

// Used by the per-layer floor radio check (runs while holding floorState().mtx).
bool floorLayerContainsAgent(const FloorLayerInfo& l, float x_region, float y_region, float z_region)
{
    if (l.has_z_bounds && l.max_z_region > l.min_z_region)
    {
        return visibility::layerContainsPoint(visibilityLayerFromFloor(l), x_region, y_region, z_region);
    }
    const float r = std::max(l.layer_radius_z, 1.0f);
    if (z_region < (l.anchor_z_region - r) || z_region > (l.anchor_z_region + r)) return false;
    if (l.polygon_xy_region.empty()) return true;
    return visibility::pointInPolygon(l.polygon_xy_region, x_region, y_region);
}

// Margin around a layer's own content bounds:
//   * below: tolerance for terrain skirt / model undersides;
//   * above: headroom for native SL objects (buildings, attachments) that stand
//     on the layer's ground or water and are taller than the InRealm content.
// Unlike the old anchor-50/+80 band these are applied to each layer's measured
// content extent, so stacked sky layers never share one vertical window.
constexpr float kLayerBelowContentMarginMeters = 10.0f;
constexpr float kLayerAboveContentHeadroomMeters = 50.0f;

void includeZRange(InRealmLayerContentBounds& bounds, float lo, float hi)
{
    if (!std::isfinite(lo) || !std::isfinite(hi)) return;
    if (hi < lo) std::swap(lo, hi);
    if (!bounds.valid)
    {
        bounds.valid = true;
        bounds.min_z = lo;
        bounds.max_z = hi;
        return;
    }
    bounds.min_z = std::min(bounds.min_z, lo);
    bounds.max_z = std::max(bounds.max_z, hi);
}

bool deriveLayerVerticalBounds(float anchor_z_region,
                               float layer_radius_z,
                               bool explicit_z_valid,
                               float explicit_min_z,
                               float explicit_max_z,
                               const InRealmLayerContentBounds& content,
                               float& out_min_z,
                               float& out_max_z)
{
    if (explicit_z_valid && explicit_max_z > explicit_min_z)
    {
        out_min_z = explicit_min_z;
        out_max_z = explicit_max_z;
        return true;
    }
    if (content.valid && content.max_z > content.min_z)
    {
        out_min_z = content.min_z - kLayerBelowContentMarginMeters;
        out_max_z = content.max_z + kLayerAboveContentHeadroomMeters;
        return true;
    }
    // No content measurement and no explicit range: fall back to the layer's
    // own radius hint around its anchor.
    const float r = std::max(layer_radius_z, 1.0f);
    out_min_z = anchor_z_region - r;
    out_max_z = anchor_z_region + r;
    return true;
}

bool agentParcelOverlayReady(LLViewerParcelMgr* pm)
{
    if (!pm || !gAgent.getRegion() || !pm->getAgentParcel())
    {
        return false;
    }
    // The agent is by definition inside its own parcel. If the overlay bitmap
    // does not contain the agent position yet, it has not arrived / is stale.
    return pm->inAgentParcel(gAgent.getPositionGlobal());
}

// Parcel footprint test: accurate bitmap shape (supports irregular / concave
// parcels) when the SL parcel overlay is ready, otherwise the parcel local-id
// comparison used by the isolation filter.
bool isGlobalPosInAgentParcelFootprint(const LLVector3d& pos_global,
                                       int32_t fallback_parcel_local_id,
                                       int32_t active_parcel_local_id)
{
    LLViewerParcelMgr* pm = LLViewerParcelMgr::getInstance();
    if (agentParcelOverlayReady(pm))
    {
        return pm->inAgentParcel(pos_global);
    }
    return active_parcel_local_id >= 0 && fallback_parcel_local_id == active_parcel_local_id;
}

void updateFloorStreamAudio(double elapsed_seconds, bool inrealm_active)
{
    if (!gAudiop)
    {
        return;
    }
    FloorState& fs = floorState();
    if (elapsed_seconds >= 0.0 && fs.last_audio_check_sec >= 0.0 &&
        (elapsed_seconds - fs.last_audio_check_sec) < 0.25)
    {
        return;
    }
    fs.last_audio_check_sec = elapsed_seconds;

    if (!inrealm_active)
    {
        std::string prev;
        {
            std::lock_guard<std::mutex> lock(fs.mtx);
            prev = fs.active_stream_url;
            fs.active_stream_url.clear();
        }
        if (!prev.empty())
        {
            gAudiop->stopInternetStream();
            LL_INFOS("InRealm") << "Stopped floor radio stream (exited InRealm mode): " << prev << LL_ENDL;
        }
        return;
    }

    LLViewerRegion* cur_region = gAgent.getRegion();
    const LLVector3 agent_region_pos = cur_region
        ? cur_region->getPosRegionFromGlobal(gAgent.getPositionGlobal())
        : gAgent.getPositionAgent();
    const float agent_x = agent_region_pos.mV[VX];
    const float agent_y = agent_region_pos.mV[VY];
    const float agent_z = agent_region_pos.mV[VZ];
    std::string target_url;
    std::string prev_url;
    {
        std::lock_guard<std::mutex> lock(fs.mtx);
        prev_url = fs.active_stream_url;
        // Always enforce the layer's own XY footprint + vertical range, even
        // for a locally started stream override!
        for (const FloorLayerInfo& l : fs.layers)
        {
            if (floorLayerContainsAgent(l, agent_x, agent_y, agent_z))
            {
                if (!fs.local_override_url.empty())
                {
                    target_url = fs.local_override_url;
                }
                else if (!l.audio_stream_url.empty())
                {
                    target_url = l.audio_stream_url;
                }
                if (!target_url.empty())
                {
                    break;
                }
            }
        }
        if (target_url == prev_url)
        {
            return;
        }
        fs.active_stream_url = target_url;
    }

    if (!target_url.empty())
    {
        gAudiop->startInternetStream(target_url);
        LL_INFOS("InRealm") << "Started floor radio stream at z=" << agent_z << ": " << target_url << LL_ENDL;
    }
    else if (!prev_url.empty())
    {
        gAudiop->stopInternetStream();
        LL_INFOS("InRealm") << "Stopped floor radio stream (left floor band at z=" << agent_z << "): " << prev_url << LL_ENDL;
    }
}

struct LiveEnvState {
    float cloud_density = 0.72f;
    float star_density = 0.85f;
    float aurora_intensity = 0.0f; // 0.0 .. 1.5
    float moon_phase = 0.50f;
    float sun_elev = 0.62f;      // -0.30 (night) .. 0.98 (noon)
    float sun_azim_deg = 38.0f;  // 0 .. 360
    float moon_elev = 0.42f;     // 0.05 .. 0.92
    float moon_azim_deg = 48.0f; // 0 .. 360
    float filter_strength = 0.78f; // 0.0 .. 1.0
    int weather_mode = 0;        // 0=clear, 1=overcast, 2=rain, 3=snow, 4=storm
    int world_filter_mode = -1;  // -1=none, 0=manga(pastel), 1=inkbw, 2=vangogh, 3=semi, 4=anime, 5=cyber, 6=dream, 7=dark
    float zenith_rgb[3] = {0.08f, 0.26f, 0.58f};
    float horizon_rgb[3] = {0.42f, 0.62f, 0.78f};
    float sun_rgb[3] = {1.0f, 0.95f, 0.86f};
};

LiveEnvState& liveEnvState()
{
    static LiveEnvState state;
    return state;
}

void computeSunDirFromAngles(float elev, float azim_deg, float out_dir[3])
{
    const float clamped_e = std::clamp(elev, -0.35f, 0.99f);
    const float pitch = clamped_e * 1.48f;
    const float azim = azim_deg * (3.14159265f / 180.0f);
    const float cp = std::cos(pitch);
    out_dir[0] = cp * std::cos(azim);
    out_dir[1] = cp * std::sin(azim);
    out_dir[2] = std::sin(pitch);
}

void syncEnvToOcean()
{
    const LiveEnvState& env = liveEnvState();
    float sdir[3];
    computeSunDirFromAngles(env.sun_elev, env.sun_azim_deg, sdir);
    setLiveOceanEnvironment(env.zenith_rgb, env.horizon_rgb, env.sun_rgb, sdir);
}

void applyTimeOfDay(const std::string& name)
{
    LiveEnvState& env = liveEnvState();
    if (name == "morning")
    {
        env.sun_elev = 0.20f;
        env.sun_azim_deg = 25.0f;
        env.star_density = 0.40f;
        env.cloud_density = 0.72f;
        env.zenith_rgb[0] = 0.14f; env.zenith_rgb[1] = 0.30f; env.zenith_rgb[2] = 0.62f;
        env.horizon_rgb[0] = 0.86f; env.horizon_rgb[1] = 0.64f; env.horizon_rgb[2] = 0.50f;
        env.sun_rgb[0] = 1.0f; env.sun_rgb[1] = 0.82f; env.sun_rgb[2] = 0.62f;
    }
    else if (name == "evening")
    {
        env.sun_elev = 0.06f;
        env.sun_azim_deg = 140.0f;
        env.star_density = 0.85f;
        env.cloud_density = 0.80f;
        env.zenith_rgb[0] = 0.12f; env.zenith_rgb[1] = 0.18f; env.zenith_rgb[2] = 0.42f;
        env.horizon_rgb[0] = 0.84f; env.horizon_rgb[1] = 0.44f; env.horizon_rgb[2] = 0.28f;
        env.sun_rgb[0] = 1.0f; env.sun_rgb[1] = 0.62f; env.sun_rgb[2] = 0.34f;
    }
    else if (name == "night")
    {
        env.sun_elev = -0.24f;
        env.moon_elev = 0.42f;
        env.star_density = 1.45f;
        env.aurora_intensity = 1.05f;
        env.moon_phase = 0.50f;
        env.cloud_density = 0.28f;
        env.zenith_rgb[0] = 0.015f; env.zenith_rgb[1] = 0.030f; env.zenith_rgb[2] = 0.095f;
        env.horizon_rgb[0] = 0.055f; env.horizon_rgb[1] = 0.095f; env.horizon_rgb[2] = 0.180f;
        env.sun_rgb[0] = 0.72f; env.sun_rgb[1] = 0.80f; env.sun_rgb[2] = 0.94f;
    }
    else
    {
        // noon
        env.sun_elev = 0.66f;
        env.sun_azim_deg = 38.0f;
        env.star_density = 0.30f;
        env.cloud_density = 0.68f;
        env.zenith_rgb[0] = 0.08f; env.zenith_rgb[1] = 0.26f; env.zenith_rgb[2] = 0.58f;
        env.horizon_rgb[0] = 0.42f; env.horizon_rgb[1] = 0.62f; env.horizon_rgb[2] = 0.78f;
        env.sun_rgb[0] = 1.0f; env.sun_rgb[1] = 0.95f; env.sun_rgb[2] = 0.86f;
    }
    syncEnvToOcean();
}

// Decoupled from sky/lighting! Pure fullscreen post-process filter mode
void applyWorldFilter(const std::string& name)
{
    LiveEnvState& env = liveEnvState();
    if (name == "manga")          env.world_filter_mode = 0; // Soft pastel color manga
    else if (name == "inkbw")     env.world_filter_mode = 1; // Classic B&W ink manga
    else if (name == "semi")      env.world_filter_mode = 3; // Semi-realistic
    else if (name == "anime")     env.world_filter_mode = 4; // Shinkai clear anime
    else if (name == "cyberpunk") env.world_filter_mode = 5; // Cyberpunk neon
    else if (name == "dream")     env.world_filter_mode = 6; // Dreamcore pastel haze
    else if (name == "dark")      env.world_filter_mode = 7; // Dark fantasy gothic
    else                          env.world_filter_mode = -1;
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


// Applies a shared InRealm environment tuning block (sky / ocean / aurora / filter)
// to the live renderer state. Used for cloud layer "env_settings" and for local
// ".inrealm" manifests that embed the same block.
void applySharedEnvSettingsObject(const boost::json::object& o)
{
    if (o.empty()) return;
    {
                    LiveEnvState& env = liveEnvState();
                    if (o.if_contains("wave"))            setLiveOceanWaveHeight(json_get_float(o, "wave", 0.48f));
                    if (o.if_contains("speed"))           setLiveOceanWaveSpeed(json_get_float(o, "speed", 1.05f));
                    if (o.if_contains("foam"))            setLiveOceanFoamScale(json_get_float(o, "foam", 1.25f));
                    if (o.if_contains("shore"))           setLiveOceanShoreWidth(json_get_float(o, "shore", 1.0f));
                    if (o.if_contains("opacity"))         setLiveOceanOpacity(json_get_float(o, "opacity", 0.94f));
                    if (o.if_contains("reflect"))         setLiveOceanReflectivity(json_get_float(o, "reflect", 0.92f));
                    if (o.if_contains("water_hue"))       setLiveOceanWaterHue(json_get_float(o, "water_hue", 0.25f));
                    if (o.if_contains("water_sky_sync"))  setLiveOceanSkySync(json_get_float(o, "water_sky_sync", 0.45f));
                    if (o.if_contains("glass_sea"))       setLiveOceanGlassSea(json_get_float(o, "glass_sea", 0.0f));
                    if (o.if_contains("seabed"))          setLiveOceanSeabedEnabled(json_get_float(o, "seabed", 1.0f));
                    if (o.if_contains("cloud"))           env.cloud_density = std::clamp(json_get_float(o, "cloud", 0.72f), 0.0f, 2.5f);
                    if (o.if_contains("sun"))             env.sun_elev = std::clamp(json_get_float(o, "sun", 0.62f), -0.30f, 0.98f);
                    if (o.if_contains("sun_azim"))        env.sun_azim_deg = std::clamp(json_get_float(o, "sun_azim", 38.0f), 0.0f, 360.0f);
                    if (o.if_contains("moon_elev"))       env.moon_elev = std::clamp(json_get_float(o, "moon_elev", 0.42f), 0.05f, 0.92f);
                    if (o.if_contains("moon_azim"))       env.moon_azim_deg = std::clamp(json_get_float(o, "moon_azim", 48.0f), 0.0f, 360.0f);
                    if (o.if_contains("moon"))            env.moon_phase = std::clamp(json_get_float(o, "moon", 0.50f), 0.0f, 1.0f);
                    if (o.if_contains("stars"))           env.star_density = std::clamp(json_get_float(o, "stars", 0.85f), 0.0f, 2.0f);
                    if (o.if_contains("aurora"))          env.aurora_intensity = std::clamp(json_get_float(o, "aurora", 0.0f), 0.0f, 1.5f);
                    if (o.if_contains("filter_strength")) env.filter_strength = std::clamp(json_get_float(o, "filter_strength", 0.78f), 0.0f, 1.0f);
                    if (o.if_contains("weather_mode"))    env.weather_mode = json_get_int(o, "weather_mode", 0);
                    if (o.if_contains("filter_mode"))     env.world_filter_mode = json_get_int(o, "filter_mode", -1);
                    if (const auto* z = o.if_contains("zenith_rgb"); z && z->is_array() && z->as_array().size() == 3)
                    {
                        for (int i = 0; i < 3; ++i) env.zenith_rgb[i] = json_to_float(z->as_array()[i], env.zenith_rgb[i]);
                    }
                    if (const auto* h = o.if_contains("horizon_rgb"); h && h->is_array() && h->as_array().size() == 3)
                    {
                        for (int i = 0; i < 3; ++i) env.horizon_rgb[i] = json_to_float(h->as_array()[i], env.horizon_rgb[i]);
                    }
                    if (const auto* s = o.if_contains("sun_rgb"); s && s->is_array() && s->as_array().size() == 3)
                    {
                        for (int i = 0; i < 3; ++i) env.sun_rgb[i] = json_to_float(s->as_array()[i], env.sun_rgb[i]);
                    }
    }
    syncEnvToOcean();
}

// Shared explicit per-layer visibility hints: optional min_z/max_z (region-local Z)
// and optional footprint_xy polygon. Used by cloud layers and local manifests.
void parseLayerVisibilityExtensions(const boost::json::object& layer,
                                    FloorLayerInfo& fl,
                                    bool& out_explicit_z_valid,
                                    float& out_explicit_min_z,
                                    float& out_explicit_max_z)
{
    bool explicit_min_z_present = false;
    bool explicit_max_z_present = false;
    float explicit_min_z = 0.0f;
    float explicit_max_z = 0.0f;
    if (const auto* v = layer.if_contains("min_z"); v && v->is_number())
    {
        const float z = json_to_float(*v, 0.0f);
        if (std::isfinite(z)) { explicit_min_z = z; explicit_min_z_present = true; }
    }
    if (const auto* v = layer.if_contains("max_z"); v && v->is_number())
    {
        const float z = json_to_float(*v, 0.0f);
        if (std::isfinite(z)) { explicit_max_z = z; explicit_max_z_present = true; }
    }
    out_explicit_min_z = explicit_min_z;
    out_explicit_max_z = explicit_max_z;
    out_explicit_z_valid = explicit_min_z_present && explicit_max_z_present && explicit_max_z > explicit_min_z;

    if (const auto* fp = layer.if_contains("footprint_xy"); fp && fp->is_array())
    {
        std::vector<std::array<float, 2>> polygon;
        for (const auto& pt : fp->as_array())
        {
            if (!pt.is_array() || pt.as_array().size() < 2) continue;
            polygon.push_back({json_to_float(pt.as_array()[0], 0.0f), json_to_float(pt.as_array()[1], 0.0f)});
        }
        if (visibility::sanitizePolygon(polygon))
        {
            fl.polygon_xy_region = std::move(polygon);
        }
        else
        {
            LL_WARNS("InRealm") << "Ignoring invalid layer footprint_xy (need >=3 finite non-collinear region-local [x,y] points)" << LL_ENDL;
        }
    }
}

// Reads one verified-by-import asset from an installed local ".inrealm" scene
// directory, enforcing the same per-file byte limits as the cloud download path.
bool readLocalPackAssetFile(const std::string& root,
                            const std::string& rel_path,
                            size_t max_bytes,
                            std::vector<uint8_t>& out_bytes,
                            std::string& out_error)
{
    out_bytes.clear();
    if (root.empty() || rel_path.empty() || !local_pack::isSafeAssetPath(rel_path))
    {
        out_error = "local scene pack contains an unsafe asset path";
        return false;
    }
    std::error_code ec;
    const std::filesystem::path full = std::filesystem::path(root) / std::filesystem::path(rel_path);
    const std::uintmax_t size = std::filesystem::file_size(full, ec);
    if (ec)
    {
        out_error = "local scene asset missing: " + rel_path;
        return false;
    }
    if (size > max_bytes)
    {
        out_error = "local scene asset exceeds size limit: " + rel_path;
        return false;
    }
    const size_t size_sz = static_cast<size_t>(size);
    if (size_sz == 0)
    {
        out_bytes.clear();
        return true;
    }
    std::ifstream in(full, std::ios::binary);
    if (!in)
    {
        out_error = "cannot open local scene asset: " + rel_path;
        return false;
    }
    out_bytes.resize(size_sz);
    in.read(reinterpret_cast<char*>(out_bytes.data()), static_cast<std::streamsize>(size_sz));
    if (static_cast<size_t>(in.gcount()) != size_sz)
    {
        out_bytes.clear();
        out_error = "failed to read local scene asset: " + rel_path;
        return false;
    }
    return true;
}


} // namespace


std::vector<std::pair<std::string, std::string>> InRealmSlHostBridge::buildSlIdentityHeaders() const
{
    // SL identity is carried ONLY by a server-issued per-session bearer token.
    // No shared HMAC secret is embedded in the Viewer and no client-asserted
    // avatar UUID / username / signature headers are sent: the backend derives
    // the avatar from the session row. The token is used only after the backend
    // confirmed it is bound to the SL avatar currently logged in here.
    std::vector<std::pair<std::string, std::string>> headers;
    if (viewer_session_token_.empty() || !viewer_session_verified_ || self_avatar_id_.isNull())
    {
        return headers;
    }
    std::string local_avatar = self_avatar_id_.asString();
    LLStringUtil::toLower(local_avatar);
    if (viewer_session_bound_avatar_.empty() || viewer_session_bound_avatar_ != local_avatar)
    {
        return headers;
    }
    headers.emplace_back("Authorization", "Bearer " + viewer_session_token_);
    return headers;
}

void InRealmSlHostBridge::verifyViewerSessionAsync()
{
    // GET /api/v1/viewer/session tells us which SL avatar the configured session
    // is bound to. If it does not match the locally logged-in SL avatar (e.g. a
    // different SL account is used with a copied settings file), the token is
    // not used for any SL identity request.
    viewer_session_verified_ = false;
    viewer_session_bound_avatar_.clear();
    const std::string token = viewer_session_token_;
    if (token.empty() || cloud_api_base_.empty() || self_avatar_id_.isNull())
    {
        return;
    }
    std::string api_base = cloud_api_base_;
    while (!api_base.empty() && api_base.back() == '/') api_base.pop_back();
    std::string local_avatar = self_avatar_id_.asString();
    LLStringUtil::toLower(local_avatar);
    const uint64_t lifecycle_generation = lifecycle_generation_;
    LLCoros::instance().launch("InRealmViewerSessionVerifyCoro",
        [this, api_base, token, local_avatar, lifecycle_generation]() {
            auto options = LLCore::HttpOptions::ptr_t(new LLCore::HttpOptions());
            options->setFollowRedirects(false);
            auto headers = LLCore::HttpHeaders::ptr_t(new LLCore::HttpHeaders());
            headers->append("Authorization", "Bearer " + token);
            headers->append("Accept", "application/json");
            auto adapter = std::make_shared<LLCoreHttpUtil::HttpCoroutineAdapter>(
                "InRealmViewerSessionVerify", LLCore::HttpRequest::DEFAULT_POLICY_ID);
            auto request = LLCore::HttpRequest::ptr_t(new LLCore::HttpRequest());
            LLSD result = adapter->getRawAndSuspend(
                request, api_base + "/api/v1/viewer/session", options, headers);
            if (!isLifecycleCurrent(lifecycle_generation) || viewer_session_token_ != token) return;
            LLSD http_results = result[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS];
            LLCore::HttpStatus status = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(http_results);
            if (!status)
            {
                LL_WARNS("InRealm") << "Viewer session check failed; SL identity features disabled: "
                                    << status.toString() << LL_ENDL;
                if (!viewer_session_warning_shown_)
                {
                    viewer_session_warning_shown_ = true;
                    showSystemTipSafe("InRealm: viewer session is missing, expired or revoked. SL identity features are disabled until a valid session is provisioned.");
                }
                return;
            }
            const LLSD::Binary& raw = result[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_RAW].asBinary();
            const std::string json(reinterpret_cast<const char*>(raw.data()), raw.size());
            try
            {
                const auto parsed = boost::json::parse(json);
                if (!parsed.is_object()) return;
                std::string bound = json_get_string(parsed.as_object(), "avatar_uuid");
                LLStringUtil::toLower(bound);
                if (bound.empty()) return;
                if (bound != local_avatar)
                {
                    LL_WARNS("InRealm") << "Viewer session is bound to a different SL avatar than the one logged in; SL identity features disabled." << LL_ENDL;
                    if (!viewer_session_warning_shown_)
                    {
                        viewer_session_warning_shown_ = true;
                        showSystemTipSafe("InRealm: this viewer session belongs to a different SL avatar. SL identity features are disabled for this account.");
                    }
                    return;
                }
                viewer_session_bound_avatar_ = bound;
                viewer_session_verified_ = true;
                viewer_session_warning_shown_ = false;
                LL_INFOS("InRealm") << "Viewer session verified for bound SL avatar " << bound << LL_ENDL;
                fetchInventoryAsync();
                if (!active_parcel_uuid_.empty())
                {
                    fetchParcelInstancesAsync(active_parcel_uuid_);
                    fetchParcelBuildPermissionAsync(active_parcel_uuid_);
                }
            }
            catch (const std::exception& e)
            {
                LL_WARNS("InRealm") << "Invalid viewer session response: " << e.what() << LL_ENDL;
            }
        });
}

void InRealmSlHostBridge::fetchInventoryAsync()
{
    if (cloud_api_base_.empty() || self_avatar_id_.isNull())
    {
        return;
    }
    std::string api_base = cloud_api_base_;
    while (!api_base.empty() && api_base.back() == '/') api_base.pop_back();
    // Until the server proves this parcel is unmanaged or explicitly grants
    // build access, keep Full Mode closed for the active cloud parcel.
    inrealm_gate::applyServerPermission(inrealm_authoring::ServerBuildPermission::Unknown, true);
    const auto identity_headers = buildSlIdentityHeaders();
    if (identity_headers.empty())
    {
        // No verified viewer session bound to this SL avatar yet: inventory
        // sync is skipped (offline/local features keep working).
        LL_WARNS("InRealm") << "SL inventory sync skipped: verified viewer session unavailable" << LL_ENDL;
        return;
    }
    const std::string requested_avatar_uuid = self_avatar_id_.asString();
    const uint64_t lifecycle_generation = lifecycle_generation_;

    LLCoros::instance().launch("InRealmInventoryCoro", [this, api_base, identity_headers, requested_avatar_uuid, lifecycle_generation]() {
        auto options = LLCore::HttpOptions::ptr_t(new LLCore::HttpOptions());
        options->setFollowRedirects(false);
        auto headers = LLCore::HttpHeaders::ptr_t(new LLCore::HttpHeaders());
        for (const auto& entry : identity_headers) headers->append(entry.first, entry.second);
        headers->append("Accept", "application/json");

        auto adapter = std::make_shared<LLCoreHttpUtil::HttpCoroutineAdapter>(
            "InRealmInventory", LLCore::HttpRequest::DEFAULT_POLICY_ID);
        auto request = LLCore::HttpRequest::ptr_t(new LLCore::HttpRequest());
        auto body = LLCore::BufferArray::ptr_t(new LLCore::BufferArray());
        const std::string empty_json = "{}";
        body->append(empty_json.data(), empty_json.size());
        LLSD claim_result = adapter->postRawAndSuspend(
            request, api_base + "/api/v1/inrealm/sl-claim", body, options, headers);
        if (!isLifecycleCurrent(lifecycle_generation)) return;
        LLSD claim_status = claim_result[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS];
        LLCore::HttpStatus claim_http_status =
            LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(claim_status);
        if (!claim_http_status)
        {
            LL_WARNS("InRealm") << "SL inventory claim failed: " << claim_http_status.toString() << LL_ENDL;
            return;
        }

        auto get_request = LLCore::HttpRequest::ptr_t(new LLCore::HttpRequest());
        auto get_headers = LLCore::HttpHeaders::ptr_t(new LLCore::HttpHeaders());
        for (const auto& entry : identity_headers) get_headers->append(entry.first, entry.second);
        get_headers->append("Accept", "application/json");
        LLSD result = adapter->getRawAndSuspend(
            get_request, api_base + "/api/v1/inrealm/inventory", options, get_headers);
        if (!isLifecycleCurrent(lifecycle_generation)) return;
        LLSD http_results = result[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS];
        LLCore::HttpStatus status = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(http_results);
        if (!status)
        {
            LL_WARNS("InRealm") << "SL inventory fetch failed: " << status.toString() << LL_ENDL;
            return;
        }
        const LLSD::Binary& raw = result[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_RAW].asBinary();
        const std::string json(reinterpret_cast<const char*>(raw.data()), raw.size());
        try
        {
            const auto parsed = boost::json::parse(json);
            const auto* items = parsed.is_object() ? parsed.as_object().if_contains("items") : nullptr;
            std::vector<InRealmInventoryEntry> inventory;
            if (items && items->is_array())
            {
                for (const auto& value : items->as_array())
                {
                    if (!value.is_object()) continue;
                    const auto& object = value.as_object();
                    InRealmInventoryEntry entry;
                    entry.id = json_get_string(object, "id");
                    entry.asset_id = json_get_string(object, "assetId");
                    entry.asset_url = json_get_string(object, "assetUrl");
                    entry.name = json_get_string(object, "name", entry.id);
                    entry.category = json_get_string(object, "category", "decor");
                    entry.allow_copy = json_get_bool(object, "allowCopy", true);
                    if (const auto* deployed = object.if_contains("deployedCount"); deployed && deployed->is_int64())
                        entry.deployed_count = static_cast<int>(deployed->as_int64());
                    if (!entry.id.empty() && !entry.asset_url.empty()) inventory.push_back(std::move(entry));
                }
            }
            if (self_avatar_id_.asString() != requested_avatar_uuid) return;
            {
                std::lock_guard<std::mutex> lock(inventory_mtx_);
                inventory_items_ = std::move(inventory);
            }
            if (inventory_updated_callback_) inventory_updated_callback_();
            LL_INFOS("InRealm") << "SL Inventory synchronized: " << inventorySnapshot().size()
                                << " item(s)" << LL_ENDL;
        }
        catch (const std::exception& e)
        {
            LL_WARNS("InRealm") << "Invalid SL inventory JSON: " << e.what() << LL_ENDL;
        }
    });
}

void InRealmSlHostBridge::fetchParcelBuildPermissionAsync(const std::string& parcel_uuid)
{
    // A separate generation is required: comparing only parcel UUIDs is unsafe
    // for A -> B -> A transitions, where an old response for A could otherwise
    // be mistaken for the current request.
    const uint64_t permission_generation = ++build_permission_request_generation_;
    if (parcel_uuid.empty())
    {
        return;
    }
    // Offline / not configured: no server gate, local Full Mode toggle keeps working.
    if (cloud_api_base_.empty())
    {
        inrealm_gate::reset();
        return;
    }
    // A cloud parcel is gated until the server proves it is unmanaged or
    // explicitly grants this avatar build permission. This also covers the
    // period before the viewer session has finished verification.
    inrealm_gate::applyServerPermission(inrealm_authoring::ServerBuildPermission::Unknown, true);
    const auto identity_headers = buildSlIdentityHeaders();
    std::string region_name;
    std::string region_corner;
    if (LLViewerRegion* active_region = gAgent.getRegion())
    {
        region_name = active_region->getName();
        const LLVector3d origin_global = active_region->getOriginGlobal();
        std::ostringstream corner_ss;
        corner_ss << "<" << origin_global.mdV[VX] << ", " << origin_global.mdV[VY] << ", 0>";
        region_corner = corner_ss.str();
    }
    if (identity_headers.empty())
    {
        // Verified viewer session not ready yet: verifyViewerSessionAsync re-runs
        // this fetch once the session is confirmed for the logged-in avatar.
        return;
    }
    std::string api_base = cloud_api_base_;
    while (!api_base.empty() && api_base.back() == '/') api_base.pop_back();
    const uint64_t lifecycle_generation = lifecycle_generation_;
    LLCoros::instance().launch("InRealmParcelBuildPermissionCoro", [this, api_base, parcel_uuid, region_name, region_corner, identity_headers, lifecycle_generation, permission_generation]() {
        auto options = LLCore::HttpOptions::ptr_t(new LLCore::HttpOptions());
        options->setFollowRedirects(false);
        auto headers = LLCore::HttpHeaders::ptr_t(new LLCore::HttpHeaders());
        for (const auto& entry : identity_headers) headers->append(entry.first, entry.second);
        headers->append("Accept", "application/json");
        auto adapter = std::make_shared<LLCoreHttpUtil::HttpCoroutineAdapter>(
            "InRealmParcelBuildPermission", LLCore::HttpRequest::DEFAULT_POLICY_ID);
        auto request = LLCore::HttpRequest::ptr_t(new LLCore::HttpRequest());
        const std::string url = api_base + "/api/v1/inrealm/parcels/" + parcel_uuid + "/build-permission?region_name="
            + LLURI::escape(region_name) + "&region_corner=" + LLURI::escape(region_corner);
        LLSD result = adapter->getRawAndSuspend(request, url, options, headers);
        if (!isLifecycleCurrent(lifecycle_generation)
            || active_parcel_uuid_ != parcel_uuid
            || build_permission_request_generation_ != permission_generation) return;
        LLSD http_results = result[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS];
        LLCore::HttpStatus status = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(http_results);
        if (!status)
        {
            // Fail closed: an unavailable permission service must not grant
            // Full Mode on a cloud-managed parcel. Keep Unknown + active gate.
            LL_WARNS("InRealm") << "Parcel build-permission fetch failed: " << status.toString() << LL_ENDL;
            return;
        }
        const LLSD::Binary& raw = result[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_RAW].asBinary();
        const std::string json(reinterpret_cast<const char*>(raw.data()), raw.size());
        try
        {
            const auto parsed = boost::json::parse(json);
            if (!parsed.is_object()) return;
            const auto& object = parsed.as_object();
            const std::string returned_parcel = json_get_string(object, "parcelUuid");
            // Never accept an unbound or partially shaped permission response.
            // Missing identity fields leave the active gate in Unknown (deny).
            if (returned_parcel.empty()
                || LLStringUtil::compareInsensitive(returned_parcel, parcel_uuid) != 0) return;
            const auto* can_build = object.if_contains("canBuild");
            const auto* managed_value = object.if_contains("managed");
            if (!can_build || !can_build->is_bool()
                || !managed_value || !managed_value->is_bool()) return;
            if (active_parcel_uuid_ != parcel_uuid) return;
            // Only an explicit server response can classify a parcel as managed
            // or unmanaged. Missing fields never silently disable the gate.
            const bool managed = managed_value->as_bool();
            inrealm_gate::applyServerPermission(
                can_build->as_bool()
                    ? inrealm_authoring::ServerBuildPermission::Allowed
                    : inrealm_authoring::ServerBuildPermission::Denied,
                managed);
        }
        catch (const std::exception& e)
        {
            LL_WARNS("InRealm") << "Invalid parcel build-permission JSON: " << e.what() << LL_ENDL;
        }
    });
}

void InRealmSlHostBridge::fetchParcelInstancesAsync(const std::string& parcel_uuid)
{
    if (cloud_api_base_.empty() || self_avatar_id_.isNull() || parcel_uuid.empty())
    {
        return;
    }
    std::string api_base = cloud_api_base_;
    while (!api_base.empty() && api_base.back() == '/') api_base.pop_back();
    const auto identity_headers = buildSlIdentityHeaders();
    if (identity_headers.empty())
    {
        return;
    }

    const uint64_t lifecycle_generation = lifecycle_generation_;
    LLCoros::instance().launch("InRealmParcelInstancesCoro", [this, api_base, parcel_uuid, identity_headers, lifecycle_generation]() {
        auto options = LLCore::HttpOptions::ptr_t(new LLCore::HttpOptions());
        options->setFollowRedirects(false);
        auto headers = LLCore::HttpHeaders::ptr_t(new LLCore::HttpHeaders());
        for (const auto& entry : identity_headers) headers->append(entry.first, entry.second);
        headers->append("Accept", "application/json");
        auto adapter = std::make_shared<LLCoreHttpUtil::HttpCoroutineAdapter>(
            "InRealmParcelInstances", LLCore::HttpRequest::DEFAULT_POLICY_ID);
        auto request = LLCore::HttpRequest::ptr_t(new LLCore::HttpRequest());
        const std::string url = api_base + "/api/v1/inrealm/parcels/" + parcel_uuid + "/instances";
        LLSD result = adapter->getRawAndSuspend(request, url, options, headers);
        if (!isLifecycleCurrent(lifecycle_generation) || active_parcel_uuid_ != parcel_uuid) return;
        LLSD http_results = result[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS];
        LLCore::HttpStatus status = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(http_results);
        if (!status)
        {
            LL_WARNS("InRealm") << "Parcel instance fetch failed: " << status.toString() << LL_ENDL;
            return;
        }

        const LLSD::Binary& raw = result[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_RAW].asBinary();
        const std::string json(reinterpret_cast<const char*>(raw.data()), raw.size());
        try
        {
            const auto parsed = boost::json::parse(json);
            if (!parsed.is_object()) return;
            const auto* instances = parsed.as_object().if_contains("instances");
            if (!instances || !instances->is_array()) return;
            if (active_parcel_uuid_ != parcel_uuid) return;

            scene_builder_.clearCloudModels();
            std::unordered_map<std::string, std::vector<uint8_t>> asset_cache;
            for (const auto& value : instances->as_array())
            {
                if (!value.is_object()) continue;
                const auto& object = value.as_object();
                const std::string instance_id = json_get_string(object, "id");
                const std::string asset_id = json_get_string(object, "assetId");
                const std::string asset_url = json_get_string(object, "assetUrl");
                const std::string name = json_get_string(object, "name", instance_id);
                if (active_parcel_uuid_ != parcel_uuid) return;
                if (instance_id.empty() || asset_id.empty() || asset_url.empty()) continue;

                auto cached = asset_cache.find(asset_id);
                if (cached == asset_cache.end())
                {
                    auto asset_request = LLCore::HttpRequest::ptr_t(new LLCore::HttpRequest());
                    auto asset_headers = LLCore::HttpHeaders::ptr_t(new LLCore::HttpHeaders());
                    asset_headers->append("Accept", "model/gltf-binary, application/octet-stream");
                    LLSD asset_result = adapter->getRawAndSuspend(
                        asset_request, asset_url, options, asset_headers);
                    if (!isLifecycleCurrent(lifecycle_generation) || active_parcel_uuid_ != parcel_uuid) return;
                    LLSD asset_http_results = asset_result[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS];
                    LLCore::HttpStatus asset_status =
                        LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(asset_http_results);
                    if (!asset_status)
                    {
                        LL_WARNS("InRealm") << "GLB download failed for " << asset_id
                                            << ": " << asset_status.toString() << LL_ENDL;
                        continue;
                    }
                    const LLSD::Binary& bytes = asset_result[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_RAW].asBinary();
                    cached = asset_cache.emplace(asset_id, std::vector<uint8_t>(bytes.begin(), bytes.end())).first;
                }

                std::array<float, 3> position{0.0f, 0.0f, 0.0f};
                std::array<float, 3> rotation{0.0f, 0.0f, 0.0f};
                std::array<float, 3> scale{1.0f, 1.0f, 1.0f};
                auto read_vec3 = [](const boost::json::object& obj, const char* key, std::array<float, 3>& out) {
                    const auto* val = obj.if_contains(key);
                    if (!val || !val->is_array() || val->as_array().size() != 3) return;
                    for (size_t i = 0; i < 3; ++i)
                    {
                        if (val->as_array()[i].is_number()) out[i] = static_cast<float>(val->as_array()[i].as_double());
                    }
                };
                read_vec3(object, "position", position);
                read_vec3(object, "rotation", rotation);
                read_vec3(object, "scale", scale);
                const float half_yaw = rotation[2] * 3.1415926535f / 360.0f;
                const std::array<float, 4> quat{0.0f, 0.0f, std::sin(half_yaw), std::cos(half_yaw)};
                std::string load_error;
                if (!scene_builder_.loadCloudModel(
                        instance_id, name, asset_id, cached->second, position, quat, scale, load_error))
                {
                    LL_WARNS("InRealm") << "Unable to load parcel instance " << instance_id
                                        << ": " << load_error << LL_ENDL;
                }
                else
                {
                    scene_builder_.setCloudItemMetadata(
                        instance_id, json_get_string(object, "ownedItemId"),
                        json_get_bool(object, "allowCopy", true));
                }
            }
            if (builder_updated_callback_) builder_updated_callback_();
            LL_INFOS("InRealm") << "Loaded " << instances->as_array().size()
                                << " persisted parcel instance(s)" << LL_ENDL;
        }
        catch (const std::exception& e)
        {
            LL_WARNS("InRealm") << "Invalid parcel instances JSON: " << e.what() << LL_ENDL;
        }
    });
}

InRealmSlHostBridge::InRealmSlHostBridge() = default;

bool InRealmSlHostBridge::isLifecycleCurrent(uint64_t generation) const
{
    return initialized_ && lifecycle_generation_ == generation;
}

void InRealmSlHostBridge::ensureRuntimeInitialized()
{
    if (!gAgent.getID().notNull() || !gAgent.getRegion())
    {
        return;
    }
    const std::string live_api = gSavedSettings.getString("InRealmCloudApiBase");
    const std::string live_token = gSavedSettings.getString("InRealmGatewayToken");
    const std::string live_viewer_session = gSavedSettings.getString("InRealmViewerSessionToken");

    if (initialized_ && self_avatar_id_ == gAgent.getID())
    {
        if (live_api != cloud_api_base_ || live_token != gateway_token_ || live_viewer_session != viewer_session_token_)
        {
            // A bearer token is trusted only for the API origin that verified it.
            // Re-introspect when either the token OR its verification endpoint changes.
            const bool verification_target_changed =
                (live_api != cloud_api_base_) || (live_viewer_session != viewer_session_token_);
            cloud_api_base_ = live_api;
            gateway_token_ = live_token;
            viewer_session_token_ = live_viewer_session;
            if (verification_target_changed)
            {
                viewer_session_warning_shown_ = false;
                verifyViewerSessionAsync();
            }
            onAgentParcelChanged();
        }
        return;
    }
    if (initialized_)
    {
        shutdown();
    }
    initialize(live_api, live_token, gAgent.getID());
}

void InRealmSlHostBridge::initialize(
    const std::string& cloud_api_base,
    const std::string& gateway_token,
    const LLUUID& self_avatar_id)
{
    const bool needs_parcel_connection = !initialized_;
    ++lifecycle_generation_;
    initialized_ = true;
    const uint64_t lifecycle_generation = lifecycle_generation_;
    cloud_api_base_ = cloud_api_base;
    gateway_token_ = gateway_token;
    self_avatar_id_ = self_avatar_id;
    active_parcel_uuid_.clear();
    viewer_session_token_ = gSavedSettings.getString("InRealmViewerSessionToken");
    viewer_session_bound_avatar_.clear();
    viewer_session_verified_ = false;
    viewer_session_warning_shown_ = false;
    verifyViewerSessionAsync();
    if (avatar_name_conn_.connected()) avatar_name_conn_.disconnect();
    avatar_name_conn_ = LLAvatarNameCache::get(self_avatar_id_, [this, lifecycle_generation](const LLUUID&, const LLAvatarName& avatar_name) {
        if (!isLifecycleCurrent(lifecycle_generation)) return;
        sl_username_ = avatar_name.getAccountName();
        LLStringUtil::toLower(sl_username_);
        LL_INFOS("InRealm") << "Resolved SL username for cloud bridge: " << sl_username_ << LL_ENDL;
        fetchInventoryAsync();
        if (!active_parcel_uuid_.empty())
        {
            fetchParcelInstancesAsync(active_parcel_uuid_);
            fetchParcelBuildPermissionAsync(active_parcel_uuid_);
        }
    });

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

    if (needs_parcel_connection)
    {
        parcel_changed_conn_ = gAgent.addParcelChangedCallback(
            [this]() { this->onAgentParcelChanged(); }
        );
    }

    onAgentParcelChanged();
}

void InRealmSlHostBridge::shutdown()
{
    // Stop managed Sidecar child process and its loopback control cleanly.
    hybridworld::companion::InRealmSidecarHost::instance().stopBlocking(6.0);
    // Restore desktop UI state after Sidecar has exited (snapshot restore is durable).
    hybridworld::companion::InRealmCleanFeedRuntime::instance().exitCleanFeed();
    // Tear down remote mobile control before releasing bridge resources:
    // DesktopLocal first (releases movement flags), then stop loopback transport.
    hybridworld::companion::InRealmCompanionBridge::getInstance().stopTransport();
    hybridworld::companion::InRealmCompanionBridge::getInstance().setTransport(nullptr);
    ++lifecycle_generation_;
    ++parcel_request_generation_;
    ++build_permission_request_generation_;
    if (avatar_name_conn_.connected()) avatar_name_conn_.disconnect();
    if (parcel_changed_conn_.connected())
    {
        parcel_changed_conn_.disconnect();
    }
    initialized_ = false;
    active_parcel_uuid_.clear();
    clearLocalScenePackState();
    sl_username_.clear();
    viewer_session_token_.clear();
    viewer_session_bound_avatar_.clear();
    viewer_session_verified_ = false;
    viewer_session_warning_shown_ = false;
    inrealm_gate::reset();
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
    clearFloorVisibilityState();
    // Reset mode to Standard SL and disable parcel filter (clears manual opt-out lock via parcel reset).
    controller_.onParcelChanged("", -1, false, "");
}

void InRealmSlHostBridge::processPendingGpuDeletes()
{
    controller_.terrainRenderer().processPendingGpuDeletes();
}

void InRealmSlHostBridge::onAgentParcelChanged()
{
    // Invalidate in-flight scene and permission responses immediately, including
    // A -> B -> A transitions and transitions to no parcel.
    ++parcel_request_generation_;
    ++build_permission_request_generation_;
    active_scene_id_.clear();
    LLViewerRegion* region = gAgent.getRegion();
    LLParcel* parcel = LLViewerParcelMgr::getInstance()->getAgentParcel();
    if (!region || !parcel)
    {
        active_parcel_uuid_.clear();
        // Left any InRealm parcel: the server build-permission gate no longer applies.
        inrealm_gate::reset();
        clearFloorVisibilityState();
        clearLocalScenePackState();
        controller_.onParcelChanged("", -1, false, "");
        return;
    }

    const std::string region_name = region->getName();
    const LLVector3d origin_global = region->getOriginGlobal();
    std::ostringstream corner_ss;
    corner_ss << "<" << origin_global.mdV[VX] << ", " << origin_global.mdV[VY] << ", 0>";

    const std::string parcel_uuid = parcel->getID().asString();
    const int32_t parcel_local_id = parcel->getLocalID();
    active_parcel_uuid_ = parcel_uuid;

    // InRealm Local: an offline pack stays authoritative for this session. It needs
    // no cloud API base, token or InRealm sign-in; cloud scene/instance queries are
    // skipped and the local layer keeps following the agent's current SL parcel.
    if (local_pack_active_)
    {
        // Local packs are explicitly offline and do not use cloud parcel ACLs.
        inrealm_gate::reset();
        ParcelIsolationConfig local_cfg = controller_.parcelFilter().config();
        local_cfg.hide_outside_objects = local_pack_hide_outside_;
        local_cfg.hide_outside_avatars = local_pack_hide_outside_;
        controller_.parcelFilter().setConfig(local_cfg);
        controller_.onParcelChanged(parcel_uuid, parcel_local_id, true, "Local: " + local_pack_title_);
        LL_INFOS("InRealm") << "Local InRealm scene active (id=" << local_pack_scene_id_
                            << "); skipping cloud query on parcel " << parcel_local_id
                            << " (" << region_name << ")." << LL_ENDL;
        return;
    }

    if (cloud_api_base_.empty())
    {
        inrealm_gate::reset();
        controller_.onParcelChanged(parcel_uuid, parcel_local_id, false, "");
        LL_INFOS("InRealm") << "Skipping InRealm scene fetch on parcel " << parcel_local_id
                            << " (" << region_name << "): InRealmCloudApiBase is empty."
                            << LL_ENDL;
        return;
    }

    // Keep the active scene/ocean visible while fetching the updated parcel state
    // so crossing parcel boundaries inside the same region never flickers or drops water.

    const std::string region_corner = corner_ss.str();
    // Reset the previous parcel's answer immediately; the fresh response decides.
    inrealm_gate::applyServerPermission(inrealm_authoring::ServerBuildPermission::Unknown, true);
    fetchParcelInstancesAsync(parcel_uuid);
    fetchParcelBuildPermissionAsync(parcel_uuid);
    const uint64_t lifecycle_generation = lifecycle_generation_;
    LLCoros::instance().launch(
        "InRealmRegionScenesCoro",
        [this, region_name, region_corner, parcel_uuid, parcel_local_id, lifecycle_generation]() {
            if (!isLifecycleCurrent(lifecycle_generation) || active_parcel_uuid_ != parcel_uuid) return;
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
    // Do not retain a previously approved scene ID while this parcel is re-resolved.
    active_scene_id_.clear();
    const uint64_t lifecycle_generation = lifecycle_generation_;
    std::string api_base = cloud_api_base_;
    while (!api_base.empty() && api_base.back() == '/') api_base.pop_back();

    if (gateway_token_.empty())
    {
        controller_.onSceneAssetLoadFailed("InRealm Cloud gateway credential is not configured");
        return;
    }

    // New delivery protocol: authenticate the region-presence handoff with the
    // gateway credential, then redeem its short-lived ticket through the API.
    boost::json::object presence_body;
    presence_body["region_name"] = region_name;
    presence_body["region_corner"] = region_corner;
    presence_body["avatar_id"] = self_avatar_id_.asString();
    const std::string presence_json = boost::json::serialize(presence_body);

    auto options = LLCore::HttpOptions::ptr_t(new LLCore::HttpOptions());
    options->setFollowRedirects(false);
    auto headers = LLCore::HttpHeaders::ptr_t(new LLCore::HttpHeaders());
    headers->append("X-InRealm-Gateway", gateway_token_);
    headers->append("Content-Type", "application/json");
    headers->append("Accept", "application/json");

    auto adapter = std::make_shared<LLCoreHttpUtil::HttpCoroutineAdapter>(
        "InRealmRegionPresence", LLCore::HttpRequest::DEFAULT_POLICY_ID);
    auto presence_request = LLCore::HttpRequest::ptr_t(new LLCore::HttpRequest());
    auto presence_payload = LLCore::BufferArray::ptr_t(new LLCore::BufferArray());
    presence_payload->append(presence_json.data(), presence_json.size());
    LLSD presence_result = adapter->postRawAndSuspend(
        presence_request, api_base + "/api/v1/sl/region-presence",
        presence_payload, options, headers);
    if (!isLifecycleCurrent(lifecycle_generation)) return;
    if (req_gen != parcel_request_generation_) return;

    LLSD presence_http = presence_result[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS];
    LLCore::HttpStatus presence_status =
        LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(presence_http);
    if (!presence_status)
    {
        controller_.onSceneAssetLoadFailed(
            "Cloud region-presence request failed (" + presence_status.toString() + ")");
        return;
    }

    const LLSD::Binary& presence_bin =
        presence_result[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_RAW].asBinary();
    const std::string presence_body_text(
        reinterpret_cast<const char*>(presence_bin.data()), presence_bin.size());
    std::string ticket;
    try
    {
        const boost::json::value presence_doc = boost::json::parse(presence_body_text);
        if (!presence_doc.is_object())
        {
            controller_.onSceneAssetLoadFailed("Invalid region-presence response");
            return;
        }
        const auto* url_value = presence_doc.as_object().if_contains("url");
        if (!url_value || !url_value->is_string())
        {
            controller_.onSceneAssetLoadFailed("region-presence response did not contain a preview URL");
            return;
        }
        const std::string preview_url(url_value->as_string().c_str(), url_value->as_string().size());
        const size_t slash = preview_url.find_last_of('/');
        if (slash == std::string::npos || slash + 1 >= preview_url.size())
        {
            controller_.onSceneAssetLoadFailed("Invalid preview ticket URL");
            return;
        }
        ticket = preview_url.substr(slash + 1);
        if (ticket.find_first_of("?#/\\\\") != std::string::npos)
        {
            controller_.onSceneAssetLoadFailed("Invalid preview ticket token");
            return;
        }
    }
    catch (const std::exception& ex)
    {
        controller_.onSceneAssetLoadFailed(std::string("Invalid region-presence JSON: ") + ex.what());
        return;
    }

    auto bootstrap_request = LLCore::HttpRequest::ptr_t(new LLCore::HttpRequest());
    auto bootstrap_headers = LLCore::HttpHeaders::ptr_t(new LLCore::HttpHeaders());
    bootstrap_headers->append("Accept", "application/json");
    LLSD bootstrap_result = adapter->getRawAndSuspend(
        bootstrap_request, api_base + "/api/v1/preview/" + ticket, options, bootstrap_headers);
    if (!isLifecycleCurrent(lifecycle_generation)) return;
    if (req_gen != parcel_request_generation_) return;

    LLSD bootstrap_http = bootstrap_result[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS];
    LLCore::HttpStatus bootstrap_status =
        LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(bootstrap_http);
    if (!bootstrap_status)
    {
        controller_.onSceneAssetLoadFailed(
            "Cloud preview bootstrap failed (" + bootstrap_status.toString() + ")");
        return;
    }

    const LLSD::Binary& raw_bin =
        bootstrap_result[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_RAW].asBinary();
    const std::string bootstrap_body(
        reinterpret_cast<const char*>(raw_bin.data()), raw_bin.size());
    std::string raw_body;
    try
    {
        const boost::json::value bootstrap_doc = boost::json::parse(bootstrap_body);
        if (!bootstrap_doc.is_object())
        {
            controller_.onSceneAssetLoadFailed("Invalid preview bootstrap JSON: expected object");
            return;
        }
        const auto& bootstrap = bootstrap_doc.as_object();
        const auto* manifest = bootstrap.if_contains("manifest");
        const auto* assets = bootstrap.if_contains("assets");
        if (!manifest || !manifest->is_object() || !assets || !assets->is_array())
        {
            controller_.onSceneAssetLoadFailed("Preview bootstrap is missing manifest or asset grants");
            return;
        }

        // Adapt the approved Cloud revision into the existing single-layer
        // application path. The preview bootstrap is already bound to the
        // server-approved revision; never fall back to an unapproved revision.
        const std::string approved_scene_id = json_get_string(bootstrap, "scene_id");
        const int approved_revision = json_get_int(bootstrap, "revision_number", 0);
        if (approved_scene_id.empty() || approved_revision < 1)
        {
            controller_.onSceneAssetLoadFailed("Preview bootstrap contains an invalid approved scene revision");
            return;
        }
        if (!isLifecycleCurrent(lifecycle_generation) || req_gen != parcel_request_generation_)
        {
            return;
        }
        active_scene_id_ = approved_scene_id;

        boost::json::object layer;
        layer["scene_id"] = approved_scene_id;
        layer["revision_number"] = approved_revision;
        layer["title"] = json_get_string(bootstrap, "title", "InRealm Scene");
        layer["anchor_position"] = boost::json::array{128.0, 128.0, 0.0};
        layer["hide_outside_parcel"] = true;
        layer["manifest"] = *manifest;
        layer["assets"] = *assets;
        boost::json::array layers;
        layers.emplace_back(std::move(layer));
        boost::json::object envelope;
        envelope["layers"] = std::move(layers);
        raw_body = boost::json::serialize(envelope);
    }
    catch (const std::exception& ex)
    {
        controller_.onSceneAssetLoadFailed(std::string("Invalid preview bootstrap JSON: ") + ex.what());
        return;
    }

    LL_INFOS("InRealm") << "Preview bootstrap HTTP OK bytes=" << raw_body.size()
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
        std::vector<FloorLayerInfo> new_floor_layers;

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

                // Per-layer visibility inputs (region-local coordinates):
                //  * explicit min_z / max_z when both are valid (authoritative),
                //  * else derived from this layer's loaded content below,
                //  * optional footprint_xy polygon (empty = active SL parcel shape).
                FloorLayerInfo fl;
                fl.anchor_z_region = anchor[2];
                fl.layer_radius_z = std::max(json_get_float(layer, "layer_radius_z", 30.0f), 1.0f);
                fl.audio_stream_url = json_get_string(layer, "audio_stream_url");

                bool explicit_z_valid = false;
                float explicit_min_z = 0.0f;
                float explicit_max_z = 0.0f;
                parseLayerVisibilityExtensions(layer, fl, explicit_z_valid, explicit_min_z, explicit_max_z);
                new_floor_layers.push_back(std::move(fl));

                // Auto-apply persisted shared env_settings so every visitor sees identical sky/ocean/aurora/filter!
                if (const auto* es = layer.if_contains("env_settings"); es && es->is_object() && !es->as_object().empty())
                {
                    applySharedEnvSettingsObject(es->as_object());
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
                const std::string layer_scene_id = json_get_string(layer, "scene_id");
                InRealmLayerContentBounds content_bounds;
                if (!loadDownloadedLayerAssets(
                        layer_scene_id,
                        json_get_int(layer, "revision_number", 1),
                        anchor,
                        manifest_str,
                        assets_str,
                        load_err,
                        &content_bounds))
                {
                    controller_.onSceneAssetLoadFailed(load_err);
                    return;
                }
                else
                {
                    // Publish this layer's own vertical range: explicit min_z/max_z,
                    // otherwise measured from the content just loaded (terrain range
                    // + skirt, water level, GLB model bounds) with build headroom.
                    if (!new_floor_layers.empty())
                    {
                        FloorLayerInfo& applied = new_floor_layers.back();
                        float derived_min = 0.0f;
                        float derived_max = 0.0f;
                        if (deriveLayerVerticalBounds(applied.anchor_z_region, applied.layer_radius_z,
                                                      explicit_z_valid, explicit_min_z, explicit_max_z,
                                                      content_bounds, derived_min, derived_max))
                        {
                            applied.has_z_bounds = true;
                            applied.min_z_region = derived_min;
                            applied.max_z_region = derived_max;
                        }
                        LL_INFOS("InRealm") << "Layer visibility range: parcel=" << parcel_uuid
                                            << " scene=" << layer_scene_id
                                            << " z=[" << applied.min_z_region << ", " << applied.max_z_region << "]"
                                            << " footprint=" << (applied.polygon_xy_region.empty() ? "parcel" : "polygon")
                                            << (explicit_z_valid ? " (explicit)" : " (derived)") << LL_ENDL;
                    }

                    bool ocean_enabled = true;
                    if (const auto* oe = layer.if_contains("ocean_enabled"); oe && oe->is_bool())
                    {
                        ocean_enabled = oe->as_bool();
                    }
                    std::string ground_type = json_get_string(layer, "ground_type", ocean_enabled ? "ocean" : "none");
                    LLStringUtil::toLower(ground_type);
                    if (ground_type != "ocean")
                    {
                        controller_.waterRenderer().removeWaterLayer(layer_scene_id);
                    }

                    if (ground_type == "grassland" || ground_type == "desert" || ground_type == "snow")
                    {
                        const int biome_id = (ground_type == "grassland") ? 1 : (ground_type == "desert" ? 2 : 3);
                        setInRealmGroundBiome(biome_id);

                        constexpr uint32_t kBg = 65;
                        TerrainLayerSpec bg;
                        bg.scene_id = "__ground_biome_surround__";
                        bg.revision_number = 1;
                        bg.anchor_position = {anchor[0], anchor[1], anchor[2] - 0.12f};
                        bg.size_meters = {1024.0f, 1024.0f};
                        bg.height_range_meters = {-2.5f, 3.5f};
                        bg.grid_width = kBg;
                        bg.grid_height = kBg;
                        bg.normalized_heights.resize(static_cast<size_t>(kBg) * kBg);
                        bg.splat_weights.resize(static_cast<size_t>(kBg) * kBg);
                        for (uint32_t gy = 0; gy < kBg; ++gy)
                        {
                            for (uint32_t gx = 0; gx < kBg; ++gx)
                            {
                                const float fx = static_cast<float>(gx) / static_cast<float>(kBg - 1) * 2.0f - 1.0f;
                                const float fy = static_cast<float>(gy) / static_cast<float>(kBg - 1) * 2.0f - 1.0f;
                                const float r = std::hypot(fx, fy);
                                // Keep flat near parcel center, gentle rolling hills/dunes further out
                                const float hill = std::clamp((r - 0.10f) * 1.4f, 0.0f, 1.0f)
                                    * (0.5f + 0.35f * std::sin(fx * 9.0f + fy * 5.0f) * std::cos(fy * 8.0f - fx * 4.0f));
                                const size_t idx = static_cast<size_t>(gy) * kBg + gx;
                                bg.normalized_heights[idx] = std::clamp(0.41f + hill * 0.42f, 0.0f, 1.0f);
                                if (biome_id == 1)      bg.splat_weights[idx] = {0.05f, 0.90f, 0.05f};
                                else if (biome_id == 2) bg.splat_weights[idx] = {0.92f, 0.02f, 0.06f};
                                else                    bg.splat_weights[idx] = {0.88f, 0.02f, 0.10f};
                            }
                        }
                        controller_.terrainRenderer().upsertLayer(bg);
                    }
                    else
                    {
                        setInRealmGroundBiome(0);
                        controller_.terrainRenderer().removeLayer("__ground_biome_surround__");
                    }
                }
            }
        }

        {
            std::lock_guard<std::mutex> lock(floorState().mtx);
            floorState().layers = std::move(new_floor_layers);
            rebuildVisibilitySnapshotLocked(floorState());
        }

        ParcelIsolationConfig cfg = controller_.parcelFilter().config();
        cfg.hide_outside_objects = hide_outside;
        cfg.hide_outside_avatars = hide_outside;
        controller_.parcelFilter().setConfig(cfg);

        LL_INFOS("InRealm") << "Applying parcel state: parcel=" << parcel_local_id
                            << " matched=" << found_matching_parcel
                            << " title=" << matched_title << LL_ENDL;
        controller_.onParcelChanged(parcel_uuid, parcel_local_id, found_matching_parcel, matched_title);
        if (found_matching_parcel && isAgentAvatarValid())
        {
            // Trigger clean BOM/baked texture composite on initial parcel entry so head/hands never stay unbaked
            gAgentAvatarp->forceBakeAllTextures(false);
        }

        // Auto-generate a 1:1 shape-conforming SL land overlay using InRealm's identical terrain texture!
        if (LLViewerRegion* cur_region = gAgent.getRegion())
        {
            float min_x = 0.0f, min_y = 0.0f, max_x = 256.0f, max_y = 256.0f;
            if (LLParcel* parcel = LLViewerParcelMgr::getInstance()->getAgentParcel())
            {
                const LLVector3& pmin = parcel->getAABBMin();
                const LLVector3& pmax = parcel->getAABBMax();
                if (pmax.mV[VX] > pmin.mV[VX] + 1.0f && pmax.mV[VY] > pmin.mV[VY] + 1.0f)
                {
                    min_x = std::clamp(pmin.mV[VX], 0.0f, 256.0f);
                    min_y = std::clamp(pmin.mV[VY], 0.0f, 256.0f);
                    max_x = std::clamp(pmax.mV[VX], 0.0f, 256.0f);
                    max_y = std::clamp(pmax.mV[VY], 0.0f, 256.0f);
                }
            }

            constexpr uint32_t kOverlayGrid = 65;
            const float size_x = std::max(max_x - min_x, 4.0f);
            const float size_y = std::max(max_y - min_y, 4.0f);
            const float center_x = 0.5f * (min_x + max_x);
            const float center_y = 0.5f * (min_y + max_y);
            const LLVector3 center_agent = cur_region->getPosAgentFromRegion(LLVector3(center_x, center_y, 0.0f));
            const float water_z = cur_region->getWaterHeight();

            std::vector<float> raw_z(static_cast<size_t>(kOverlayGrid) * kOverlayGrid, 0.0f);
            float z_min = 1e6f, z_max = -1e6f;
            LLSurface& land = cur_region->getLand();
            for (uint32_t gy = 0; gy < kOverlayGrid; ++gy)
            {
                const float ry = min_y + size_y * (static_cast<float>(gy) / static_cast<float>(kOverlayGrid - 1));
                for (uint32_t gx = 0; gx < kOverlayGrid; ++gx)
                {
                    const float rx = min_x + size_x * (static_cast<float>(gx) / static_cast<float>(kOverlayGrid - 1));
                    const float rz = land.resolveHeightRegion(rx, ry);
                    const float oz = rz + 0.06f; // +6cm clearance avoids Z-fighting with SL native terrain
                    raw_z[static_cast<size_t>(gy) * kOverlayGrid + gx] = oz;
                    z_min = std::min(z_min, oz);
                    z_max = std::max(z_max, oz);
                }
            }
            const float z_span = std::max(z_max - z_min, 0.01f);

            TerrainLayerSpec sl_overlay;
            sl_overlay.scene_id = "__sl_land_overlay__";
            sl_overlay.revision_number = 1;
            sl_overlay.anchor_position = {center_agent.mV[VX], center_agent.mV[VY], 0.0f};
            sl_overlay.size_meters = {size_x, size_y};
            sl_overlay.height_range_meters = {z_min, z_min + z_span};
            sl_overlay.grid_width = kOverlayGrid;
            sl_overlay.grid_height = kOverlayGrid;
            sl_overlay.normalized_heights.resize(raw_z.size());
            sl_overlay.splat_weights.resize(raw_z.size());

            const float step_x = size_x / static_cast<float>(kOverlayGrid - 1);
            const float step_y = size_y / static_cast<float>(kOverlayGrid - 1);
            for (uint32_t gy = 0; gy < kOverlayGrid; ++gy)
            {
                for (uint32_t gx = 0; gx < kOverlayGrid; ++gx)
                {
                    const size_t idx = static_cast<size_t>(gy) * kOverlayGrid + gx;
                    const float oz = raw_z[idx];
                    sl_overlay.normalized_heights[idx] = std::clamp((oz - z_min) / z_span, 0.0f, 1.0f);

                    const uint32_t xm = (gx > 0) ? gx - 1 : gx;
                    const uint32_t xp = (gx + 1 < kOverlayGrid) ? gx + 1 : gx;
                    const uint32_t ym = (gy > 0) ? gy - 1 : gy;
                    const uint32_t yp = (gy + 1 < kOverlayGrid) ? gy + 1 : gy;
                    const float dzdx = (raw_z[gy * kOverlayGrid + xp] - raw_z[gy * kOverlayGrid + xm]) / (static_cast<float>(xp - xm) * step_x);
                    const float dzdy = (raw_z[yp * kOverlayGrid + gx] - raw_z[ym * kOverlayGrid + gx]) / (static_cast<float>(yp - ym) * step_y);
                    const float slope = 1.0f - (1.0f / std::sqrt(1.0f + dzdx * dzdx + dzdy * dzdy));

                    const float h_above_water = oz - water_z;
                    const float rock_w = std::clamp((slope - 0.16f) * 4.5f + std::max(0.0f, h_above_water - 12.0f) * 0.12f, 0.0f, 1.0f);
                    const float sand_w = std::clamp((1.8f - h_above_water) * 0.55f, 0.0f, 1.0f) * (1.0f - rock_w);
                    const float grass_w = std::max(0.0f, 1.0f - rock_w - sand_w);
                    const float wsum = std::max(sand_w + grass_w + rock_w, 1e-5f);
                    sl_overlay.splat_weights[idx] = {sand_w / wsum, grass_w / wsum, rock_w / wsum};
                }
            }
            controller_.terrainRenderer().upsertLayer(sl_overlay);
            LL_INFOS("InRealm") << "Generated 1:1 SL land overlay: size=" << size_x << "x" << size_y
                                << "m, z=[" << z_min << "," << z_max << "]" << LL_ENDL;
        }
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
    std::string& out_error,
    InRealmLayerContentBounds* out_content_bounds,
    const std::string& local_asset_root)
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
        boost::json::object normalized_manifest;
        const boost::json::object& bootstrap_manifest = manifest_val.as_object();
        const boost::json::object* manifest_object = &bootstrap_manifest;
        if (json_get_int(bootstrap_manifest, "formatVersion", 1) == 2)
        {
            // Cloud Scene Pack v2 stores the terrain document under
            // sceneDocument. Keep the existing renderer contract internally.
            const auto* scene_document_value = bootstrap_manifest.if_contains("sceneDocument");
            if (!scene_document_value || !scene_document_value->is_object())
            {
                out_error = "Scene Pack v2 manifest is missing sceneDocument";
                return false;
            }
            const auto& scene_document = scene_document_value->as_object();
            const auto* terrain_value = scene_document.if_contains("terrain");
            if (!terrain_value || !terrain_value->is_object())
            {
                out_error = "Scene Pack v2 sceneDocument is missing terrain";
                return false;
            }
            normalized_manifest["terrain"] = *terrain_value;
            if (const auto* water_value = scene_document.if_contains("water"))
            {
                normalized_manifest["water"] = *water_value;
            }
            manifest_object = &normalized_manifest;
        }
        const auto& manifest = *manifest_object;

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

        // InRealm Local: bytes come from the installed offline pack directory
        // (already validated at import time; per-file limits still enforced).
        // Cloud: bytes come from signed, SHA-256 verified grants.
        const bool local_mode = !local_asset_root.empty();
        auto asset_available = [&](const std::string& path) -> bool
        {
            if (path.empty()) return false;
            if (local_mode) return true;
            return grants_by_path.find(path) != grants_by_path.end();
        };
        auto load_verified_asset = [&](const std::string& path,
                                       std::vector<uint8_t>& out_bytes,
                                       size_t max_bytes,
                                       std::string& err) -> bool
        {
            if (local_mode)
            {
                return readLocalPackAssetFile(local_asset_root, path, max_bytes, out_bytes, err);
            }
            auto git = grants_by_path.find(path);
            if (git == grants_by_path.end())
            {
                err = "missing asset grant for " + path;
                return false;
            }
            return InRealmAssetLoader::downloadAndVerifyGrant(git->second, out_bytes, err, max_bytes);
        };

        TerrainLayerSpec terrain;
        terrain.scene_id = scene_id;
        terrain.revision_number = revision_number;
        terrain.anchor_position = anchor_pos;
        terrain.enable_local_collision = false;

        if (const auto* t_val = manifest.if_contains("terrain"); t_val && t_val->is_object())
        {
            const auto& t = t_val->as_object();
            if (const auto* sz = t.if_contains("sizeMeters"); sz)
            {
                if (sz->is_array() && sz->as_array().size() == 2)
                {
                    const auto& arr = sz->as_array();
                    terrain.size_meters = {json_to_float(arr[0], 128.0f), json_to_float(arr[1], 128.0f)};
                }
                else if (sz->is_number())
                {
                    const float size = json_to_float(*sz, 256.0f);
                    terrain.size_meters = {size, size};
                }
            }
            if (const auto* hr = t.if_contains("heightRangeMeters"); hr && hr->is_array() && hr->as_array().size() == 2)
            {
                const auto& arr = hr->as_array();
                terrain.height_range_meters = {json_to_float(arr[0], -4.0f), json_to_float(arr[1], 28.0f)};
            }
            terrain.skirt_depth_meters = json_get_float(t, "skirtDepthMeters", 8.0f);

            const std::string hm_path = json_get_string(t, "heightmap");
            if (asset_available(hm_path))
            {
                std::vector<uint8_t> hm_bytes;
                if (!load_verified_asset(hm_path, hm_bytes, policy::kMaxHeightmapPngBytes, out_error))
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
            if (asset_available(sm_path))
            {
                std::vector<uint8_t> sm_bytes;
                if (!load_verified_asset(sm_path, sm_bytes, policy::kMaxSplatmapPngBytes, out_error))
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

        if (terrain.grid_width < 2 || terrain.grid_height < 2)
        {
            terrain.grid_width = 2;
            terrain.grid_height = 2;
            terrain.normalized_heights = {0.2f, 0.2f, 0.2f, 0.2f};
        }
        controller_.terrainRenderer().upsertLayer(terrain);
        if (out_content_bounds)
        {
            includeZRange(*out_content_bounds,
                          anchor_pos[2] + terrain.height_range_meters[0] - terrain.skirt_depth_meters,
                          anchor_pos[2] + terrain.height_range_meters[1]);
        }

        if (const auto* w_val = manifest.if_contains("water"); w_val && w_val->is_string())
        {
            const std::string water_path(w_val->as_string().c_str(), w_val->as_string().size());
            if (asset_available(water_path))
            {
                std::vector<uint8_t> w_bytes;
                if (!load_verified_asset(water_path, w_bytes, policy::kMaxWaterJsonBytes, out_error))
                {
                    return false;
                }
                WaterSystemSpec water_system;
                const std::string water_json_text(reinterpret_cast<const char*>(w_bytes.data()), w_bytes.size());
                if (!local_pack::parseWaterJson(water_json_text, water_system, out_error))
                {
                    out_error = "Invalid water.json: " + out_error;
                    return false;
                }
                controller_.waterRenderer().upsertWaterSystem(scene_id, anchor_pos, water_system);

                bool ocean_enabled = true;
                try
                {
                    const boost::json::value water_document = boost::json::parse(
                        std::string(reinterpret_cast<const char*>(w_bytes.data()), w_bytes.size()));
                    if (water_document.is_object())
                    {
                        const auto& water_object = water_document.as_object();
                        const boost::json::value* ocean_value = water_object.if_contains("ocean");
                        const boost::json::object* ocean_object =
                            (ocean_value && ocean_value->is_object()) ? &ocean_value->as_object() : &water_object;
                        if (const auto* enabled = ocean_object->if_contains("enabled"); enabled && enabled->is_bool())
                            ocean_enabled = enabled->as_bool();

                        // Local lake polygons and terrain-following river ribbons are
                        // rendered by the local water-system path below the ocean layer.
                        // Keep these fields recognized here for diagnostics without
                        // downgrading valid Scene Pack v2 water to ocean-only behavior.
                        const auto* lakes = water_object.if_contains("lakes");
                        const auto* streams = water_object.if_contains("streams");
                        if ((lakes && !lakes->is_array()) || (streams && !streams->is_array()))
                        {
                            out_error = "water.lakes and water.streams must be arrays";
                            return false;
                        }
                    }
                }
                catch (const std::exception& ex)
                {
                    out_error = std::string("Invalid water.json: ") + ex.what();
                    return false;
                }

                if (!ocean_enabled)
                {
                    controller_.waterRenderer().removeWaterLayer(scene_id);
                }
                else
                {
                    WaterLayerSpec water;
                    if (!InRealmAssetLoader::parseWaterJson(w_bytes, scene_id, anchor_pos, terrain.size_meters, water, out_error))
                    {
                        return false;
                    }
                    controller_.waterRenderer().upsertWaterLayer(water);
                    if (out_content_bounds)
                    {
                        const float water_level = water.anchor_position[2] + water.local_water_level_offset;
                        const float water_pad = std::fabs(water.wave_amplitude) + 0.5f;
                        includeZRange(*out_content_bounds, water_level - water_pad, water_level + water_pad);
                    }
                }
            }
        }

        // Load GLB models from formatVersion 1 manifests (content.models)
        scene_builder_.setAnchorPosition(anchor_pos);
        if (const auto* content_val = manifest.if_contains("content"); content_val && content_val->is_object())
        {
            const auto& content_obj = content_val->as_object();
            if (const auto* models_val = content_obj.if_contains("models"); models_val && models_val->is_array())
            {
                scene_builder_.clearCloudModels();
                for (const auto& m_val : models_val->as_array())
                {
                    if (!m_val.is_object()) continue;
                    const auto& m = m_val.as_object();
                    const std::string m_id = json_get_string(m, "id", "model");
                    const std::string m_name = json_get_string(m, "name", m_id);
                    const std::string m_asset = json_get_string(m, "asset");
                    if (!asset_available(m_asset)) continue;

                    std::vector<uint8_t> glb_bytes;
                    if (!load_verified_asset(m_asset, glb_bytes, policy::kMaxGlbBytes, out_error))
                    {
                        return false;
                    }
                    std::array<float, 3> pos{0.0f, 0.0f, 0.0f};
                    if (const auto* pa = m.if_contains("position"); pa && pa->is_array() && pa->as_array().size() == 3)
                    {
                        const auto& arr = pa->as_array();
                        pos = {json_to_float(arr[0], 0.0f), json_to_float(arr[1], 0.0f), json_to_float(arr[2], 0.0f)};
                    }
                    std::array<float, 4> quat{0.0f, 0.0f, 0.0f, 1.0f};
                    if (const auto* ra = m.if_contains("rotation"); ra && ra->is_array() && ra->as_array().size() == 4)
                    {
                        const auto& arr = ra->as_array();
                        quat = {json_to_float(arr[0], 0.0f), json_to_float(arr[1], 0.0f), json_to_float(arr[2], 0.0f), json_to_float(arr[3], 1.0f)};
                    }
                    std::array<float, 3> scl{1.0f, 1.0f, 1.0f};
                    if (const auto* sa = m.if_contains("scale"); sa && sa->is_array() && sa->as_array().size() == 3)
                    {
                        const auto& arr = sa->as_array();
                        scl = {json_to_float(arr[0], 1.0f), json_to_float(arr[1], 1.0f), json_to_float(arr[2], 1.0f)};
                    }
                    if (!scene_builder_.loadCloudModel(m_id, m_name, m_asset, glb_bytes, pos, quat, scl, out_error))
                    {
                        return false;
                    }
                }
            }
        }
        if (out_content_bounds)
        {
            std::array<float, 3> model_min{};
            std::array<float, 3> model_max{};
            if (scene_builder_.computeWorldBounds(model_min, model_max))
            {
                includeZRange(*out_content_bounds, model_min[2], model_max[2]);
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
    // HUD is screen-space UI and must never disappear during parcel resolution.
    if (obj->isHUDAttachment())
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
        return true;
    }

    int32_t obj_parcel_local_id = -1;
    LLViewerRegion* region = obj->getRegion();
    if (region)
    {
        const LLVector3 pos_region = obj->getPositionRegion();
        const LLVector3d pos_global = region->getPosGlobalFromRegion(pos_region);
        obj_parcel_local_id = getAgentParcelLocalIdAtGlobal(pos_global);

        if (!is_hud_or_attachment)
        {
            // Unified visibility policy: per-layer XY footprint + per-layer Z range.
            if (!isRegionPointVisibleInActiveLayers(pos_region.mV[VX], pos_region.mV[VY], pos_region.mV[VZ]))
            {
                return false;
            }
            // Accurate SL parcel shape (irregular / concave parcels) via the
            // parcel overlay bitmap; falls back to parcel local-id until ready.
            const ParcelIsolationConfig& pcfg = controller_.parcelFilter().config();
            if (pcfg.hide_outside_objects
                && !isGlobalPosInAgentParcelFootprint(pos_global, obj_parcel_local_id, pcfg.active_parcel_local_id))
            {
                return false;
            }
        }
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
    const ParcelIsolationConfig& pcfg = controller_.parcelFilter().config();
    if (!region || !agent_parcel ||
        (pcfg.active_parcel_uuid.empty() && pcfg.active_parcel_local_id < 0))
    {
        // Fail-closed in InRealmParcelMode until active parcel identity is resolved.
        return false;
    }

    const LLVector3 rmin = region->getPosRegionFromAgent(min_agent);
    const LLVector3 rmax = region->getPosRegionFromAgent(max_agent);
    const float obj_min_x = llmin(rmin.mV[VX], rmax.mV[VX]);
    const float obj_max_x = llmax(rmin.mV[VX], rmax.mV[VX]);
    const float obj_min_y = llmin(rmin.mV[VY], rmax.mV[VY]);
    const float obj_max_y = llmax(rmin.mV[VY], rmax.mV[VY]);
    const float obj_min_z = llmin(rmin.mV[VZ], rmax.mV[VZ]);
    const float obj_max_z = llmax(rmin.mV[VZ], rmax.mV[VZ]);

    // Unified visibility policy for bounds: per-layer Z range + footprint polygon.
    if (!isRegionBoundsVisibleInActiveLayers(obj_min_x, obj_min_y, obj_min_z, obj_max_x, obj_max_y, obj_max_z))
    {
        return false;
    }

    // Parcel footprint: probe the accurate SL parcel bitmap on a 3x3 grid over
    // the bounds; only fall back to the parcel AABB while the overlay is not ready.
    LLViewerParcelMgr* pm = LLViewerParcelMgr::getInstance();
    if (agentParcelOverlayReady(pm))
    {
        std::array<std::array<float, 2>, visibility::kRectProbeGrid * visibility::kRectProbeGrid> probes{};
        visibility::buildRectProbePoints(obj_min_x, obj_min_y, obj_max_x, obj_max_y, probes);
        const float probe_z = 0.5f * (obj_min_z + obj_max_z);
        for (const auto& probe : probes)
        {
            const LLVector3d probe_global = region->getPosGlobalFromRegion(
                LLVector3(probe[0], probe[1], probe_z));
            if (pm->inAgentParcel(probe_global))
            {
                return true;
            }
        }
        return false;
    }

    const LLVector3& pmin = agent_parcel->getAABBMin();
    const LLVector3& pmax = agent_parcel->getAABBMax();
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

    const LLVector3d avatar_global = avatar->getPositionGlobal();
    LLViewerRegion* region = gAgent.getRegion();
    const int32_t avatar_parcel_local_id = getAgentParcelLocalIdAtGlobal(avatar_global);
    if (region)
    {
        const LLVector3 avatar_region = region->getPosRegionFromGlobal(avatar_global);
        // Unified visibility policy: per-layer XY footprint + per-layer Z range.
        if (!isRegionPointVisibleInActiveLayers(avatar_region.mV[VX], avatar_region.mV[VY], avatar_region.mV[VZ]))
        {
            return false;
        }
        const ParcelIsolationConfig& pcfg = controller_.parcelFilter().config();
        if (pcfg.hide_outside_avatars
            && !isGlobalPosInAgentParcelFootprint(avatar_global, avatar_parcel_local_id, pcfg.active_parcel_local_id))
        {
            return false;
        }
    }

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
uniform float u_aurora_intensity;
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

    // Subtle Milky Way + Bright Twinkling 3D Starfield
    if (dir.z > 0.01 && u_star_density > 0.01)
    {
        float horizon_fade = smoothstep(0.01, 0.20, dir.z);
        float sky_darkness = clamp(1.35 - dot(u_zenith_color, vec3(0.3, 0.59, 0.11)) * 2.2, 0.0, 1.0);
        float star_vis = u_star_density * horizon_fade * sky_darkness;
        if (star_vis > 0.01)
        {
            float band = exp(-pow((dir.x * 0.65 - dir.y * 0.55 + dir.z * 0.45) * 3.0, 2.0));
            float band_noise = fbm(dir.xy * 4.2 + dir.zz * 2.0);
            sky += vec3(0.16, 0.22, 0.38) * band * band_noise * star_vis * 0.95;

            float thresh1 = mix(0.985, 0.895, clamp(u_star_density, 0.0, 1.0));
            float thresh2 = mix(0.990, 0.915, clamp(u_star_density, 0.0, 1.0));
            vec3 stars = starLayer(dir, 120.0, thresh1, u_time) * 1.95;
            stars += starLayer(dir, 230.0, thresh2, u_time * 1.15) * 1.25;
            sky += stars * star_vis;
        }
    }

    // Dynamic animated Aurora Borealis curtains using CONTINUOUS dir.xy (zero -pi/+pi seam!)
    if (dir.z > 0.005 && u_aurora_intensity > 0.01)
    {
        float t_au = u_time * 0.22;
        vec2 horiz_dir = normalize(dir.xy + vec2(1e-5, 0.0));
        vec3 aurora_col = vec3(0.0);
        for (int r = 0; r < 3; r++)
        {
            float fi = float(r);
            // Smooth 360-degree periodic wave via continuous unit circle coordinates (cos/sin)
            float wave = sin(horiz_dir.x * (2.4 + fi * 0.7) + horiz_dir.y * (1.8 - fi * 0.5) + t_au * (0.95 + fi * 0.20) + fi * 2.1) * 0.055
                       + sin(horiz_dir.x * (4.3 - fi * 0.6) - horiz_dir.y * (3.9 + fi * 0.5) - t_au * 0.75 + fi * 1.4) * 0.025;
            // Anchor ribbons right above the horizon (dir.z ~ 0.08 .. 0.22) so no looking up is needed!
            float band_center = 0.08 + fi * 0.065 + wave;
            float band_dist = dir.z - band_center;
            float curtain = (band_dist > 0.0)
                ? exp(-band_dist * (9.5 - fi * 1.2))
                : exp(band_dist * 34.0);
            // Seamless FBM sampled on continuous 2D projection of dir.xy (no atan seam!)
            float rays = fbm(horiz_dir * (3.6 + fi * 0.6) + vec2(t_au * 0.35 + fi * 2.3, dir.z * 3.8 - t_au * 0.22));
            float low_fade = smoothstep(0.005, 0.055, dir.z) * (1.0 - smoothstep(0.32, 0.58, dir.z));
            float band = curtain * smoothstep(0.26, 0.78, rays) * low_fade;
            vec3 band_tint = (r == 0)
                ? mix(vec3(0.08, 0.96, 0.58), vec3(0.08, 0.74, 0.96), smoothstep(0.06, 0.26, dir.z))
                : (r == 1)
                    ? mix(vec3(0.14, 0.88, 0.84), vec3(0.56, 0.28, 0.96), smoothstep(0.08, 0.32, dir.z))
                    : mix(vec3(0.45, 0.24, 0.94), vec3(0.94, 0.34, 0.76), smoothstep(0.06, 0.28, dir.z));
            aurora_col += band_tint * band;
        }
        sky += aurora_col * u_aurora_intensity * 0.72;
    }

    // Warm horizon scattering band toward the sun
    float sun_amt = max(dot(dir, sun_dir), 0.0);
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

    // 3. Procedural Lunar Disc (ONLY shown at dusk/night when sun is low/below horizon)
    if (sun_dir.z <= 0.04)
    {
        float moon_night_mix = 1.0 - smoothstep(-0.04, 0.04, sun_dir.z);
        float moon_above = smoothstep(0.02, 0.14, moon_dir.z) * moon_night_mix;
        float moon_cos = dot(dir, moon_dir);
        float moon_amt = max(moon_cos, 0.0);
        float moon_ang_radius = 0.052;
        float moon_sin_radius = sin(moon_ang_radius);
        float phase_brightness = 0.35 + 0.65 * sin(clamp(u_moon_phase, 0.0, 1.0) * 3.14159265);
        sky += vec3(0.76, 0.86, 1.0) * pow(moon_amt, 28.0) * 0.32 * phase_brightness * moon_above;
        if (moon_cos > cos(moon_ang_radius + 0.015) && dir.z > 0.0 && moon_above > 0.01)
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
                // Very soft, subtle lunar shading
                float maria = fbm(local_uv * 2.2 + vec2(3.1, 7.4));
                float craters = valueNoise(local_uv * 5.8 - vec2(1.7, 2.3));
                vec3 lunar_albedo = mix(vec3(0.78, 0.80, 0.84), vec3(0.92, 0.93, 0.95), smoothstep(0.28, 0.78, maria) * 0.70 + craters * 0.30);

                float phase_angle = (u_moon_phase - 0.5) * 6.2831853;
                vec3 phase_light_dir = normalize(vec3(sin(phase_angle), 0.14, cos(phase_angle)));
                float lit = smoothstep(-0.08, 0.16, dot(sphere_n, phase_light_dir));
                float edge_aa = smoothstep(1.0, 0.86, sqrt(r2));
                vec3 moon_final = mix(sky + lunar_albedo * 0.03, sky * 0.12 + lunar_albedo * 0.94, lit);
                sky = mix(sky, moon_final, edge_aa * moon_above);
            }
        }
    }

    // 4. Drifting multi-layer FBM clouds with dramatic churning black storm clouds at high density
    if (dir.z > 0.01 && u_cloud_density > 0.01)
    {
        float thickness = clamp(u_cloud_density, 0.0, 2.5);
        float storm_factor = smoothstep(1.05, 2.35, thickness);
        float cloud_speed = mix(1.0, 2.8, storm_factor);
        vec2 cloud_uv = dir.xy / (dir.z + 0.18) * mix(1.35, 1.05, storm_factor) + vec2(u_time * 0.016 * cloud_speed, u_time * 0.008 * cloud_speed);
        float c = fbm(cloud_uv);
        float c_detail = fbm(cloud_uv * 2.4 - vec2(u_time * 0.012 * cloud_speed, 0.0));
        float c_billow = fbm(cloud_uv * 1.45 + vec2(u_time * 0.028 * cloud_speed, -u_time * 0.018 * cloud_speed));
        float threshold_low = mix(0.50, -0.05, clamp(thickness * 0.52, 0.0, 1.0));
        float cloud_field = mix(c * 0.74 + c_detail * 0.26, c * 0.42 + c_detail * 0.22 + c_billow * 0.36, storm_factor);
        float cloud_mask = clamp(
            smoothstep(threshold_low, mix(0.78, 0.50, storm_factor), cloud_field) * smoothstep(0.01, 0.14, dir.z) * max(thickness, 0.0),
            0.0, 1.0
        );

        vec3 cloud_bright = mix(mix(vec3(0.84, 0.87, 0.90), u_horizon_color * 1.15, 0.25), u_sun_color * 0.92, pow(sun_amt, 4.0) * 0.55);
        vec3 cloud_shade  = mix(u_horizon_color * 0.72, u_zenith_color * 0.85, 0.45);
        // Dramatic dark rolling storm clouds at high Cloud Density
        cloud_bright = mix(cloud_bright, vec3(0.18, 0.21, 0.27), storm_factor);
        cloud_shade  = mix(cloud_shade,  vec3(0.02, 0.03, 0.06), storm_factor);
        float billow = mix(smoothstep(0.42, 0.76, c), smoothstep(0.22, 0.72, c_billow * 0.65 + c_detail * 0.35), storm_factor);
        vec3 cloud_col = mix(cloud_shade, cloud_bright, billow);
        float sky_dim = mix(1.0, 0.25, storm_factor * smoothstep(0.01, 0.22, dir.z));
        sky = mix(sky * sky_dim, cloud_col, cloud_mask * mix(0.82, 0.98, storm_factor));
    }

    // 5. Continuous horizon across dir.z = 0 (no step or darkening below horizon!)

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
    GLint u_aurora_intensity = -1;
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
    st.u_aurora_intensity = glGetUniformLocation(prog, "u_aurora_intensity");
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
    computeSunDirFromAngles(env.sun_elev, env.sun_azim_deg, sdir);
    float mdir[3];
    computeSunDirFromAngles(env.moon_elev, env.moon_azim_deg, mdir);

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
    glUniform1f(st.u_aurora_intensity, env.aurora_intensity);
    glUniform1f(st.u_moon_phase, env.moon_phase);

    glDrawElements(GL_TRIANGLES, st.index_count, GL_UNSIGNED_INT, nullptr);

    glBindVertexArray(static_cast<GLuint>(prev_vao));
    glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(prev_array_buf));
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLuint>(prev_elem_buf));
    glUseProgram(static_cast<GLuint>(prev_prog));
    gGL.setColorMask(true, true);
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
    gGL.setColorMask(true, true);
}

void InRealmSlHostBridge::renderWorldPass(double elapsed_seconds, const LLVector3& camera_pos_agent)
{
    flushPendingSystemTips();
    const bool active = (controller_.mode() == ViewerRenderMode::InRealmParcelMode);
    updateFloorStreamAudio(elapsed_seconds, active);

    // Standard SL mode must not render cached InRealm scene geometry. Keeping this
    // guard here also prevents stale parcel content from appearing after a manual exit.
    if (!active)
    {
        return;
    }

    std::array<float, 3> cam{camera_pos_agent.mV[VX], camera_pos_agent.mV[VY], camera_pos_agent.mV[VZ]};
    renderSkyPass(elapsed_seconds, camera_pos_agent);
    controller_.terrainRenderer().renderAllLayers(cam);
    scene_builder_.renderAll(cam);
}

void InRealmSlHostBridge::renderPostAlphaPass(double elapsed_seconds, const LLVector3& camera_pos_agent)
{
    if (controller_.mode() != ViewerRenderMode::InRealmParcelMode)
    {
        return;
    }
    std::array<float, 3> cam{camera_pos_agent.mV[VX], camera_pos_agent.mV[VY], camera_pos_agent.mV[VZ]};
    controller_.waterRenderer().renderWaterLayers(elapsed_seconds, cam, &controller_.terrainRenderer());
    renderWeatherParticles(elapsed_seconds, camera_pos_agent);
}


void InRealmSlHostBridge::copyParcelInstanceAsync(
    const std::string& source_instance_id,
    const std::string& local_item_id,
    const std::array<float, 3>& offset)
{
    if (!inrealm_gate::isCreatorModeActive())
    {
        scene_builder_.removeItemById(local_item_id);
        if (builder_updated_callback_) builder_updated_callback_();
        showSystemTipSafe("InRealm: copying scene objects requires Full Mode.");
        return;
    }
    if (active_parcel_uuid_.empty() || source_instance_id.empty() || local_item_id.empty()) return;
    std::string region_name, region_corner;
    if (!getCurrentViewerRegionContext(region_name, region_corner))
    {
        scene_builder_.removeItemById(local_item_id);
        if (builder_updated_callback_) builder_updated_callback_();
        return;
    }
    const auto identity_headers = buildSlIdentityHeaders();
    if (identity_headers.empty()) { scene_builder_.removeItemById(local_item_id); return; }
    std::string api_base = cloud_api_base_;
    while (!api_base.empty() && api_base.back() == '/') api_base.pop_back();
    const std::string parcel_uuid = active_parcel_uuid_;
    const uint64_t lifecycle_generation = lifecycle_generation_;
    const uint64_t parcel_generation = parcel_request_generation_;
    LLCoros::instance().launch("InRealmCopyParcelInstanceCoro",
        [this, api_base, parcel_uuid, source_instance_id, local_item_id, offset, region_name, region_corner, identity_headers, lifecycle_generation, parcel_generation]() {
            auto options = LLCore::HttpOptions::ptr_t(new LLCore::HttpOptions());
            options->setFollowRedirects(false);
            auto headers = LLCore::HttpHeaders::ptr_t(new LLCore::HttpHeaders());
            for (const auto& entry : identity_headers) headers->append(entry.first, entry.second);
            headers->append("Content-Type", "application/json");
            headers->append("Accept", "application/json");
            boost::json::object payload;
            payload["offset"] = boost::json::array{offset[0], offset[1], offset[2]};
            payload["region_name"] = region_name;
            payload["region_corner"] = region_corner;
            const std::string body_text = boost::json::serialize(payload);
            auto body = LLCore::BufferArray::ptr_t(new LLCore::BufferArray());
            body->append(body_text.data(), body_text.size());
            auto request = LLCore::HttpRequest::ptr_t(new LLCore::HttpRequest());
            auto adapter = std::make_shared<LLCoreHttpUtil::HttpCoroutineAdapter>(
                "InRealmCopyParcelInstance", LLCore::HttpRequest::DEFAULT_POLICY_ID);
            LLSD result = adapter->postRawAndSuspend(
                request,
                api_base + "/api/v1/inrealm/parcels/" + parcel_uuid + "/instances/" + source_instance_id + "/copy",
                body, options, headers);
            if (!isLifecycleCurrent(lifecycle_generation) || active_parcel_uuid_ != parcel_uuid
                || parcel_request_generation_ != parcel_generation) return;
            LLSD http_results = result[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS];
            LLCore::HttpStatus status = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(http_results);
            if (!status)
            {
                scene_builder_.removeItemById(local_item_id);
                if (builder_updated_callback_) builder_updated_callback_();
                LL_WARNS("InRealm") << "Persisting parcel copy failed: " << status.toString() << LL_ENDL;
                return;
            }
            const LLSD::Binary& raw = result[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_RAW].asBinary();
            try
            {
                const auto parsed = boost::json::parse(std::string(reinterpret_cast<const char*>(raw.data()), raw.size()));
                const auto* instance = parsed.is_object() ? parsed.as_object().if_contains("instance") : nullptr;
                const std::string cloud_id = instance && instance->is_object()
                    ? json_get_string(instance->as_object(), "id") : "";
                if (cloud_id.empty())
                {
                    scene_builder_.removeItemById(local_item_id);
                    if (builder_updated_callback_) builder_updated_callback_();
                    LL_WARNS("InRealm") << "Copy response did not contain persisted instance id" << LL_ENDL;
                    return;
                }
                scene_builder_.setCloudInstanceId(local_item_id, cloud_id);
                if (builder_updated_callback_) builder_updated_callback_();
            }
            catch (const std::exception& e)
            {
                scene_builder_.removeItemById(local_item_id);
                if (builder_updated_callback_) builder_updated_callback_();
                LL_WARNS("InRealm") << "Invalid parcel copy response: " << e.what() << LL_ENDL;
            }
        });
}

void InRealmSlHostBridge::updateParcelInstanceAsync(const SceneBuilderItem& item)
{
    if (!inrealm_gate::isCreatorModeActive())
    {
        if (!active_parcel_uuid_.empty()) fetchParcelInstancesAsync(active_parcel_uuid_);
        showSystemTipSafe("InRealm: editing scene objects requires Full Mode.");
        return;
    }
    if (active_parcel_uuid_.empty() || item.cloud_instance_id.empty()) return;
    std::string region_name, region_corner;
    if (!getCurrentViewerRegionContext(region_name, region_corner)) return;
    const auto identity_headers = buildSlIdentityHeaders();
    if (identity_headers.empty()) return;
    std::string api_base = cloud_api_base_;
    while (!api_base.empty() && api_base.back() == '/') api_base.pop_back();
    const std::string parcel_uuid = active_parcel_uuid_;
    const uint64_t lifecycle_generation = lifecycle_generation_;
    const uint64_t parcel_generation = parcel_request_generation_;
    LLCoros::instance().launch("InRealmUpdateParcelInstanceCoro",
        [this, api_base, parcel_uuid, item, region_name, region_corner, identity_headers, lifecycle_generation, parcel_generation]() {
            auto options = LLCore::HttpOptions::ptr_t(new LLCore::HttpOptions());
            options->setFollowRedirects(false);
            auto headers = LLCore::HttpHeaders::ptr_t(new LLCore::HttpHeaders());
            for (const auto& entry : identity_headers) headers->append(entry.first, entry.second);
            headers->append("Content-Type", "application/json");
            headers->append("Accept", "application/json");
            boost::json::object payload;
            payload["position"] = boost::json::array{item.position[0], item.position[1], item.position[2]};
            payload["rotation"] = boost::json::array{item.rotation_deg[0], item.rotation_deg[1], item.rotation_deg[2]};
            payload["scale"] = boost::json::array{item.scale[0], item.scale[1], item.scale[2]};
            payload["region_name"] = region_name;
            payload["region_corner"] = region_corner;
            const std::string body_text = boost::json::serialize(payload);
            auto body = LLCore::BufferArray::ptr_t(new LLCore::BufferArray());
            body->append(body_text.data(), body_text.size());
            auto request = LLCore::HttpRequest::ptr_t(new LLCore::HttpRequest());
            auto adapter = std::make_shared<LLCoreHttpUtil::HttpCoroutineAdapter>(
                "InRealmUpdateParcelInstance", LLCore::HttpRequest::DEFAULT_POLICY_ID);
            LLSD result = adapter->postRawAndSuspend(
                request,
                api_base + "/api/v1/inrealm/parcels/" + parcel_uuid + "/instances/" + item.cloud_instance_id + "/transform",
                body, options, headers);
            if (!isLifecycleCurrent(lifecycle_generation) || active_parcel_uuid_ != parcel_uuid
                || parcel_request_generation_ != parcel_generation) return;
            LLSD http_results = result[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS];
            LLCore::HttpStatus status = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(http_results);
            if (!status)
            {
                LL_WARNS("InRealm") << "Persisting parcel transform failed for " << item.cloud_instance_id
                                    << ": " << status.toString() << LL_ENDL;
            }
        });
}

void InRealmSlHostBridge::deleteParcelInstanceAsync(
    const std::string& local_item_id,
    const std::string& cloud_instance_id)
{
    if (!inrealm_gate::isCreatorModeActive())
    {
        showSystemTipSafe("InRealm: deleting scene objects requires Full Mode.");
        return;
    }
    if (active_parcel_uuid_.empty() || cloud_instance_id.empty()) return;
    std::string region_name, region_corner;
    if (!getCurrentViewerRegionContext(region_name, region_corner)) return;
    const auto identity_headers = buildSlIdentityHeaders();
    if (identity_headers.empty()) return;
    std::string api_base = cloud_api_base_;
    while (!api_base.empty() && api_base.back() == '/') api_base.pop_back();
    const std::string parcel_uuid = active_parcel_uuid_;
    const uint64_t lifecycle_generation = lifecycle_generation_;
    const uint64_t parcel_generation = parcel_request_generation_;
    LLCoros::instance().launch("InRealmDeleteParcelInstanceCoro",
        [this, api_base, parcel_uuid, local_item_id, cloud_instance_id, region_name, region_corner, identity_headers, lifecycle_generation, parcel_generation]() {
            auto options = LLCore::HttpOptions::ptr_t(new LLCore::HttpOptions());
            options->setFollowRedirects(false);
            auto headers = LLCore::HttpHeaders::ptr_t(new LLCore::HttpHeaders());
            for (const auto& entry : identity_headers) headers->append(entry.first, entry.second);
            auto adapter = std::make_shared<LLCoreHttpUtil::HttpCoroutineAdapter>(
                "InRealmDeleteParcelInstance", LLCore::HttpRequest::DEFAULT_POLICY_ID);
            auto request = LLCore::HttpRequest::ptr_t(new LLCore::HttpRequest());
            LLSD result = adapter->deleteAndSuspend(
                request,
                api_base + "/api/v1/inrealm/parcels/" + parcel_uuid + "/instances/" + cloud_instance_id
                    + "?region_name=" + LLURI::escape(region_name)
                    + "&region_corner=" + LLURI::escape(region_corner),
                options, headers);
            if (!isLifecycleCurrent(lifecycle_generation) || active_parcel_uuid_ != parcel_uuid
                || parcel_request_generation_ != parcel_generation) return;
            LLSD http_results = result[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS];
            LLCore::HttpStatus status = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(http_results);
            if (!status)
            {
                LL_WARNS("InRealm") << "Deleting parcel instance failed: " << status.toString() << LL_ENDL;
                return;
            }
            scene_builder_.removeItemById(local_item_id);
            if (builder_updated_callback_) builder_updated_callback_();
        });
}


std::vector<InRealmInventoryEntry> InRealmSlHostBridge::inventorySnapshot() const
{
    std::lock_guard<std::mutex> lock(inventory_mtx_);
    return inventory_items_;
}

void InRealmSlHostBridge::rezInventoryItemAsync(
    const std::string& inventory_item_id,
    const std::array<float, 3>& world_position)
{
    if (!inrealm_gate::isCreatorModeActive())
    {
        showSystemTipSafe("InRealm: placing inventory objects requires Full Mode.");
        return;
    }
    if (active_parcel_uuid_.empty() || inventory_item_id.empty()) return;
    std::string region_name, region_corner;
    if (!getCurrentViewerRegionContext(region_name, region_corner)) return;
    const auto identity_headers = buildSlIdentityHeaders();
    if (identity_headers.empty()) return;
    std::string api_base = cloud_api_base_;
    while (!api_base.empty() && api_base.back() == '/') api_base.pop_back();
    const std::string parcel_uuid = active_parcel_uuid_;
    const auto anchor = scene_builder_.anchorPosition();
    const uint64_t lifecycle_generation = lifecycle_generation_;
    const uint64_t parcel_generation = parcel_request_generation_;
    const std::array<float, 3> local_position{
        world_position[0] - anchor[0],
        world_position[1] - anchor[1],
        world_position[2] - anchor[2]
    };
    LLCoros::instance().launch("InRealmRezInventoryItemCoro",
        [this, api_base, parcel_uuid, inventory_item_id, local_position, region_name, region_corner, identity_headers, lifecycle_generation, parcel_generation]() {
            auto options = LLCore::HttpOptions::ptr_t(new LLCore::HttpOptions());
            options->setFollowRedirects(false);
            auto headers = LLCore::HttpHeaders::ptr_t(new LLCore::HttpHeaders());
            for (const auto& entry : identity_headers) headers->append(entry.first, entry.second);
            headers->append("Content-Type", "application/json");
            headers->append("Accept", "application/json");
            boost::json::object payload;
            payload["inventory_item_id"] = inventory_item_id;
            payload["position"] = boost::json::array{local_position[0], local_position[1], local_position[2]};
            payload["rotation"] = boost::json::array{0.0, 0.0, 0.0};
            payload["scale"] = boost::json::array{1.0, 1.0, 1.0};
            payload["region_name"] = region_name;
            payload["region_corner"] = region_corner;
            const std::string body_text = boost::json::serialize(payload);
            auto body = LLCore::BufferArray::ptr_t(new LLCore::BufferArray());
            body->append(body_text.data(), body_text.size());
            auto request = LLCore::HttpRequest::ptr_t(new LLCore::HttpRequest());
            auto adapter = std::make_shared<LLCoreHttpUtil::HttpCoroutineAdapter>(
                "InRealmRezInventoryItem", LLCore::HttpRequest::DEFAULT_POLICY_ID);
            LLSD result = adapter->postRawAndSuspend(
                request, api_base + "/api/v1/inrealm/parcels/" + parcel_uuid + "/instances",
                body, options, headers);
            if (!isLifecycleCurrent(lifecycle_generation) || active_parcel_uuid_ != parcel_uuid
                || parcel_request_generation_ != parcel_generation) return;
            LLSD http_results = result[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS];
            LLCore::HttpStatus status = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(http_results);
            if (!status)
            {
                LL_WARNS("InRealm") << "Rez from InRealm Inventory failed: " << status.toString() << LL_ENDL;
                return;
            }
            fetchParcelInstancesAsync(parcel_uuid);
            fetchInventoryAsync();
        });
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
    const std::string live_viewer_session = gSavedSettings.getString("InRealmViewerSessionToken");
    // Changing the API base changes the authority that must validate this
    // bearer token; never carry a verified flag across API-origin changes.
    const bool verification_target_changed =
        (live_api != cloud_api_base_) || (live_viewer_session != viewer_session_token_);
    const bool config_changed = verification_target_changed || (live_token != gateway_token_);
    cloud_api_base_ = live_api;
    gateway_token_ = live_token;
    viewer_session_token_ = live_viewer_session;
    if (verification_target_changed)
    {
        viewer_session_warning_shown_ = false;
        verifyViewerSessionAsync();
    }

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

// ============================================================================
// InRealm Local: offline ".inrealm" scene packages
// ============================================================================

std::string InRealmSlHostBridge::localSceneLibraryRoot() const
{
    if (!gDirUtilp)
    {
        return std::string();
    }
    const std::filesystem::path root =
        std::filesystem::path(gDirUtilp->getExpandedFilename(LL_PATH_USER_SETTINGS, "inrealm_local_scenes"));
    return root.lexically_normal().string();
}

void InRealmSlHostBridge::clearLocalScenePackState()
{
    active_scene_id_.clear();
    local_pack_active_ = false;
    local_pack_hide_outside_ = true;
    local_pack_scene_id_.clear();
    local_pack_title_.clear();
    local_pack_dir_.clear();
}

std::string InRealmSlHostBridge::describeLocalSceneLibrary() const
{
    std::vector<local_pack::LocalSceneEntry> entries;
    local_pack::listInstalledScenes(localSceneLibraryRoot(), entries);
    if (entries.empty())
    {
        return "Local InRealm scenes: none installed. Use /inrealm local import <file.inrealm> or Build > Open Local InRealm Scene...";
    }
    std::ostringstream ss;
    ss << "Local InRealm scenes (" << entries.size() << "):";
    for (size_t i = 0; i < entries.size(); ++i)
    {
        const local_pack::LocalSceneEntry& e = entries[i];
        ss << (i == 0 ? " " : "; ") << e.scene_id << " (" << e.title << ", "
           << e.asset_count << " assets, " << (e.total_asset_bytes / 1024) << " KiB)";
        if (local_pack_active_ && local_pack_scene_id_ == e.scene_id)
        {
            ss << " [ACTIVE]";
        }
    }
    return ss.str();
}

bool InRealmSlHostBridge::importLocalScenePackFile(const std::string& pack_path, std::string& out_message)
{
    if (pack_path.empty())
    {
        out_message = "InRealm Local: no .inrealm pack path given.";
        return false;
    }
    const std::string library_root = localSceneLibraryRoot();
    if (library_root.empty())
    {
        out_message = "InRealm Local: local scene library directory is unavailable (no user settings dir).";
        return false;
    }
    local_pack::LocalSceneEntry entry;
    bool replaced = false;
    std::string err;
    if (!local_pack::installPack(pack_path, library_root, entry, &replaced, err))
    {
        out_message = "InRealm Local: import failed (" + err + "). Existing library unchanged.";
        return false;
    }
    bool reload_failed = false;
    if (local_pack_active_ && local_pack_scene_id_ == entry.scene_id)
    {
        std::string reload_err;
        if (!loadLocalSceneEntry(entry, reload_err))
        {
            reload_failed = true;
            out_message = "InRealm Local: pack replaced '" + entry.scene_id + "' but reloading it failed (" + reload_err + ").";
        }
    }
    if (!reload_failed)
    {
        out_message = std::string("InRealm Local: ") + (replaced ? "updated" : "imported") + " scene '"
                    + entry.title + "' (" + entry.scene_id + ", " + std::to_string(entry.asset_count)
                    + " assets, " + std::to_string(entry.total_asset_bytes / 1024) + " KiB).";
        if (local_pack_active_ && local_pack_scene_id_ == entry.scene_id)
        {
            out_message += " Active scene reloaded from the new revision.";
        }
    }
    LL_INFOS("InRealm") << out_message << LL_ENDL;
    return !reload_failed;
}

bool InRealmSlHostBridge::removeInstalledLocalScene(const std::string& scene_id, std::string& out_message)
{
    if (scene_id.empty())
    {
        out_message = "InRealm Local: missing scene id. Usage: /inrealm local remove <scene_id>";
        return false;
    }
    if (local_pack_active_ && local_pack_scene_id_ == scene_id)
    {
        // Leave InRealm mode first so no renderer references files about to be deleted.
        closeLocalScenePack();
    }
    std::string err;
    if (!local_pack::removeInstalledScene(localSceneLibraryRoot(), scene_id, err))
    {
        out_message = "InRealm Local: could not remove '" + scene_id + "' (" + err + ").";
        return false;
    }
    out_message = "InRealm Local: removed scene '" + scene_id + "' from the local library.";
    return true;
}

bool InRealmSlHostBridge::openLocalScenePackFile(const std::string& pack_path)
{
    if (pack_path.empty())
    {
        showSystemTipSafe("InRealm Local: no .inrealm pack file selected.");
        return false;
    }
    const std::string library_root = localSceneLibraryRoot();
    local_pack::LocalSceneEntry entry;
    bool replaced = false;
    std::string err;
    if (!local_pack::installPack(pack_path, library_root, entry, &replaced, err))
    {
        showSystemTipSafe("InRealm Local: cannot open pack - " + err);
        LL_WARNS("InRealm") << "Local pack open failed: " << err << " path=" << pack_path << LL_ENDL;
        return false;
    }
    if (!loadLocalSceneEntry(entry, err))
    {
        showSystemTipSafe("InRealm Local: scene '" + entry.title + "' failed to load - " + err);
        LL_WARNS("InRealm") << "Local pack load failed: " << err << " dir=" << entry.directory << LL_ENDL;
        return false;
    }
    showSystemTipSafe(std::string("InRealm Local: ") + (replaced ? "updated and opened" : "opened")
                      + " '" + entry.title + "' (" + entry.scene_id + "), offline.");
    return true;
}

bool InRealmSlHostBridge::openInstalledLocalScene(const std::string& scene_id)
{
    const std::string library_root = localSceneLibraryRoot();
    local_pack::LocalSceneEntry entry;
    if (scene_id.empty() || !local_pack::findInstalledScene(library_root, scene_id, entry))
    {
        showSystemTipSafe("InRealm Local: scene '" + scene_id + "' is not in the local library. " + describeLocalSceneLibrary());
        return false;
    }
    std::string err;
    bool was_active = local_pack_active_ && local_pack_scene_id_ == entry.scene_id;
    if (!loadLocalSceneEntry(entry, err))
    {
        showSystemTipSafe("InRealm Local: scene '" + entry.title + "' failed to load - " + err);
        return false;
    }
    showSystemTipSafe(std::string("InRealm Local: ") + (was_active ? "reloaded" : "opened") + " '"
                      + entry.title + "' (" + entry.scene_id + "), offline.");
    return true;
}

bool InRealmSlHostBridge::loadLocalSceneEntry(const local_pack::LocalSceneEntry& entry, std::string& out_error)
{
    out_error.clear();
    LLViewerRegion* region = gAgent.getRegion();
    LLParcel* parcel = LLViewerParcelMgr::getInstance()->getAgentParcel();
    if (!region || !parcel)
    {
        out_error = "not connected to a region/parcel";
        return false;
    }

    std::string manifest_json;
    if (!local_pack::readInstalledManifest(entry, manifest_json, out_error))
    {
        return false;
    }
    boost::json::object manifest_obj;
    try
    {
        boost::json::value parsed = boost::json::parse(manifest_json);
        if (!parsed.is_object())
        {
            out_error = "local scene manifest is not a JSON object";
            return false;
        }
        manifest_obj = parsed.as_object();
    }
    catch (const std::exception& ex)
    {
        out_error = std::string("local scene manifest JSON error: ") + ex.what();
        return false;
    }

    // Anchor: parcel centre in region-local XY (fallback: agent position), region water height as Z.
    float anchor_x = 128.0f;
    float anchor_y = 128.0f;
    if (LLParcel* active_parcel = parcel)
    {
        const LLVector3& pmin = active_parcel->getAABBMin();
        const LLVector3& pmax = active_parcel->getAABBMax();
        if (pmax.mV[VX] > pmin.mV[VX] && pmax.mV[VY] > pmin.mV[VY])
        {
            anchor_x = 0.5f * (pmin.mV[VX] + pmax.mV[VX]);
            anchor_y = 0.5f * (pmin.mV[VY] + pmax.mV[VY]);
        }
        else
        {
            const LLVector3 agent_region = region->getPosRegionFromGlobal(gAgent.getPositionGlobal());
            anchor_x = agent_region.mV[VX];
            anchor_y = agent_region.mV[VY];
        }
    }
    anchor_x = std::clamp(anchor_x, 0.0f, 256.0f);
    anchor_y = std::clamp(anchor_y, 0.0f, 256.0f);
    const float anchor_z_region = region->getWaterHeight();
    std::array<float, 3> anchor_region{anchor_x, anchor_y, anchor_z_region};
    const LLVector3 anchor_agent = region->getPosAgentFromRegion(LLVector3(anchor_x, anchor_y, anchor_z_region));
    std::array<float, 3> anchor{anchor_agent.mV[VX], anchor_agent.mV[VY], anchor_agent.mV[VZ]};

    boost::json::array assets_arr;
    for (const auto& a : entry.assets)
    {
        boost::json::object o;
        o["path"] = a.path;
        o["sha256"] = "";
        o["url"] = "";
        o["media_type"] = "";
        assets_arr.push_back(std::move(o));
    }
    const std::string assets_str = boost::json::serialize(assets_arr);

    // Cancel any in-flight cloud parcel response so it cannot overwrite the local scene.
    ++parcel_request_generation_;

    // Tear down previous scene content (cloud or earlier local revision).
    controller_.terrainRenderer().clearAll();
    controller_.waterRenderer().clearAll();
    clearFloorVisibilityState();

    InRealmLayerContentBounds content_bounds;
    if (!loadDownloadedLayerAssets(
            entry.scene_id,
            1,
            anchor,
            manifest_json,
            assets_str,
            out_error,
            &content_bounds,
            entry.directory))
    {
        // Do not leave a half-loaded local scene behind.
        controller_.terrainRenderer().clearAll();
        controller_.waterRenderer().clearAll();
        scene_builder_.clearCloudModels();
        clearFloorVisibilityState();
        clearLocalScenePackState();
        return false;
    }

    // Optional manifest-root layer fields (same semantics as cloud layer objects).
    const bool hide_outside = json_get_bool(manifest_obj, "hide_outside_parcel", true);
    if (const auto* oe = manifest_obj.if_contains("ocean_enabled"); oe && oe->is_bool() && !oe->as_bool())
    {
        controller_.waterRenderer().removeWaterLayer(entry.scene_id);
        setInRealmGroundBiome(0);
    }
    if (const auto* es = manifest_obj.if_contains("env_settings"); es && es->is_object() && !es->as_object().empty())
    {
        applySharedEnvSettingsObject(es->as_object());
    }

    FloorLayerInfo fl;
    fl.anchor_z_region = anchor_z_region;
    fl.layer_radius_z = std::max(json_get_float(manifest_obj, "layer_radius_z", 30.0f), 1.0f);
    fl.audio_stream_url = json_get_string(manifest_obj, "audio_stream_url");
    bool explicit_z_valid = false;
    float explicit_min_z = 0.0f;
    float explicit_max_z = 0.0f;
    parseLayerVisibilityExtensions(manifest_obj, fl, explicit_z_valid, explicit_min_z, explicit_max_z);
    float derived_min = 0.0f;
    float derived_max = 0.0f;
    if (deriveLayerVerticalBounds(fl.anchor_z_region, fl.layer_radius_z,
                                  explicit_z_valid, explicit_min_z, explicit_max_z,
                                  content_bounds, derived_min, derived_max))
    {
        fl.has_z_bounds = true;
        fl.min_z_region = derived_min;
        fl.max_z_region = derived_max;
    }
    {
        std::lock_guard<std::mutex> lock(floorState().mtx);
        floorState().layers.clear();
        floorState().layers.push_back(fl);
        rebuildVisibilitySnapshotLocked(floorState());
    }

    ParcelIsolationConfig cfg = controller_.parcelFilter().config();
    cfg.hide_outside_objects = hide_outside;
    cfg.hide_outside_avatars = hide_outside;
    controller_.parcelFilter().setConfig(cfg);

    const std::string parcel_uuid = parcel->getID().asString();
    const int32_t parcel_local_id = parcel->getLocalID();
    active_parcel_uuid_ = parcel_uuid;

    // Reset parcel-scoped manual opt-out, then mark this parcel as having an active
    // InRealm scene (title prefixed "Local:") so the viewer enters InRealm mode.
    controller_.onParcelChanged("", -1, false, "");
    controller_.onParcelChanged(parcel_uuid, parcel_local_id, true, "Local: " + entry.title);
    if (isAgentAvatarValid())
    {
        gAgentAvatarp->forceBakeAllTextures(false);
    }

    local_pack_active_ = true;
    local_pack_hide_outside_ = hide_outside;
    local_pack_scene_id_ = entry.scene_id;
    local_pack_title_ = entry.title;
    local_pack_dir_ = entry.directory;

    LL_INFOS("InRealm") << "Opened local InRealm scene pack id=" << entry.scene_id
                        << " title=" << entry.title
                        << " dir=" << entry.directory
                        << " anchor_region=(" << anchor_region[0] << ", " << anchor_region[1] << ", " << anchor_region[2] << ")"
                        << " z=[" << (fl.has_z_bounds ? fl.min_z_region : 0.0f) << ", " << (fl.has_z_bounds ? fl.max_z_region : 0.0f) << "]"
                        << " footprint=" << (fl.polygon_xy_region.empty() ? "parcel" : "polygon")
                        << " hide_outside=" << (hide_outside ? "true" : "false") << LL_ENDL;
    return true;
}

std::string InRealmSlHostBridge::defaultLocalExportDirectory() const
{
    if (!gDirUtilp)
    {
        return std::string();
    }
    const std::filesystem::path dir =
        std::filesystem::path(gDirUtilp->getExpandedFilename(LL_PATH_USER_SETTINGS, "inrealm_exports"));
    return dir.lexically_normal().string();
}

bool InRealmSlHostBridge::exportLocalScenePackToFile(const std::string& title, const std::string& out_path, std::string& out_message)
{
    out_message.clear();
    if (!inrealm_gate::isCreatorModeActive())
    {
        out_message = "Local InRealm export requires Full Mode (Player Mode is read-only).";
        showSystemTipSafe("InRealm Local: " + out_message);
        return false;
    }
    std::string clean_title = title;
    while (!clean_title.empty() && (clean_title.front() == ' ' || clean_title.front() == '\t')) clean_title.erase(clean_title.begin());
    while (!clean_title.empty() && (clean_title.back() == ' ' || clean_title.back() == '\t')) clean_title.pop_back();
    if (clean_title.empty())
    {
        LLViewerRegion* region = gAgent.getRegion();
        clean_title = region ? (region->getName() + " Scene") : "Untitled Scene";
    }
    std::string path = out_path;
    while (!path.empty() && (path.front() == ' ' || path.front() == '\t')) path.erase(path.begin());
    while (!path.empty() && (path.back() == ' ' || path.back() == '\t' || path.back() == '\r' || path.back() == '\n')) path.pop_back();
    if (path.empty())
    {
        out_message = "export path is empty.";
        showSystemTipSafe("InRealm Local: " + out_message);
        return false;
    }
    std::string lower_path = path;
    LLStringUtil::toLower(lower_path);
    if (!LLStringUtil::endsWith(lower_path, ".inrealm"))
    {
        path += ".inrealm";
    }
    std::string err;
    if (!scene_builder_.exportLocalPack(clean_title, path, err))
    {
        out_message = "local export failed: " + err;
        showSystemTipSafe("InRealm Local: " + out_message);
        LL_WARNS("InRealm") << "Local export failed: " << err << " path=" << path << LL_ENDL;
        return false;
    }
    const std::string scene_id = InRealmSceneBuilder::localPackSceneIdForTitle(clean_title);
    out_message = "exported local scene '" + clean_title + "' (" + scene_id + ") -> " + path
                + " | open offline: World > Open Local InRealm Scene... or /inrealm local open " + path;
    showSystemTipSafe("InRealm Local: saved " + path);
    LL_INFOS("InRealm") << "Local export OK: " << out_message << LL_ENDL;
    return true;
}

void InRealmSlHostBridge::submitCurrentSceneForReview(const std::string& title)
{
    if (!inrealm_gate::isCreatorModeActive())
    {
        showSystemTipSafe("InRealm: submitting a scene for InRealm admin review requires Full Mode (Player Mode is read-only).");
        return;
    }
    std::string clean_title = title;
    while (!clean_title.empty() && (clean_title.front() == ' ' || clean_title.front() == '\t')) clean_title.erase(clean_title.begin());
    while (!clean_title.empty() && (clean_title.back() == ' ' || clean_title.back() == '\t')) clean_title.pop_back();
    LLViewerRegion* region = gAgent.getRegion();
    if (clean_title.empty() && region)
    {
        clean_title = region->getName() + " Scene";
    }
    const std::string api_base = scene_pack::normalizeApiBase(gSavedSettings.getString("InRealmCloudApiBase"));
    const std::string owner_key = gSavedSettings.getString("InRealmOwnerApiKey");
    // Surfaces success only after backend confirms PATCH + revision + admin-review submission + GET verification.
    scene_builder_.saveAndSubmitForReviewAsync(
        api_base, owner_key, clean_title,
        [](bool ok, const std::string& msg) {
            (void)ok;
            showSystemTipSafe("InRealm: " + msg);
        });
}

bool InRealmSlHostBridge::closeLocalScenePack()
{
    if (!local_pack_active_)
    {
        showSystemTipSafe("InRealm Local: no local scene is currently active.");
        return false;
    }
    const std::string closed_title = local_pack_title_;
    const std::string closed_id = local_pack_scene_id_;
    ++parcel_request_generation_;
    clearLocalScenePackState();
    controller_.terrainRenderer().clearAll();
    controller_.waterRenderer().clearAll();
    scene_builder_.clearCloudModels();
    clearFloorVisibilityState();
    controller_.onParcelChanged("", -1, false, "");
    // Restore cloud scene for this parcel if configured, else standard SL state.
    onAgentParcelChanged();
    showSystemTipSafe("InRealm Local: closed '" + closed_title + "' (" + closed_id + "). Parcel state restored.");
    LL_INFOS("InRealm") << "Closed local InRealm scene pack id=" << closed_id << LL_ENDL;
    return true;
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
    // Ensure bridge runtime state is initialized for local commands even before first frame tick.
    ensureRuntimeInitialized();

    // Local live water/sky/filter tuning commands (SILENT instant effect — no toast spam!)
    {
        std::istringstream iss(command_payload);
        std::string verb;
        iss >> verb;
        std::string lower_verb = verb;
        LLStringUtil::toLower(lower_verb);

        if (lower_verb == "local" || verb == "本地")
        {
            std::string sub;
            iss >> sub;
            LLStringUtil::toLower(sub);
            std::string rest;
            std::getline(iss, rest);
            while (!rest.empty() && (rest.front() == ' ' || rest.front() == '\t')) rest.erase(rest.begin());
            while (!rest.empty() && (rest.back() == ' ' || rest.back() == '\t' || rest.back() == '\r')) rest.pop_back();
            const std::string kLocalUsage =
                "InRealm Local: /inrealm local list | import <pack.inrealm> | open <scene_id|pack.inrealm> | close | remove <scene_id>";
            if (sub.empty() || sub == "list" || sub == "status" || sub == "help" || sub == "?")
            {
                showSystemTipSafe(describeLocalSceneLibrary() + " | " + kLocalUsage);
                return true;
            }
            if (sub == "import")
            {
                if (rest.empty()) { showSystemTipSafe("Usage: /inrealm local import <path-to-pack.inrealm>"); return true; }
                std::string msg;
                importLocalScenePackFile(rest, msg);
                showSystemTipSafe(msg);
                return true;
            }
            if (sub == "open")
            {
                if (rest.empty()) { showSystemTipSafe("Usage: /inrealm local open <scene_id|path-to-pack.inrealm>"); return true; }
                std::string lower_rest = rest;
                LLStringUtil::toLower(lower_rest);
                if (LLStringUtil::endsWith(lower_rest, ".inrealm"))
                {
                    openLocalScenePackFile(rest);
                }
                else
                {
                    openInstalledLocalScene(rest);
                }
                return true;
            }
            if (sub == "close" || sub == "exit" || sub == "off" || sub == "stop")
            {
                closeLocalScenePack();
                return true;
            }
            if (sub == "remove" || sub == "delete" || sub == "uninstall")
            {
                std::string msg;
                removeInstalledLocalScene(rest, msg);
                showSystemTipSafe(msg);
                return true;
            }
            showSystemTipSafe(kLocalUsage);
            return true;
        }

        float val = 0.0f;
        if (lower_verb == "cleanfeed" || lower_verb == "clean")
        {
            std::string sub;
            iss >> sub;
            LLStringUtil::toLower(sub);
            auto& cf = hybridworld::companion::InRealmCleanFeedRuntime::instance();
            if (sub == "off" || sub == "stop")
            {
                if (cf.exitCleanFeed()) showSystemTipSafe("Clean Feed exited: desktop UI and render settings restored.");
                else showSystemTipSafe("Clean Feed exit failed: recovery marker kept for retry/startup recovery.");
                return true;
            }
            if (sub == "quality")
            {
                std::string q;
                iss >> q;
                bool q_ok = false;
                const auto p_enum = hybridworld::companion::policy::cleanFeedPresetFromString(q, &q_ok);
                if (q_ok && cf.setQualityPreset(p_enum)) showSystemTipSafe("Clean Feed render divisor updated.");
                else showSystemTipSafe("Usage: /inrealm cleanfeed quality <480p24|540p30|720p30>");
                return true;
            }
            if (sub == "on" || sub == "start")
            {
                std::string q = "480p24";
                iss >> q;
                bool q_ok = false;
                const auto p_enum = hybridworld::companion::policy::cleanFeedPresetFromString(q, &q_ok);
                if (!q_ok) { showSystemTipSafe("Usage: /inrealm cleanfeed on <480p24|540p30|720p30>"); return true; }
                if (cf.enterCleanFeed(p_enum)) showSystemTipSafe("Clean Feed active (recovery snapshot persisted before hiding UI).");
                else showSystemTipSafe("Clean Feed could not start; desktop unchanged.");
                return true;
            }
            showSystemTipSafe(std::string("Clean Feed ") + cf.statusSummary() + " | /inrealm cleanfeed on|off|quality");
            return true;
        }

        if (lower_verb == "stream")
        {
            std::string sub;
            iss >> sub;
            LLStringUtil::toLower(sub);
            auto& sidecar_host = hybridworld::companion::InRealmSidecarHost::instance();

            if (sub == "off" || sub == "stop")
            {
                sidecar_host.stop();
                hybridworld::companion::InRealmCleanFeedRuntime::instance().exitCleanFeed();
                showSystemTipSafe("InRealm stream Sidecar stopping (local control returning to DesktopLocal).");
                return true;
            }
            if (sub == "status" || sub.empty())
            {
                std::string status = std::string("InRealm stream Sidecar: ") + sidecar_host.statusSummary();
                const std::string watch_url = sidecar_host.watchUrl();
                if (!watch_url.empty())
                {
                    status += " | Watch link: " + watch_url;
                }
                showSystemTipSafe(status);
                return true;
            }
            if (sub == "on" || sub == "start")
            {
                std::string word;
                std::string words;
                while (iss >> word) { words += " " + word; }

                // Prefer packaged Sidecar bundled next to the Viewer executable (`<exe_dir>/sidecar/`),
                // then source-tree relative paths (dev builds). A frozen `inrealm-stream-sidecar(.exe)`
                // executable is preferred over the Python script (no system Python needed).
                std::string exe_dir = gDirUtilp ? gDirUtilp->getExecutableDir() : std::string();
                while (!exe_dir.empty() && (exe_dir.back() == '/' || exe_dir.back() == '\\')) exe_dir.pop_back();
                std::vector<std::string> sidecar_roots;
                if (!exe_dir.empty())
                {
                    sidecar_roots.push_back(exe_dir + "/sidecar");
                    sidecar_roots.push_back(exe_dir + "/../sidecar");
                }
                sidecar_roots.push_back("sidecar");
                sidecar_roots.push_back(".");
                sidecar_roots.push_back("hybridworld/companion/sidecar");
                sidecar_roots.push_back("../hybridworld/companion/sidecar");
                sidecar_roots.push_back("../../hybridworld/companion/sidecar");
                sidecar_roots.push_back("../../../hybridworld/companion/sidecar");

                std::string frozen_exe;
#ifdef _WIN32
                const std::string frozen_name = "inrealm-stream-sidecar.exe";
#else
                const std::string frozen_name = "inrealm-stream-sidecar";
#endif
                for (const auto& root : sidecar_roots)
                {
                    const std::string candidate = root + "/" + frozen_name;
                    std::ifstream probe(candidate, std::ios::binary);
                    if (probe.good()) { frozen_exe = candidate; break; }
                }

                std::string script = gSavedSettings.getString("InRealmStreamSidecarScript");
                if (frozen_exe.empty() && script.empty())
                {
                    for (const auto& root : sidecar_roots)
                    {
                        const std::string candidate = root + "/inrealm_stream_sidecar.py";
                        std::ifstream probe(candidate);
                        if (probe.good()) { script = candidate; break; }
                    }
                }
                if (frozen_exe.empty() && script.empty())
                {
                    showSystemTipSafe("Stream Sidecar not found in packaged sidecar/ folder or repo; set InRealmStreamSidecarScript path first.");
                    return true;
                }

                std::string python_bin = gSavedSettings.getString("InRealmStreamPythonPath");
                if (python_bin.empty()) python_bin =
#ifdef _WIN32
                    "python";
#else
                    "python3";
#endif

                std::string source = gSavedSettings.getString("InRealmStreamSidecarSource");
                if (source.empty())
                {
#ifdef _WIN32
                    source = "gdigrab";
#else
                    const char* disp = std::getenv("DISPLAY");
                    source = (disp && disp[0]) ? "x11" : "lavfi";
#endif
                }
                bool allow_control = gSavedSettings.getBOOL("InRealmStreamAutoControl");
                std::string preset = "480p24";
                std::istringstream opts(words);
                std::string opt;
                while (opts >> opt)
                {
                    if (opt == "control" || opt == "touch") allow_control = true;
                    else if (opt == "lavfi" || opt == "x11" || opt == "gdigrab") source = opt;
                    else if (hybridworld::companion::policy::isValidQualityPreset(opt)) preset = opt;
                }
                if (!hybridworld::companion::policy::isValidQualityPreset(preset)
                    || !hybridworld::companion::policy::isValidSidecarSource(source))
                {
                    showSystemTipSafe("Invalid preset or source. Preset: 480p24/540p30/720p30/idle5; source: lavfi/x11/gdigrab.");
                    return true;
                }

                std::string api_base = cloud_api_base_.empty() ? gSavedSettings.getString("InRealmCloudApiBase") : cloud_api_base_;
                std::string owner_key = gSavedSettings.getString("InRealmOwnerApiKey");
                const std::string temp_dir = (std::filesystem::temp_directory_path() / "inrealm-sidecar").string();
                std::error_code ec;
                std::filesystem::create_directories(temp_dir, ec);
                const std::string tag = std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count() % 100000000ULL) + "-" + std::to_string(reinterpret_cast<uintptr_t>(&sidecar_host) & 0xffff);
                const std::string base_tmp = temp_dir + "/stream-" + tag;

                hybridworld::companion::policy::SidecarLaunchSpec spec;
                if (!frozen_exe.empty())
                {
                    spec.frozen_exe_path = frozen_exe;
                }
                else
                {
                    spec.python_path = python_bin;
                    spec.script_path = script;
                }
                spec.api_base = api_base;
                spec.owner_key = owner_key; // env only; never in argv or logs
                spec.source = source;
                spec.preset = preset;
                spec.window_title = gSavedSettings.getString("InRealmStreamWindowTitle");
#ifdef _WIN32
                // Capture the actual Viewer HWND by identity, not the whole desktop
                // and not a fragile localized/title-bar string.
                if (source == "gdigrab" && spec.window_title.empty()
                    && gViewerWindow && gViewerWindow->getPlatformWindow())
                {
                    std::ostringstream native_hwnd;
                    native_hwnd << "0x" << std::hex
                        << reinterpret_cast<std::uintptr_t>(gViewerWindow->getPlatformWindow());
                    spec.window_handle = native_hwnd.str();
                }
#endif
                spec.ffmpeg_path = gSavedSettings.getString("InRealmStreamFfmpegPath");
                spec.max_watchers = 4;
                spec.ready_file = base_tmp + "-ready.json";
                spec.discovery_file = base_tmp + "-discovery.json";
                spec.log_file = base_tmp + ".log";

                if (sidecar_host.start(spec, allow_control))
                {
                    bool cleanfeed = gSavedSettings.getBOOL("InRealmStreamCleanFeed") || words.find("clean") != std::string::npos;
                    if (words.find("noclean") != std::string::npos) cleanfeed = false;
                    std::string cf_note = ", clean_feed=off";
                    if (cleanfeed)
                    {
                        bool p_ok = false;
                        const auto p_enum = hybridworld::companion::policy::cleanFeedPresetFromString(preset, &p_ok);
                        const bool cf_ok = hybridworld::companion::InRealmCleanFeedRuntime::instance().enterCleanFeed(
                            p_ok ? p_enum : hybridworld::companion::StreamQualityPreset::P480_24fps);
                        cf_note = cf_ok ? ", clean_feed=on" : ", clean_feed=unavailable";
                        if (!cf_ok)
                        {
                            LL_WARNS("InRealm") << "Clean Feed enter failed; stream continues with current desktop state." << LL_ENDL;
                        }
                    }
                    showSystemTipSafe(std::string("InRealm stream Sidecar starting (source=") + source
                        + ", touch control=" + (allow_control ? "on" : "off") + cf_note + ").");
                }
                else
                {
                    const std::string err = sidecar_host.lastErrorSummary();
                    showSystemTipSafe(err.empty() ? "InRealm stream Sidecar failed to start (already running or invalid config)." : ("Sidecar start failed: " + err));
                }
                return true;
            }
            showSystemTipSafe("Stream commands: /inrealm stream on [lavfi|x11|gdigrab] [control] [preset] | off | status");
            return true;
        }

        if (lower_verb == "remote" || lower_verb == "companion")
        {
            std::string sub;
            iss >> sub;
            LLStringUtil::toLower(sub);
            auto& bridge = hybridworld::companion::InRealmCompanionBridge::getInstance();

            if (sub == "off" || sub == "stop")
            {
                // Order contract: DesktopLocal (release keys) -> stopTransport -> setTransport(nullptr)
                bridge.setControlMode(hybridworld::companion::ViewerControlMode::DesktopLocal);
                bridge.stopTransport();
                bridge.setTransport(nullptr);
                showSystemTipSafe("InRealm remote control stopped (DesktopLocal active).");
                return true;
            }
            if (sub == "status" || sub.empty())
            {
                showSystemTipSafe(std::string("InRealm remote control: ")
                    + (bridge.isMobileStreamActive() ? "ON" : "OFF (DesktopLocal)")
                    + (bridge.isConnected() ? ", loopback connected" : ", loopback not connected"));
                return true;
            }
            if (sub == "on" || sub == "start")
            {
                int port = gSavedSettings.getS32("InRealmCompanionPort");
                std::string token = gSavedSettings.getString("InRealmCompanionToken");
                int explicit_port = 0;
                std::string arg;
                if (iss >> arg)
                {
                    // Accept: remote on <token> OR remote on <port> <token>
                    if (arg.find_first_not_of("0123456789") == std::string::npos)
                    {
                        try { explicit_port = std::stoi(arg); } catch(...) { explicit_port = 0; }
                        iss >> token;
                    }
                    else
                    {
                        token = arg;
                    }
                }
                if (explicit_port > 0 && explicit_port <= 65535) port = explicit_port;
                if (port <= 0 || port > 65535
                    || !hybridworld::companion::policy::isValidLoopbackToken(token))
                {
                    showSystemTipSafe("Usage: /inrealm remote on <port> <token> (token >= 16 printable ASCII chars).");
                    return true;
                }

                bridge.setControlMode(hybridworld::companion::ViewerControlMode::DesktopLocal);
                bridge.stopTransport();
                auto transport = std::make_unique<hybridworld::companion::InRealmLocalLoopbackTransport>(token);
                bridge.setTransport(std::move(transport));
                if (!bridge.startTransport(static_cast<uint16_t>(port)))
                {
                    bridge.setControlMode(hybridworld::companion::ViewerControlMode::DesktopLocal);
                    bridge.stopTransport();
                    bridge.setTransport(nullptr);
                    showSystemTipSafe("InRealm remote control failed to start (check port/token).");
                    return true;
                }
                bridge.setControlMode(hybridworld::companion::ViewerControlMode::MobileWebStream);
                showSystemTipSafe("InRealm remote control enabled on 127.0.0.1 port " + std::to_string(port) + ".");
                return true;
            }
            showSystemTipSafe("Remote commands: /inrealm remote on [port] <token> | /inrealm remote off | /inrealm remote status");
            return true;
        }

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
        if (lower_verb == "water_hue")
        {
            if (iss >> val) setLiveOceanWaterHue(std::clamp(val, 0.0f, 1.0f));
            return true;
        }
        if (lower_verb == "water_sky_sync")
        {
            if (iss >> val) setLiveOceanSkySync(std::clamp(val, 0.0f, 1.0f));
            return true;
        }
        if (lower_verb == "water_style")
        {
            std::string style;
            if (iss >> style) {
                for (auto& ch : style) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                if (style == "glass" || style == "tropical" || style == "1") {
                    setLiveOceanGlassSea(1.0f);
                    setLiveOceanSeabedEnabled(1.0f);
                    setLiveOceanWaveHeight(0.20f);
                    setLiveOceanShoreWidth(0.45f);
                    setLiveOceanOpacity(0.82f);
                    setLiveOceanReflectivity(0.72f);
                    setLiveOceanWaterHue(0.08f);
                } else {
                    setLiveOceanGlassSea(0.0f);
                    setLiveOceanWaveHeight(0.48f);
                    setLiveOceanShoreWidth(1.00f);
                    setLiveOceanOpacity(0.94f);
                    setLiveOceanReflectivity(0.92f);
                    setLiveOceanWaterHue(0.25f);
                }
            }
            return true;
        }
        if (lower_verb == "seabed" || verb == "海床")
        {
            std::string mode;
            if (iss >> mode) {
                for (auto& ch : mode) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                if (mode == "on" || mode == "1" || mode == "true") {
                    setLiveOceanSeabedEnabled(1.0f);
                } else if (mode == "off" || mode == "0" || mode == "false") {
                    setLiveOceanSeabedEnabled(0.0f);
                } else {
                    setLiveOceanSeabedEnabled(getLiveOceanSeabedEnabled() > 0.5f ? 0.0f : 1.0f);
                }
            } else {
                setLiveOceanSeabedEnabled(getLiveOceanSeabedEnabled() > 0.5f ? 0.0f : 1.0f);
            }
            return true;
        }
        if (lower_verb == "stream_vol" || verb == "音量")
        {
            if (iss >> val)
            {
                const float vol = std::clamp(val, 0.0f, 3.0f);
                gSavedSettings.setBOOL("MuteMusic", vol <= 0.01f ? TRUE : FALSE);
                gSavedSettings.setF32("AudioLevelMusic", vol);
                if (gAudiop)
                {
                    gAudiop->setInternetStreamGain(vol);
                }
            }
            return true;
        }
        if (lower_verb == "cloud" || verb == "云")
        {
            if (iss >> val) liveEnvState().cloud_density = std::clamp(val, 0.0f, 2.5f);
            return true;
        }
        if (lower_verb == "on")
        {
            enableInRealmModeManually();
            return true;
        }
        if (lower_verb == "off")
        {
            exitToStandardSlManually();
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
        if (lower_verb == "sun_azim")
        {
            if (iss >> val)
            {
                liveEnvState().sun_azim_deg = std::clamp(val, 0.0f, 360.0f);
                syncEnvToOcean();
            }
            return true;
        }
        if (lower_verb == "moon_elev")
        {
            if (iss >> val) liveEnvState().moon_elev = std::clamp(val, 0.05f, 0.92f);
            return true;
        }
        if (lower_verb == "moon_azim")
        {
            if (iss >> val) liveEnvState().moon_azim_deg = std::clamp(val, 0.0f, 360.0f);
            return true;
        }
        if (lower_verb == "filter_strength")
        {
            if (iss >> val) liveEnvState().filter_strength = std::clamp(val, 0.0f, 1.0f);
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
        if (lower_verb == "export_local" || lower_verb == "save_local")
        {
            // Local export only: writes a ".inrealm" pack to the cross-platform
            // user export directory. No cloud API base, token or owner key used.
            std::string title;
            std::getline(iss, title);
            while (!title.empty() && title.front() == ' ') title.erase(title.begin());
            std::string clean_title = title;
            while (!clean_title.empty() && (clean_title.back() == ' ' || clean_title.back() == '\t')) clean_title.pop_back();
            if (clean_title.empty())
            {
                LLViewerRegion* region = gAgent.getRegion();
                clean_title = region ? (region->getName() + " Scene") : "Untitled Scene";
            }
            const std::string export_dir = defaultLocalExportDirectory();
            if (export_dir.empty())
            {
                showSystemTipSafe("InRealm Local: export directory is unavailable (no user settings dir).");
                return true;
            }
            const std::string out_path = (std::filesystem::path(export_dir) /
                (InRealmSceneBuilder::localPackSceneIdForTitle(clean_title) + ".inrealm")).string();
            std::string export_msg;
            exportLocalScenePackToFile(clean_title, out_path, export_msg);
            return true;
        }
        if (lower_verb == "save_scene")
        {
            if (!inrealm_gate::isCreatorModeActive())
            {
                showSystemTipSafe("InRealm: submitting a scene for InRealm admin review requires Full Mode (Player Mode is read-only).");
                return true;
            }
            std::string title;
            std::getline(iss, title);
            while (!title.empty() && title.front() == ' ') title.erase(title.begin());
            LLViewerRegion* region = gAgent.getRegion();
            if (title.empty() && region)
            {
                title = region->getName() + " Scene";
            }
            const std::string api_base = scene_pack::normalizeApiBase(gSavedSettings.getString("InRealmCloudApiBase"));
            const std::string owner_key = gSavedSettings.getString("InRealmOwnerApiKey");
            // Only surfaces success after the backend confirmed scene status,
            // revision and manifest on a verification GET; otherwise shows the
            // exact failure reason (HTTP status + server detail).
            scene_builder_.saveAndSubmitForReviewAsync(
                api_base, owner_key, title,
                [](bool ok, const std::string& msg) {
                    (void)ok;
                    showSystemTipSafe("InRealm: " + msg);
                });
            return true;
        }
        if (lower_verb == "save_env")
        {
            if (!inrealm_gate::isCreatorModeActive())
            {
                showSystemTipSafe("InRealm: saving shared scene environment requires Full Mode.");
                return true;
            }
            const std::string live_api = gSavedSettings.getString("InRealmCloudApiBase");
            const std::string scene_id = active_scene_id_;
            const std::string parcel_uuid = active_parcel_uuid_;
            const auto identity_headers = buildSlIdentityHeaders();
            LLViewerRegion* region = gAgent.getRegion();
            if (live_api.empty() || scene_id.empty() || parcel_uuid.empty() || identity_headers.empty() || !region)
            {
                showSystemTipSafe("InRealm: saving requires an active approved scene and a verified Viewer session.");
                return true;
            }

            float wave_h, wave_s, foam, shore, opacity, reflect;
            getLiveOceanTuningSnapshot(wave_h, wave_s, foam, shore, opacity, reflect);
            float water_hue = 0.25f, water_sky_sync = 0.45f;
            getLiveOceanColorTuning(water_hue, water_sky_sync);
            const LiveEnvState env = liveEnvState();
            std::string stream_url;
            {
                std::lock_guard<std::mutex> lock(floorState().mtx);
                stream_url = floorState().local_override_url.empty()
                    ? floorState().active_stream_url
                    : floorState().local_override_url;
            }

            boost::json::object es;
            es["wave"] = wave_h;
            es["speed"] = wave_s;
            es["foam"] = foam;
            es["shore"] = shore;
            es["opacity"] = opacity;
            es["reflect"] = reflect;
            es["water_hue"] = water_hue;
            es["water_sky_sync"] = water_sky_sync;
            es["glass_sea"] = getLiveOceanGlassSea();
            es["seabed"] = getLiveOceanSeabedEnabled();
            es["cloud"] = env.cloud_density;
            es["sun"] = env.sun_elev;
            es["sun_azim"] = env.sun_azim_deg;
            es["moon_elev"] = env.moon_elev;
            es["moon_azim"] = env.moon_azim_deg;
            es["moon"] = env.moon_phase;
            es["stars"] = env.star_density;
            es["aurora"] = env.aurora_intensity;
            es["filter_strength"] = env.filter_strength;
            es["weather_mode"] = env.weather_mode;
            es["filter_mode"] = env.world_filter_mode;
            es["zenith_rgb"] = boost::json::array{env.zenith_rgb[0], env.zenith_rgb[1], env.zenith_rgb[2]};
            es["horizon_rgb"] = boost::json::array{env.horizon_rgb[0], env.horizon_rgb[1], env.horizon_rgb[2]};
            es["sun_rgb"] = boost::json::array{env.sun_rgb[0], env.sun_rgb[1], env.sun_rgb[2]};

            boost::json::object payload;
            payload["region_name"] = region->getName();
            const LLVector3d origin_global = region->getOriginGlobal();
            std::ostringstream corner_ss;
            corner_ss << "<" << origin_global.mdV[VX] << ", " << origin_global.mdV[VY] << ", 0>";
            payload["region_corner"] = corner_ss.str();
            payload["parcel_uuid"] = parcel_uuid;
            payload["audio_stream_url"] = stream_url;
            payload["env_settings"] = std::move(es);
            const std::string body_str = boost::json::serialize(payload);

            std::string api_base = live_api;
            while (!api_base.empty() && api_base.back() == '/') api_base.pop_back();
            const std::string url = api_base + "/api/v1/inrealm/scenes/" + scene_id + "/placement";
            const uint64_t lifecycle_generation = lifecycle_generation_;
            const uint64_t parcel_generation = parcel_request_generation_;

            LLCoros::instance().launch(
                "InRealmSaveEnvCoro",
                [this, url, body_str, identity_headers, scene_id, parcel_uuid, lifecycle_generation, parcel_generation]() {
                    if (!isLifecycleCurrent(lifecycle_generation)
                        || parcel_request_generation_ != parcel_generation
                        || active_scene_id_ != scene_id
                        || active_parcel_uuid_ != parcel_uuid
                        || !inrealm_gate::isCreatorModeActive()) return;
                    LLCore::BufferArray::ptr_t raw_body(new LLCore::BufferArray());
                    raw_body->append(body_str.data(), body_str.size());
                    LLCore::HttpOptions::ptr_t options = LLCore::HttpOptions::ptr_t(new LLCore::HttpOptions());
                    options->setFollowRedirects(false);
                    LLCore::HttpHeaders::ptr_t headers = LLCore::HttpHeaders::ptr_t(new LLCore::HttpHeaders());
                    headers->append("Content-Type", "application/json");
                    headers->append("Accept", "application/json");
                    for (const auto& entry : identity_headers) headers->append(entry.first, entry.second);
                    LLCoreHttpUtil::HttpCoroutineAdapter::ptr_t adapter =
                        std::make_shared<LLCoreHttpUtil::HttpCoroutineAdapter>("InRealmSaveEnv", LLCore::HttpRequest::DEFAULT_POLICY_ID);
                    LLCore::HttpRequest::ptr_t req = LLCore::HttpRequest::ptr_t(new LLCore::HttpRequest());
                    LLSD result = adapter->postRawAndSuspend(req, url, raw_body, options, headers);
                    if (!isLifecycleCurrent(lifecycle_generation)
                        || parcel_request_generation_ != parcel_generation
                        || active_scene_id_ != scene_id
                        || active_parcel_uuid_ != parcel_uuid) return;
                    LLCore::HttpStatus status = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(result);
                    if (status)
                    {
                        showSystemTipSafe("InRealm: saved scene environment & radio for all visitors!");
                    }
                    else
                    {
                        showSystemTipSafe("InRealm: save failed (" + status.toString() + ")");
                    }
                }
            );
            return true;
        }
        if (lower_verb == "aurora" || verb == "极光")
        {
            if (iss >> val) liveEnvState().aurora_intensity = std::clamp(val, 0.0f, 1.5f);
            return true;
        }
        if (lower_verb == "stream" || verb == "电台")
        {
            std::string url;
            iss >> url;
            std::lock_guard<std::mutex> lock(floorState().mtx);
            if (url.empty() || url == "stop" || url == "off")
            {
                floorState().local_override_url.clear();
                if (!floorState().active_stream_url.empty() && gAudiop)
                {
                    gAudiop->stopInternetStream();
                }
                floorState().active_stream_url.clear();
            }
            else
            {
                floorState().local_override_url = url;
                floorState().active_stream_url = url;
                if (gAudiop)
                {
                    gAudiop->startInternetStream(url);
                }
            }
            floorState().last_audio_check_sec = -1.0;
            return true;
        }
        if (lower_verb == "time" || verb == "时间")
        {
            std::string name;
            if (iss >> name)
            {
                LLStringUtil::toLower(name);
                applyTimeOfDay(name);
            }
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
                    applyWeatherMode("storm");
                }
                else if (name == "ultra")
                {
                    applyTimeOfDay("noon");
                    applyWeatherMode("clear");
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
        [this, region_name, region_corner, command_payload, lifecycle_generation = lifecycle_generation_]() {
            if (!isLifecycleCurrent(lifecycle_generation)) return;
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
    if (!inrealm_gate::isCreatorModeActive())
    {
        showSystemTipSafe("InRealm: scene placement commands require Full Mode.");
        return;
    }
    std::string api_base = cloud_api_base_;
    while (!api_base.empty() && api_base.back() == '/') api_base.pop_back();
    const uint64_t lifecycle_generation = lifecycle_generation_;
    const std::string url = api_base + "/api/v1/sl/anchor-command";

    boost::json::object payload;
    payload["region_name"] = region_name;
    payload["region_corner"] = region_corner;
    payload["speaker_uuid"] = self_avatar_id_.asString();
    payload["message"] = command_message;
    const std::string body_str = boost::json::serialize(payload);

    LLCore::BufferArray::ptr_t raw_body(new LLCore::BufferArray());
    raw_body->append(body_str.data(), body_str.size());

    LLCore::HttpOptions::ptr_t options = LLCore::HttpOptions::ptr_t(new LLCore::HttpOptions());
    options->setFollowRedirects(false);

    LLCore::HttpHeaders::ptr_t headers = LLCore::HttpHeaders::ptr_t(new LLCore::HttpHeaders());
    headers->append("Content-Type", "application/json");
    headers->append("Accept", "application/json");
    headers->append("X-InRealm-Gateway", gateway_token_);

    LLCoreHttpUtil::HttpCoroutineAdapter::ptr_t adapter =
        std::make_shared<LLCoreHttpUtil::HttpCoroutineAdapter>("InRealmAnchorCmd", LLCore::HttpRequest::DEFAULT_POLICY_ID);
    LLCore::HttpRequest::ptr_t http_request = LLCore::HttpRequest::ptr_t(new LLCore::HttpRequest());

    LLSD result = adapter->postRawAndSuspend(http_request, url, raw_body, options, headers);
    if (!isLifecycleCurrent(lifecycle_generation)) return;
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

namespace {

const char* kWorldFilterVS = R"GLSL(
#version 150 core
out vec2 v_uv;
void main()
{
    vec2 pos = vec2((gl_VertexID == 1) ? 3.0 : -1.0,
                    (gl_VertexID == 2) ? 3.0 : -1.0);
    v_uv = pos * 0.5 + 0.5;
    gl_Position = vec4(pos, 0.0, 1.0);
}
)GLSL";

const char* kWorldFilterFS = R"GLSL(
#version 150 core
in vec2 v_uv;
uniform sampler2D u_scene;
uniform vec2 u_resolution;
uniform int u_mode;
uniform float u_time;
uniform float u_strength;
out vec4 frag_color;

float getLuma(vec3 c)
{
    vec3 mapped = c / (1.0 + max(c, vec3(0.0)));
    float lin = dot(mapped, vec3(0.2126, 0.7152, 0.0722));
    return pow(clamp(lin, 0.0, 1.0), 0.4545);
}

float hash21(vec2 p)
{
    p = fract(p * vec2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return fract(p.x * p.y);
}

float halftoneDot(vec2 fragCoord, float pitch, float coverage)
{
    vec2 rot = vec2(
        fragCoord.x * 0.70710678 - fragCoord.y * 0.70710678,
        fragCoord.x * 0.70710678 + fragCoord.y * 0.70710678
    );
    vec2 cell = fract(rot / pitch) - 0.5;
    float dist = length(cell);
    float radius = clamp(coverage, 0.0, 0.72);
    return 1.0 - smoothstep(radius - 0.08, radius + 0.08, dist);
}

void main()
{
    float stepScale = clamp(u_resolution.y / 920.0, 0.85, 2.0);
    vec2 texel = (1.0 / max(u_resolution, vec2(1.0))) * stepScale;

    vec3 cTL = texture(u_scene, v_uv + vec2(-texel.x,  texel.y)).rgb;
    vec3 cTC = texture(u_scene, v_uv + vec2(     0.0,  texel.y)).rgb;
    vec3 cTR = texture(u_scene, v_uv + vec2( texel.x,  texel.y)).rgb;
    vec3 cML = texture(u_scene, v_uv + vec2(-texel.x,      0.0)).rgb;
    vec3 cMC = texture(u_scene, v_uv).rgb;
    vec3 cMR = texture(u_scene, v_uv + vec2( texel.x,      0.0)).rgb;
    vec3 cBL = texture(u_scene, v_uv + vec2(-texel.x, -texel.y)).rgb;
    vec3 cBC = texture(u_scene, v_uv + vec2(     0.0, -texel.y)).rgb;
    vec3 cBR = texture(u_scene, v_uv + vec2( texel.x, -texel.y)).rgb;

    float lTL = getLuma(cTL), lTC = getLuma(cTC), lTR = getLuma(cTR);
    float lML = getLuma(cML), lMC = getLuma(cMC), lMR = getLuma(cMR);
    float lBL = getLuma(cBL), lBC = getLuma(cBC), lBR = getLuma(cBR);

    float gxL = -lTL - 2.0 * lML - lBL + lTR + 2.0 * lMR + lBR;
    float gyL = -lTL - 2.0 * lTC - lTR + lBL + 2.0 * lBC + lBR;
    float lumaEdge = sqrt(gxL * gxL + gyL * gyL);

    vec3 gxC = -(cTL / (1.0 + cTL)) - 2.0 * (cML / (1.0 + cML)) - (cBL / (1.0 + cBL))
             + (cTR / (1.0 + cTR)) + 2.0 * (cMR / (1.0 + cMR)) + (cBR / (1.0 + cBR));
    vec3 gyC = -(cTL / (1.0 + cTL)) - 2.0 * (cTC / (1.0 + cTC)) - (cTR / (1.0 + cTR))
             + (cBL / (1.0 + cBL)) + 2.0 * (cBC / (1.0 + cBC)) + (cBR / (1.0 + cBR));
    float chromaEdge = length(gxC) + length(gyC);

    float edgeStrength = max(lumaEdge * 1.15, chromaEdge * 0.42);
    float inkEdge = smoothstep(0.16, 0.44, edgeStrength);
    float pitch = clamp(u_resolution.y / 215.0, 3.0, 5.8);
    vec3 paperLinear = vec3(0.91, 0.885, 0.82);
    vec3 inkLinear = vec3(0.014, 0.015, 0.02);
    vec3 blur = (cTL + cTR + cBL + cBR + cTC + cBC + cML + cMR) * 0.125;

    // Edge-preserving bilateral flattening (smooths micro-texture noise while keeping silhouettes razor sharp!)
    vec2 bStep = texel * 1.65;
    vec3 flatSum = cMC * 1.25;
    float flatW = 1.25;
    vec2 bOff[8] = vec2[8](
        vec2(-1.0, -1.0), vec2(0.0, -1.0), vec2(1.0, -1.0), vec2(-1.0, 0.0),
        vec2(1.0, 0.0),  vec2(-1.0, 1.0), vec2(0.0, 1.0),  vec2(1.0, 1.0)
    );
    for (int k = 0; k < 8; k++)
    {
        vec3 s = texture(u_scene, v_uv + bOff[k] * bStep).rgb;
        float diff = length(s - cMC);
        float w = exp(-diff * diff * 26.0);
        flatSum += s * w;
        flatW += w;
    }
    vec3 flatCol = flatSum / max(flatW, 0.001);
    float flatLum = getLuma(flatCol);

    // Clean structural edge computed from flattened image (no noisy grass/fabric speckles!)
    float fL = getLuma(texture(u_scene, v_uv + vec2(-bStep.x, 0.0)).rgb);
    float fR = getLuma(texture(u_scene, v_uv + vec2( bStep.x, 0.0)).rgb);
    float fT = getLuma(texture(u_scene, v_uv + vec2(0.0,  bStep.y)).rgb);
    float fB = getLuma(texture(u_scene, v_uv + vec2(0.0, -bStep.y)).rgb);
    float cleanEdge = length(vec2(fR - fL, fT - fB)) * 1.45;

    vec3 outCol = cMC;

    if (u_mode == 0)
    {
        // Vibrant Cel-Shaded Japanese Anime / Manga (flat cel bands + preserved facial micro-detail + crisp ink)
        vec3 baseTone = flatCol;
        float baseLum = max(flatLum, 0.001);
        // 4 smoothstepped anime cel shading bands
        float cel = 0.22
                  + 0.24 * smoothstep(0.18, 0.26, baseLum)
                  + 0.28 * smoothstep(0.42, 0.50, baseLum)
                  + 0.26 * smoothstep(0.70, 0.78, baseLum);

        // Preserve crisp high-frequency facial details (eyes, brows, lips, hair) without blurring
        vec3 detail = (cMC - flatCol) * 0.62;
        vec3 celCol = baseTone * clamp(cel / baseLum, 0.55, 1.55) + detail;
        celCol = clamp(celCol, vec3(0.0), vec3(1.0));

        // Vibrant pastel anime color grading (lavender shadows, clean midtones, warm cream highlights)
        float clum = getLuma(celCol);
        vec3 vivid = mix(vec3(clum), celCol, 1.24);
        vec3 shadowTint = vivid * vec3(0.86, 0.80, 0.96) + vec3(0.04, 0.02, 0.06);
        vec3 highTint   = vivid * vec3(1.03, 1.01, 0.97);
        vec3 mangaCol = mix(shadowTint, highTint, smoothstep(0.18, 0.72, clum));

        if (baseLum < 0.34)
        {
            float dotShade = halftoneDot(gl_FragCoord.xy, pitch * 1.15, 0.28);
            mangaCol = mix(mangaCol, mangaCol * vec3(0.80, 0.72, 0.84), dotShade * 0.42);
        }
        float animeInk = max(smoothstep(0.08, 0.22, cleanEdge), smoothstep(0.15, 0.34, edgeStrength) * 0.85);
        outCol = mix(mangaCol, vec3(0.14, 0.10, 0.18), animeInk * 0.88);
    }
    else if (u_mode == 1)
    {
        // Classic High-Contrast B&W Ink Manga (halftone + cross-hatch shadows + ink outlines)
        float grain = (hash21(floor(gl_FragCoord.xy * 0.5)) - 0.5) * 0.04;
        float lum = clamp(lMC + grain, 0.0, 1.0);
        float dotMask = 0.0;
        if (lum < 0.18)      dotMask = 1.0;
        else if (lum < 0.38) dotMask = max(0.42, halftoneDot(gl_FragCoord.xy, pitch, 0.58));
        else if (lum < 0.58) dotMask = halftoneDot(gl_FragCoord.xy, pitch, 0.38);
        else if (lum < 0.76) dotMask = halftoneDot(gl_FragCoord.xy, pitch, 0.20);
        // Subtle diagonal pen hatching in dark shadows
        if (lum < 0.30)
        {
            float hatch = step(0.65, fract((gl_FragCoord.x + gl_FragCoord.y) * 0.22));
            dotMask = max(dotMask, hatch * 0.75);
        }
        outCol = mix(mix(paperLinear, inkLinear, dotMask), inkLinear, smoothstep(0.14, 0.38, edgeStrength));
    }
    else if (u_mode == 2)
    {
        // True Starry Night Van Gogh Impasto: coarse directional swirling brush dabs + Prussian blue & cadmium gold
        vec2 dabGrid = floor(gl_FragCoord.xy / 4.5) * 4.5 + 2.25;
        vec2 dabUv = dabGrid / max(u_resolution, vec2(1.0));
        float swirlField = sin(dabUv.x * 11.0 + dabUv.y * 8.0 + u_time * 0.18) * 1.85
                         + cos(dabUv.x * 5.5 - dabUv.y * 9.5) * 0.95;
        vec2 tangent = normalize(vec2(-gyL, gxL) + vec2(cos(swirlField), sin(swirlField)) * 0.65 + vec2(0.001));
        vec2 bstep = tangent * texel * 5.5;

        // Quantized impasto brushstroke dab sampling
        vec3 s0 = texture(u_scene, dabUv).rgb;
        vec3 s1 = texture(u_scene, dabUv + bstep).rgb;
        vec3 s2 = texture(u_scene, dabUv - bstep).rgb;
        vec3 s3 = texture(u_scene, dabUv + bstep * 2.1).rgb;
        vec3 s4 = texture(u_scene, dabUv - bstep * 2.1).rgb;
        vec3 dabCol = (s0 * 0.30 + s1 * 0.22 + s2 * 0.22 + s3 * 0.13 + s4 * 0.13);

        float dLum = dot(dabCol, vec3(0.2126, 0.7152, 0.0722));
        // Posterize slightly into thick paint ridges + high saturation
        float ridgeBand = floor(dLum * 7.0 + 0.3) / 7.0;
        vec3 paint = mix(vec3(dLum), dabCol, 1.85) * clamp(ridgeBand / max(dLum, 0.06), 0.72, 1.35);

        // Iconic Starry Night Prussian/Cobalt Blue shadows -> Teal mids -> Cadmium Gold highlights
        vec3 prussianBlue = vec3(0.04, 0.12, 0.42);
        vec3 ultramarine  = vec3(0.10, 0.34, 0.68);
        vec3 cadmiumGold  = vec3(1.18, 0.92, 0.26);
        vec3 palette = mix(prussianBlue, mix(ultramarine, cadmiumGold, smoothstep(0.45, 0.85, dLum)), smoothstep(0.10, 0.55, dLum));
        paint = mix(paint, palette * (0.65 + 0.65 * dLum), 0.54);

        // Directional impasto paint ridge highlight (thick oil stroke relief)
        vec2 localDab = fract(gl_FragCoord.xy / 4.5) - 0.5;
        float strokeProj = dot(localDab, vec2(-tangent.y, tangent.x));
        float ridgeRelief = sin(strokeProj * 6.28318) * 0.075;
        vec3 starHalo = max(blur - vec3(0.45), vec3(0.0)) * vec3(1.45, 1.12, 0.28) * 0.65;
        outCol = clamp(paint + starHalo + ridgeRelief, vec3(0.0), vec3(1.0));
    }
    else if (u_mode == 3)
    {
        // Semi-Realistic (airy soft bloom + crisp micro-contrast)
        vec3 crisp = cMC + (cMC - blur) * 0.52;
        vec3 semi = crisp + max(blur - vec3(0.40), vec3(0.0)) * 0.42;
        float sLum = dot(semi, vec3(0.2126, 0.7152, 0.0722));
        outCol = max(mix(vec3(sLum), semi, 1.08), vec3(0.0));
    }
    else if (u_mode == 4)
    {
        // Clean Flat Cel Anime (bilateral flat color planes + 3-tone cel shadow/mid/light + clean silhouettes!)
        float tShadow = smoothstep(0.22, 0.27, flatLum);
        float tHigh   = smoothstep(0.66, 0.72, flatLum);
        float targetLum = mix(0.20, mix(0.54, 0.90, tHigh), tShadow);
        vec3 celCol = max(flatCol * clamp(targetLum / max(flatLum, 0.06), 0.58, 1.38), vec3(0.0));
        // Cool indigo tint in cel shadows, warm crisp highlight
        celCol = mix(celCol * vec3(0.86, 0.90, 1.08), celCol * vec3(1.04, 1.02, 0.98), tShadow);
        float aLum = dot(celCol, vec3(0.2126, 0.7152, 0.0722));
        celCol = max(mix(vec3(aLum), celCol, 1.36), vec3(0.0));
        vec3 airyBloom = max(blur - vec3(0.56), vec3(0.0)) * 0.26;
        float crispOutline = smoothstep(0.13, 0.28, cleanEdge);
        outCol = mix(celCol + airyBloom, vec3(0.04, 0.04, 0.06), crispOutline * 0.92);
    }
    else if (u_mode == 5)
    {
        // Cyberpunk Neon (strong cyan/magenta split + bold RGB CA + glow + CRT scanlines)
        vec2 caOff = vec2(texel.x * 4.2, 0.0);
        vec3 caCol = vec3(texture(u_scene, v_uv + caOff).r, cMC.g, texture(u_scene, v_uv - caOff).b);
        vec3 neonBloom = max(blur - vec3(0.34), vec3(0.0)) * 0.95;
        vec3 crushed = pow(max(caCol, vec3(0.0)), vec3(1.28));
        vec3 cyber = mix(crushed * 0.65 + vec3(0.02, 0.24, 0.36) * 0.42,
                         crushed * vec3(0.35, 1.15, 1.32) + vec3(1.18, 0.18, 0.88) * 0.32,
                         smoothstep(0.16, 0.78, lMC));
        cyber += neonBloom * vec3(0.82, 0.95, 1.35);
        float scan = 1.0 - (0.5 + 0.5 * sin(gl_FragCoord.y * 1.45)) * 0.10;
        outCol = max(cyber * scan, vec3(0.0));
    }
    else if (u_mode == 6)
    {
        // Dreamcore (lush soft-focus halation + pastel lavender mist + vignette + film grain)
        vec3 softFocus = mix(cMC, blur, 0.58);
        vec3 dreamGlow = max(blur - vec3(0.34), vec3(0.0)) * 0.62;
        float dLum = dot(softFocus, vec3(0.2126, 0.7152, 0.0722));
        vec3 pastel = mix(vec3(dLum), softFocus, 0.72);
        pastel = mix(pastel + vec3(0.12, 0.06, 0.18), pastel * vec3(1.10, 0.95, 1.08) + vec3(0.06, 0.02, 0.05), smoothstep(0.18, 0.80, lMC));
        float distC = length(v_uv - vec2(0.5));
        float vig = 1.0 - smoothstep(0.28, 0.88, distC) * 0.48;
        float gr = (hash21(floor(gl_FragCoord.xy * 0.75)) - 0.5) * 0.045;
        outCol = max((pastel + dreamGlow) * vig + gr, vec3(0.0));
    }
    else if (u_mode == 7)
    {
        // Dark Fantasy Gothic (deep violet-black shadows + gilded gold highlights)
        vec3 crisp = cMC + (cMC - blur) * 0.42;
        vec3 darkBase = pow(max(crisp, vec3(0.0)), vec3(1.42)) * 0.78;
        float dfLum = dot(darkBase, vec3(0.2126, 0.7152, 0.0722));
        vec3 muted = mix(vec3(dfLum), darkBase, 0.68);
        outCol = mix(muted * 0.65 + vec3(0.08, 0.03, 0.16) * 0.52,
                     muted * vec3(1.28, 1.02, 0.62),
                     smoothstep(0.22, 0.80, lMC));
    }

    vec3 blended = mix(cMC, clamp(outCol, vec3(0.0), vec3(1.0)), clamp(u_strength, 0.0, 1.0));
    frag_color = vec4(blended, 1.0);
}
)GLSL";

struct WorldFilterGlState {
    GLuint program = 0;
    GLuint vao = 0;
    GLuint tex = 0;
    int tex_w = 0;
    int tex_h = 0;
    bool attempted = false;
    GLint u_scene = -1;
    GLint u_resolution = -1;
    GLint u_mode = -1;
    GLint u_time = -1;
    GLint u_strength = -1;
};

WorldFilterGlState& worldFilterGl()
{
    static WorldFilterGlState st;
    return st;
}

bool ensureWorldFilterProgram()
{
    WorldFilterGlState& st = worldFilterGl();
    if (st.program != 0) return true;
    if (st.attempted) return false;
    st.attempted = true;

    GLuint vs = compileSkyShader(GL_VERTEX_SHADER, kWorldFilterVS, "FilterVS");
    GLuint fs = compileSkyShader(GL_FRAGMENT_SHADER, kWorldFilterFS, "FilterFS");
    if (!vs || !fs)
    {
        if (vs) glDeleteShader(vs);
        if (fs) glDeleteShader(fs);
        return false;
    }

    GLuint prog = glCreateProgram();
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glLinkProgram(prog);
    glDeleteShader(vs);
    glDeleteShader(fs);

    GLint linked = GL_FALSE;
    glGetProgramiv(prog, GL_LINK_STATUS, &linked);
    if (!linked)
    {
        char log[1024] = {};
        glGetProgramInfoLog(prog, sizeof(log) - 1, nullptr, log);
        LL_WARNS("InRealm") << "World filter link failed: " << log << LL_ENDL;
        glDeleteProgram(prog);
        return false;
    }

    st.program = prog;
    st.u_scene = glGetUniformLocation(prog, "u_scene");
    st.u_resolution = glGetUniformLocation(prog, "u_resolution");
    st.u_mode = glGetUniformLocation(prog, "u_mode");
    st.u_time = glGetUniformLocation(prog, "u_time");
    st.u_strength = glGetUniformLocation(prog, "u_strength");

    GLint prev_vao = 0;
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prev_vao);
    glGenVertexArrays(1, &st.vao);
    glBindVertexArray(static_cast<GLuint>(prev_vao));

    glGenTextures(1, &st.tex);
    LL_INFOS("InRealm") << "Compiled web3duvm fullscreen World Filter GLSL shader successfully." << LL_ENDL;
    return true;
}

} // namespace

void renderInRealmWorldFilter(double elapsed_seconds)
{
    const int mode = liveEnvState().world_filter_mode;
    if (mode < 0)
    {
        return;
    }

    const int vp_w = gGLViewport[2];
    const int vp_h = gGLViewport[3];
    if (vp_w < 16 || vp_h < 16 || !ensureWorldFilterProgram())
    {
        return;
    }

    gGL.flush();
    WorldFilterGlState& st = worldFilterGl();

    GLint prev_prog = 0, prev_vao = 0, prev_active = 0, prev_tex = 0;
    glGetIntegerv(GL_CURRENT_PROGRAM, &prev_prog);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prev_vao);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prev_active);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_tex);

    glBindTexture(GL_TEXTURE_2D, st.tex);
    if (st.tex_w != vp_w || st.tex_h != vp_h)
    {
        st.tex_w = vp_w;
        st.tex_h = vp_h;
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, vp_w, vp_h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, gGLViewport[0], gGLViewport[1], vp_w, vp_h);

    gGL.flush();
    LLGLState blend_state(GL_BLEND, GL_FALSE);
    LLGLState cull_state(GL_CULL_FACE, GL_FALSE);
    LLGLDepthTest depth_test(GL_FALSE, GL_FALSE);
    gGL.setColorMask(true, false);

    glUseProgram(st.program);
    glBindVertexArray(st.vao);
    glUniform1i(st.u_scene, 0);
    glUniform2f(st.u_resolution, static_cast<float>(vp_w), static_cast<float>(vp_h));
    glUniform1i(st.u_mode, mode);
    glUniform1f(st.u_time, static_cast<float>(elapsed_seconds));
    glUniform1f(st.u_strength, liveEnvState().filter_strength);

    glDrawArrays(GL_TRIANGLES, 0, 3);

    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_tex));
    glActiveTexture(static_cast<GLenum>(prev_active));
    glBindVertexArray(static_cast<GLuint>(prev_vao));
    glUseProgram(static_cast<GLuint>(prev_prog));
    gGL.setColorMask(true, true);
}

} // namespace hybridworld::inrealm

#if defined(_MSC_VER) && _MSC_VER < 1943
extern "C" {

const void* __stdcall __std_search_1(const void* first1, const void* last1, const void* first2, size_t count2) noexcept
{
    const auto* f1 = static_cast<const unsigned char*>(first1);
    const auto* l1 = static_cast<const unsigned char*>(last1);
    const auto* f2 = static_cast<const unsigned char*>(first2);
    if (count2 == 0)
    {
        return f1;
    }
    const size_t len1 = static_cast<size_t>(l1 - f1);
    if (len1 < count2)
    {
        return l1;
    }
    const size_t limit = len1 - count2;
    for (size_t i = 0; i <= limit; ++i)
    {
        if (std::memcmp(f1 + i, f2, count2) == 0)
        {
            return f1 + i;
        }
    }
    return l1;
}

size_t __stdcall __std_find_first_of_trivial_pos_1(const void* hay, size_t hay_len, const void* needle, size_t needle_len) noexcept
{
    const auto* h = static_cast<const unsigned char*>(hay);
    const auto* n = static_cast<const unsigned char*>(needle);
    for (size_t i = 0; i < hay_len; ++i)
    {
        const unsigned char c = h[i];
        for (size_t j = 0; j < needle_len; ++j)
        {
            if (c == n[j])
            {
                return i;
            }
        }
    }
    return static_cast<size_t>(-1);
}

size_t __stdcall __std_find_first_of_trivial_pos_2(const void* hay, size_t hay_len, const void* needle, size_t needle_len) noexcept
{
    const auto* h = static_cast<const uint16_t*>(hay);
    const auto* n = static_cast<const uint16_t*>(needle);
    for (size_t i = 0; i < hay_len; ++i)
    {
        const uint16_t c = h[i];
        for (size_t j = 0; j < needle_len; ++j)
        {
            if (c == n[j])
            {
                return i;
            }
        }
    }
    return static_cast<size_t>(-1);
}

} // extern "C"
#endif
