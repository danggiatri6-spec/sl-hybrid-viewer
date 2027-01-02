#include "llviewerprecompiledheaders.h"
#include "inrealm_sl_host_bridge.h"
#include "inrealm_scene_root.h"

#include "llagent.h"
#include "llaudioengine.h"
#include "llbutton.h"
#include "llcheckboxctrl.h"
#include "llcorehttputil.h"
#include "llcoros.h"
#include "lldir.h"
#include "llenvironment.h"
#include "llfloaterreg.h"
#include "llgl.h"
#include "llglslshader.h"
#include "llimagepng.h"
#include "lllineeditor.h"
#include "llnotificationsutil.h"
#include "llparcel.h"
#include "llrender.h"
#include "llsurface.h"
#include "lltextbox.h"
#include "lluri.h"
#include "llviewercontrol.h"
#include "llviewerobject.h"
#include "llviewerobjectlist.h"
#include "llviewerparcelmgr.h"
#include "llviewerregion.h"
#include "llviewertexture.h"
#include "llviewerwindow.h"
#include "llwindow.h"
#include "llvoavatar.h"
#include "llvoavatarself.h"
#include "llvovolume.h"
#include "llworld.h"
#include "pipeline.h"

#include <boost/json.hpp>
#include <openssl/hmac.h>
#ifdef _WIN32
#include <windows.h>
#include <mmsystem.h>
#pragma comment(lib, "winmm.lib")
#endif
#include <algorithm>
#include <atomic>
#include <thread>
#include <cctype>
#include <filesystem>
#include <unordered_set>
#include <fstream>
#include <ctime>
#include <deque>
#include <iomanip>
#include <mutex>
#include <sstream>
#include <unordered_map>

namespace hybridworld::inrealm {

static bool g_inrealm_debug_show_hm = true;
static bool g_inrealm_debug_show_glb = true;
static bool g_active_scene_cap_season = false;
static bool g_local_basic_active = false;

void setLiveOceanWaveHeight(float h);
void setLiveOceanWaveSpeed(float s);
void setLiveOceanFoamScale(float f);
void setTerrainGrassCutoutsRaw(const float* xy_yaw_4f, const float* half_2f, int count);
void setLiveOceanShoreWidth(float w);
void setLiveOceanOpacity(float o);
void setLiveOceanReflectivity(float r);
void setLiveOceanWaterHue(float h);
void setLiveOceanSkySync(float s);
void setLiveOceanGlassSea(float g);
float getLiveOceanGlassSea();
void setLiveOceanSeabedEnabled(float e);
float getLiveOceanSeabedEnabled();
void setLiveOceanWaveDirection(float deg);
float getLiveOceanWaveDirection();
void setLiveWaterMode(int mode);
int getLiveWaterMode();
void setLiveWaterLevelOffset(float offset_m);
float getLiveWaterLevelOffset();
void setInRealmPointLights(const float* pos_rad_xyzw, const float* col_fall_rgbw, int count);
void setInRealmHaze(float density, const float rgb[3]);
void renderInRealmSlFloorPuddles(
    const float* floor_obbs_8f,
    int floor_count,
    const float* roof_xy_yaw_4f,
    const float* roof_half_z_3f,
    int roof_count,
    const float cam_pos[3],
    unsigned int refl_tex,
    int vp_w,
    int vp_h,
    float wetness,
    float snow_amount);
void renderInRealmSnowFootprintsPublic(double now_sec);
void clearInRealmSnowFootprints();
void releaseInRealmPlanarReflectionFbo();
void renderInRealmSlWallRainStreaks(
    const float* wall_quads_10f,
    int wall_count,
    const float cam_pos[3],
    float wetness);
void setCustomWaterFlowmapRgb(const std::vector<uint8_t>& rgb_bytes, int w, int h);
void clearCustomWaterFlowmap();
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

namespace {

// Forward-declare trial status polling helper (defined after appendInRealmSlIdentityHeaders).
void pollTrialStatusIfNeeded(InRealmSlHostBridge* bridge, double elapsed_seconds);

struct FloorLayerInfo {
    float anchor_z_region = 0.0f;
    float layer_radius_z = 60.0f;
    std::string audio_stream_url;
};

struct FloorState {
    std::mutex mtx;
    std::vector<FloorLayerInfo> layers;
    std::string active_stream_url;
    std::string local_override_url;
    double last_audio_check_sec = -1.0;
    // Single-layer visibility state with 2m hysteresis (-30m hide / -28m show)
    bool has_active_visible_layer = false;
    float active_visible_layer_z = 0.0f;
};

FloorState& floorState()
{
    static FloorState st;
    return st;
}

// Select ONLY the single highest scene layer satisfying avatar_z >= root_point_z - 30m
// (with 2m hysteresis: stay visible down to -30m, re-show once >= -28m).
bool selectActiveSingleLayer(float avatar_z, float& out_layer_z)
{
    std::lock_guard<std::mutex> lock(floorState().mtx);
    FloorState& fs = floorState();
    if (fs.layers.empty())
    {
        // Basic / local mode has no cloud skybox layer list; always allow rendering the local Basic scene.
        fs.has_active_visible_layer = true;
        fs.active_visible_layer_z = avatar_z;
        out_layer_z = avatar_z;
        return true;
    }

    bool found = false;
    float best_z = -1e9f;
    for (const FloorLayerInfo& l : fs.layers)
    {
        const bool was_this_layer = fs.has_active_visible_layer &&
                                    (std::fabs(l.anchor_z_region - fs.active_visible_layer_z) < 1.0f);
        const float below_margin = was_this_layer ? 30.0f : 28.0f;
        if (avatar_z >= (l.anchor_z_region - below_margin))
        {
            if (!found || l.anchor_z_region > best_z)
            {
                found = true;
                best_z = l.anchor_z_region;
            }
        }
    }

    fs.has_active_visible_layer = found;
    if (found)
    {
        fs.active_visible_layer_z = best_z;
        out_layer_z = best_z;
    }
    return found;
}

bool isRegionZWithinVerticalBand(float z_region)
{
    // Always keep objects near the user's own avatar altitude visible
    const float av_z = gAgent.getPositionAgent().mV[VZ];
    if (z_region >= (av_z - 30.0f) && z_region <= (av_z + 80.0f))
    {
        return true;
    }
    std::lock_guard<std::mutex> lock(floorState().mtx);
    if (floorState().layers.empty())
    {
        return true;
    }
    if (floorState().has_active_visible_layer)
    {
        const float az = floorState().active_visible_layer_z;
        return (z_region >= (az - 30.0f) && z_region <= (az + 80.0f));
    }
    return false;
}

bool isRegionZRangeWithinVerticalBand(float min_z_region, float max_z_region)
{
    const float av_z = gAgent.getPositionAgent().mV[VZ];
    if (max_z_region >= (av_z - 30.0f) && min_z_region <= (av_z + 80.0f))
    {
        return true;
    }
    std::lock_guard<std::mutex> lock(floorState().mtx);
    if (floorState().layers.empty())
    {
        return true;
    }
    if (floorState().has_active_visible_layer)
    {
        const float az = floorState().active_visible_layer_z;
        return (max_z_region >= (az - 30.0f) && min_z_region <= (az + 80.0f));
    }
    return false;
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
    const float agent_z = cur_region
        ? cur_region->getPosRegionFromGlobal(gAgent.getPositionGlobal()).mV[VZ]
        : gAgent.getPositionAgent().mV[VZ];
    std::string target_url;
    std::string prev_url;
    {
        std::lock_guard<std::mutex> lock(fs.mtx);
        prev_url = fs.active_stream_url;
        // Always enforce vertical audio range: from scene position upward 60m [anchor_z, anchor_z + 60m],
        // even for a locally started stream override!
        for (const FloorLayerInfo& l : fs.layers)
        {
            const float audio_up_m = 60.0f;
            if (agent_z >= l.anchor_z_region && agent_z <= (l.anchor_z_region + audio_up_m))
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
        LL_INFOS("InRealm") << "Stopped floor radio stream (left [anchor_z, anchor_z + 60m] at z=" << agent_z << "): " << prev_url << LL_ENDL;
    }
}

struct LiveEnvState {
    float cloud_density = 0.72f;
    float star_density = 0.85f;
    float aurora_intensity = 0.0f; // 0.0 .. 1.5
    float haze_density = 0.0f;     // 0.0 .. 1.0 (exponential distance haze)
    float moon_phase = 0.50f;
    float sun_elev = 0.62f;      // -0.30 (night) .. 0.98 (noon)
    float sun_azim_deg = 38.0f;  // 0 .. 360
    float moon_elev = 0.42f;     // 0.05 .. 0.92
    float moon_azim_deg = 48.0f; // 0 .. 360
    float filter_strength = 0.78f; // 0.0 .. 1.0
    int weather_mode = 0;        // 0=clear, 1=overcast, 2=rain, 3=snow, 4=storm
    int season_mode = 0;         // 0=Spring, 1=Summer, 2=Autumn, 3=Winter
    int world_filter_mode = -1;  // -1=none, 0=manga(pastel), 1=inkbw, 2=vangogh, 3=semi, 4=anime, 5=cyber, 6=dream, 7=dark
    bool auto_day_night = false; // Auto sync sun/sky to location (or user local) clock
    bool auto_weather = false;   // Auto sync real-time weather from Open-Meteo for location
    bool auto_season = false;    // Auto sync hemisphere-aware season from location calendar
    int auto_cycle_mode = 3;     // Always 3 (real-time location/local clock)
    std::string location_name;
    double location_lat = 0.0;
    double location_lon = 0.0;
    bool location_valid = false;
    int location_utc_offset_sec = 0;
    int location_wmo_code = -1;
    float location_temp_c = 0.0f;
    double location_next_refresh_sec = -1.0;
    std::string location_status;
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

void syncSlEnvironmentForSunElev(float sun_elev)
{
    static int s_last_tod_bucket = -1;
    int bucket = 1; // 0=night, 1=noon, 2=morning, 3=evening
    if (sun_elev < -0.05f)      bucket = 0;
    else if (sun_elev < 0.12f)  bucket = 3;
    else if (sun_elev < 0.30f)  bucket = 2;
    else                        bucket = 1;

    if (bucket == s_last_tod_bucket) return;
    s_last_tod_bucket = bucket;

    const LLUUID* sky_id = &LLEnvironment::KNOWN_SKY_MIDDAY;
    if (bucket == 0)      sky_id = &LLEnvironment::KNOWN_SKY_MIDNIGHT;
    else if (bucket == 3) sky_id = &LLEnvironment::KNOWN_SKY_SUNSET;
    else if (bucket == 2) sky_id = &LLEnvironment::KNOWN_SKY_SUNRISE;

    LLEnvironment::instance().setEnvironment(LLEnvironment::ENV_LOCAL, *sky_id, 0);
    LLEnvironment::instance().setSelectedEnvironment(LLEnvironment::ENV_LOCAL);
}

void syncEnvToOcean()
{
    const LiveEnvState& env = liveEnvState();
    float sdir[3];
    computeSunDirFromAngles(env.sun_elev, env.sun_azim_deg, sdir);
    setLiveOceanEnvironment(env.zenith_rgb, env.horizon_rgb, env.sun_rgb, sdir);
    setLiveTerrainEnvironment(env.zenith_rgb, env.horizon_rgb, env.sun_rgb, sdir);
    setInRealmGlbSunDir(sdir);
    setInRealmGlbSeason(env.season_mode);
    syncSlEnvironmentForSunElev(env.sun_elev);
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
        env.sun_elev = -0.26f;
        env.moon_elev = 0.42f;
        env.star_density = 1.35f;
        env.aurora_intensity = 0.0f;
        env.moon_phase = 0.50f;
        env.cloud_density = 0.25f;
        env.zenith_rgb[0] = 0.008f; env.zenith_rgb[1] = 0.015f; env.zenith_rgb[2] = 0.048f;
        env.horizon_rgb[0] = 0.022f; env.horizon_rgb[1] = 0.040f; env.horizon_rgb[2] = 0.088f;
        env.sun_rgb[0] = 0.55f; env.sun_rgb[1] = 0.64f; env.sun_rgb[2] = 0.82f;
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
    static int s_pre_snow_season = 0;
    if (name == "snow")
    {
        if (env.season_mode != 3)
        {
            s_pre_snow_season = env.season_mode;
        }
        env.weather_mode = 3;
        env.season_mode = 3;
        setInRealmRainWetness(0.0f);
        env.cloud_density = 1.35f;
        env.haze_density = 0.35f;
        env.horizon_rgb[0] = 0.68f; env.horizon_rgb[1] = 0.72f; env.horizon_rgb[2] = 0.78f;
        env.zenith_rgb[0]  = 0.40f; env.zenith_rgb[1]  = 0.48f; env.zenith_rgb[2]  = 0.58f;
    }
    else
    {
        // Leaving Snow -> immediately clear snow from ground, SL floors, trees & mountains
        if (env.weather_mode == 3 || env.season_mode == 3)
        {
            env.season_mode = (s_pre_snow_season >= 0 && s_pre_snow_season <= 2) ? s_pre_snow_season : 0;
            clearInRealmSnowFootprints();
        }
        if (name == "overcast")
        {
            env.weather_mode = 1;
            env.cloud_density = 1.45f;
            env.haze_density = 0.25f;
            env.horizon_rgb[0] = 0.46f; env.horizon_rgb[1] = 0.50f; env.horizon_rgb[2] = 0.56f;
            env.zenith_rgb[0]  = 0.26f; env.zenith_rgb[1]  = 0.30f; env.zenith_rgb[2]  = 0.36f;
        }
        else if (name == "rain")
        {
            env.weather_mode = 2;
            env.cloud_density = 1.75f;
            env.haze_density = 0.55f;
            env.horizon_rgb[0] = 0.32f; env.horizon_rgb[1] = 0.38f; env.horizon_rgb[2] = 0.46f;
            env.zenith_rgb[0]  = 0.14f; env.zenith_rgb[1]  = 0.18f; env.zenith_rgb[2]  = 0.26f;
        }
        else if (name == "storm" || name == "thunder" || name == "雷雨")
        {
            env.weather_mode = 4;
            env.cloud_density = 2.25f;
            env.haze_density = 1.00f;
            env.horizon_rgb[0] = 0.20f; env.horizon_rgb[1] = 0.24f; env.horizon_rgb[2] = 0.32f;
            env.zenith_rgb[0]  = 0.06f; env.zenith_rgb[1]  = 0.09f; env.zenith_rgb[2]  = 0.16f;
            setInRealmGlbWindStrength(1.85f);
        }
        else
        {
            env.weather_mode = 0;
            env.cloud_density = 0.72f;
            env.haze_density = 0.0f;
            env.zenith_rgb[0] = 0.08f; env.zenith_rgb[1] = 0.26f; env.zenith_rgb[2] = 0.58f;
            env.horizon_rgb[0] = 0.42f; env.horizon_rgb[1] = 0.62f; env.horizon_rgb[2] = 0.78f;
        }
    }
    syncEnvToOcean();
}

void applySeasonMode(const std::string& name)
{
    LiveEnvState& env = liveEnvState();
    if (name == "summer" || name == "1" || name == "夏" || name == "夏天")
    {
        env.season_mode = 1;
        if (env.weather_mode == 3) env.weather_mode = 0;
    }
    else if (name == "autumn" || name == "fall" || name == "2" || name == "秋" || name == "秋天")
    {
        env.season_mode = 2;
        if (env.weather_mode == 3) env.weather_mode = 0;
    }
    else if (name == "random" || name == "random_tint" || name == "随机")
    {
        randomizeInRealmGlbSeasonColors();
        if (getInRealmGlbSeasonStrength() < 0.15f)
        {
            setInRealmGlbSeasonStrength(0.85f);
        }
        return;
    }
    else if (name == "reset" || name == "reset_tint" || name == "重置")
    {
        setInRealmGlbSeasonColorSeed(0);
        return;
    }
    else if (name == "winter" || name == "3" || name == "冬" || name == "冬天")
    {
        env.season_mode = 3;
    }
    else
    {
        env.season_mode = 0; // spring
        if (env.weather_mode == 3) env.weather_mode = 0;
    }
    syncEnvToOcean();
}

struct SlRoofOccluder {
    float cx = 0.0f;
    float cy = 0.0f;
    float cos_ny = 1.0f;
    float sin_ny = 0.0f;
    float hx = 0.5f;
    float hy = 0.5f;
    float top_z = -1e5f;
};

struct SlVerticalWall {
    float cx = 0.0f, cy = 0.0f, cz = 0.0f;
    float half_w = 0.5f, half_h = 0.5f;
    float tx = 1.0f, ty = 0.0f;
    float nx = 0.0f, ny = 1.0f;
    float is_glass = 0.0f;
};

struct SlRoofStore {
    std::mutex mtx;
    std::vector<SlRoofOccluder> roofs;
    std::vector<SlVerticalWall> walls;
};

SlRoofStore& slRoofStore() {
    static SlRoofStore s;
    return s;
}

// Procedural stereo Windows waveOut weather audio synthesizer (Rain loop + Lightning crackle + Rolling thunder)
namespace {
class ProceduralWeatherAudio {
public:
    void setTargetRainVolume(float vol, float wind_vol = 0.0f) {
        target_rain_vol_.store(std::clamp(vol, 0.0f, 1.0f), std::memory_order_relaxed);
        target_wind_vol_.store(std::clamp(wind_vol, 0.0f, 1.0f), std::memory_order_relaxed);
        if (vol > 0.01f || wind_vol > 0.01f) ensureStarted();
    }

    void triggerThunder(float dist_m) {
        ensureStarted();
        std::lock_guard<std::mutex> lk(thunder_mtx_);
        ThunderEvent ev;
        ev.elapsed = 0.0f;
        ev.delay = std::clamp(dist_m / 210.0f, 0.25f, 0.90f);
        ev.duration = 4.2f;
        ev.gain = std::clamp(1.15f - dist_m / 240.0f, 0.45f, 1.0f);
        ev.seed = rng_seed_ * 1664525u + 1013904223u;
        rng_seed_ = ev.seed;
        if (thunders_.size() >= 4) thunders_.erase(thunders_.begin());
        thunders_.push_back(ev);
    }

    void shutdown() {
        running_.store(false, std::memory_order_relaxed);
        if (worker_.joinable()) worker_.join();
    }

    ~ProceduralWeatherAudio() { shutdown(); }

private:
    struct ThunderEvent {
        float elapsed = 0.0f;
        float delay = 0.45f;
        float duration = 4.2f;
        float gain = 0.85f;
        uint32_t seed = 1;
    };

    void ensureStarted() {
#ifdef _WIN32
        bool expected = false;
        if (!started_.compare_exchange_strong(expected, true)) return;
        running_.store(true, std::memory_order_relaxed);
        worker_ = std::thread([this]() { this->audioThreadMain(); });
#endif
    }

#ifdef _WIN32
    void audioThreadMain() {
        constexpr DWORD kSampleRate = 44100;
        constexpr int kFrames = 2048;
        WAVEFORMATEX wfx = {};
        wfx.wFormatTag = WAVE_FORMAT_PCM;
        wfx.nChannels = 2;
        wfx.nSamplesPerSec = kSampleRate;
        wfx.wBitsPerSample = 16;
        wfx.nBlockAlign = wfx.nChannels * (wfx.wBitsPerSample / 8);
        wfx.nAvgBytesPerSec = wfx.nSamplesPerSec * wfx.nBlockAlign;

        HWAVEOUT hwo = nullptr;
        if (waveOutOpen(&hwo, WAVE_MAPPER, &wfx, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) {
            running_.store(false, std::memory_order_relaxed);
            return;
        }

        std::vector<int16_t> bufs[2];
        WAVEHDR hdrs[2] = {};
        for (int b = 0; b < 2; ++b) {
            bufs[b].assign(kFrames * 2, 0);
            hdrs[b].lpData = reinterpret_cast<LPSTR>(bufs[b].data());
            hdrs[b].dwBufferLength = static_cast<DWORD>(bufs[b].size() * sizeof(int16_t));
            waveOutPrepareHeader(hwo, &hdrs[b], sizeof(WAVEHDR));
            hdrs[b].dwFlags |= WHDR_DONE;
        }

        uint32_t rL = 0x12345678u, rR = 0x9ABCDEF1u;
        auto nextRand = [](uint32_t& s) -> float {
            s = s * 1664525u + 1013904223u;
            return (static_cast<float>((s >> 8) & 0xFFFFu) / 32767.5f) - 1.0f;
        };

        float b0L = 0, b1L = 0, b2L = 0, b0R = 0, b1R = 0, b2R = 0;
        float lp_th1 = 0.0f, lp_th2 = 0.0f, hp_crk = 0.0f, prev_crk = 0.0f;
        float wind_lp1 = 0.0f, wind_lp2 = 0.0f, wind_hp = 0.0f, wind_prev = 0.0f;
        float cur_rain_vol = 0.0f, cur_wind_vol = 0.0f;
        double wind_t = 0.0;
        const float dt = 1.0f / static_cast<float>(kSampleRate);

        while (running_.load(std::memory_order_relaxed)) {
            bool queued_any = false;
            for (int b = 0; b < 2; ++b) {
                if (!(hdrs[b].dwFlags & WHDR_DONE)) continue;
                queued_any = true;
                const float tgt_rain = target_rain_vol_.load(std::memory_order_relaxed);
                const float tgt_wind = target_wind_vol_.load(std::memory_order_relaxed);
                std::vector<ThunderEvent> local_th;
                size_t snapshot_count = 0;
                {
                    std::lock_guard<std::mutex> lk(thunder_mtx_);
                    local_th = thunders_;
                    snapshot_count = thunders_.size();
                }

                const bool active_audio = (tgt_rain > 0.002f || cur_rain_vol > 0.002f ||
                                           tgt_wind > 0.002f || cur_wind_vol > 0.002f || !local_th.empty());
                if (!active_audio) {
                    std::fill(bufs[b].begin(), bufs[b].end(), static_cast<int16_t>(0));
                } else {
                    for (int i = 0; i < kFrames; ++i) {
                        cur_rain_vol += (tgt_rain - cur_rain_vol) * 0.00018f;
                        cur_wind_vol += (tgt_wind - cur_wind_vol) * 0.00014f;
                        wind_t += static_cast<double>(dt);
                        const float wL = nextRand(rL);
                        const float wR = nextRand(rR);
                        b0L = 0.99765f * b0L + wL * 0.099046f;
                        b1L = 0.96300f * b1L + wL * 0.296516f;
                        b2L = 0.57000f * b2L + wL * 1.052691f;
                        const float rainL = (b0L + b1L + b2L + wL * 0.1848f) * 0.34f;

                        b0R = 0.99765f * b0R + wR * 0.099046f;
                        b1R = 0.96300f * b1R + wR * 0.296516f;
                        b2R = 0.57000f * b2R + wR * 1.052691f;
                        const float rainR = (b0R + b1R + b2R + wR * 0.1848f) * 0.34f;

                        // Soft breathing gust wind (band-passed ~180..420Hz)
                        const float gust = 0.45f + 0.35f * static_cast<float>(std::sin(wind_t * 0.42))
                                         + 0.20f * static_cast<float>(std::sin(wind_t * 1.13 + 1.4));
                        const float w_in = (wL + wR) * 0.5f;
                        wind_lp1 += (w_in - wind_lp1) * (0.022f + 0.020f * gust);
                        wind_lp2 += (wind_lp1 - wind_lp2) * (0.022f + 0.020f * gust);
                        wind_hp = 0.96f * (wind_hp + wind_lp2 - wind_prev);
                        wind_prev = wind_lp2;
                        const float wind_sig = wind_hp * gust * cur_wind_vol * 1.85f;

                        float outL = rainL * cur_rain_vol + wind_sig * 0.95f;
                        float outR = rainR * cur_rain_vol + wind_sig * 1.05f;

                        if (!local_th.empty()) {
                            float th_sig = 0.0f;
                            float crk_sig = 0.0f;
                            for (auto& ev : local_th) {
                                ev.elapsed += dt;
                                if (ev.elapsed < 0.16f) {
                                    const float cenv = std::exp(-ev.elapsed * 22.0f);
                                    const float snap = (std::fabs(wL) > 0.72f ? wL * 1.3f : wL * 0.45f);
                                    crk_sig += snap * cenv * ev.gain * 0.55f;
                                }
                                if (ev.elapsed >= ev.delay && ev.elapsed < ev.delay + ev.duration) {
                                    const float te = ev.elapsed - ev.delay;
                                    const float attack = std::min(1.0f, te * 6.0f);
                                    const float decay = std::exp(-te * 0.78f);
                                    const float roll = 0.55f + 0.45f * std::sin(te * 5.2f + static_cast<float>(ev.seed & 255u))
                                                     + 0.25f * std::sin(te * 11.7f + 1.3f);
                                    th_sig += wL * attack * decay * std::max(0.15f, roll) * ev.gain * 2.1f;
                                }
                            }
                            lp_th1 += (th_sig - lp_th1) * 0.014f;
                            lp_th2 += (lp_th1 - lp_th2) * 0.014f;
                            hp_crk = 0.88f * (hp_crk + crk_sig - prev_crk);
                            prev_crk = crk_sig;
                            outL += lp_th2 * 0.52f + hp_crk * 0.22f;
                            outR += lp_th2 * 0.52f + hp_crk * 0.22f;
                        }

                        outL = std::clamp(outL, -0.95f, 0.95f);
                        outR = std::clamp(outR, -0.95f, 0.95f);
                        bufs[b][i * 2 + 0] = static_cast<int16_t>(outL * 32000.0f);
                        bufs[b][i * 2 + 1] = static_cast<int16_t>(outR * 32000.0f);
                    }
                    if (!local_th.empty()) {
                        local_th.erase(
                            std::remove_if(local_th.begin(), local_th.end(),
                                [](const ThunderEvent& e) { return e.elapsed >= e.delay + e.duration; }),
                            local_th.end());
                        std::lock_guard<std::mutex> lk(thunder_mtx_);
                        if (thunders_.size() > snapshot_count) {
                            for (size_t k = snapshot_count; k < thunders_.size(); ++k) {
                                local_th.push_back(thunders_[k]);
                            }
                        }
                        thunders_ = std::move(local_th);
                    }
                }
                waveOutWrite(hwo, &hdrs[b], sizeof(WAVEHDR));
            }
            if (!queued_any) {
                Sleep(15);
            }
        }

        waveOutReset(hwo);
        for (int b = 0; b < 2; ++b) {
            waveOutUnprepareHeader(hwo, &hdrs[b], sizeof(WAVEHDR));
        }
        waveOutClose(hwo);
    }
#endif

    std::atomic<bool> started_{false};
    std::atomic<bool> running_{false};
    std::atomic<float> target_rain_vol_{0.0f};
    std::atomic<float> target_wind_vol_{0.0f};
    std::mutex thunder_mtx_;
    std::vector<ThunderEvent> thunders_;
    uint32_t rng_seed_ = 0x51A7F3C9u;
    std::thread worker_;
};

ProceduralWeatherAudio& weatherAudio() {
    static ProceduralWeatherAudio a;
    return a;
}
} // namespace

std::mutex& pendingTipsMutex()
{
    static std::mutex mtx;
    return mtx;
}

std::string& activeSceneOwnerUuid()
{
    static std::string s;
    return s;
}

std::unordered_map<std::string, TerrainLayerSpec>& activeCloudTerrainSpecs()
{
    static std::unordered_map<std::string, TerrainLayerSpec> m;
    return m;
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
    LLViewerParcelMgr* pmgr = LLViewerParcelMgr::getInstance();
    LLParcel* agent_parcel = pmgr ? pmgr->getAgentParcel() : nullptr;
    if (!agent_parcel)
    {
        return -1;
    }
    // Use SL's exact parcel bitmap test first (works for all parcel shapes and even when AABB is unpopulated)
    if (pmgr->inAgentParcel(pos_global))
    {
        return agent_parcel->getLocalID();
    }
    LLViewerRegion* region = gAgent.getRegion();
    if (!region)
    {
        return -1;
    }
    const LLVector3 pos_region = region->getPosRegionFromGlobal(pos_global);
    const LLVector3& pmin = agent_parcel->getAABBMin();
    const LLVector3& pmax = agent_parcel->getAABBMax();
    if (pmax.mV[VX] > pmin.mV[VX] + 0.5f && pmax.mV[VY] > pmin.mV[VY] + 0.5f &&
        pos_region.mV[VX] >= pmin.mV[VX] && pos_region.mV[VX] <= pmax.mV[VX] &&
        pos_region.mV[VY] >= pmin.mV[VY] && pos_region.mV[VY] <= pmax.mV[VY])
    {
        return agent_parcel->getLocalID();
    }
    return -1;
}

} // namespace

static std::atomic<bool> g_bridge_shutting_down{false};

static void syncInRealmFarClip(bool in_inrealm_mode)
{
    static bool s_clamped = false;
    static F32 s_saved_far_clip = 256.0f;
    static bool s_has_saved_far = false;
    static BOOL s_saved_water_refl = TRUE;
    static bool s_has_saved_water_refl = false;
    static BOOL s_saved_dof = FALSE;
    static bool s_has_saved_dof = false;
    static S32 s_saved_max_parts = 4096;
    static bool s_has_saved_max_parts = false;
    static S32 s_saved_bg_yield = 40;
    static bool s_has_saved_bg_yield = false;
    static U32 s_saved_max_complexity = 0;
    static bool s_has_saved_max_complexity = false;
    static U32 s_saved_max_non_impostors = 0;
    static bool s_has_saved_max_non_impostors = false;
    static U32 s_saved_max_tex_res = 2048;
    static bool s_has_saved_max_tex_res = false;
    static std::chrono::steady_clock::time_point s_last_vram_check = std::chrono::steady_clock::now();

    constexpr F32 kInRealmSlFarClip = 128.0f;
    constexpr F32 kMinVramRescueFarClip = 64.0f;
    constexpr S32 kInRealmMaxParts = 512;
    constexpr S32 kInRealmBgYieldMs = 40;
    constexpr U32 kInRealmMaxComplexity = 150000u;
    constexpr U32 kInRealmMaxNonImpostors = 12u;
    constexpr U32 kInRealmMaxSlTexRes = 1024u;

    if (in_inrealm_mode)
    {
        if (!s_clamped)
        {
            s_clamped = true;
            if (gSavedSettings.controlExists("RenderFarClip"))
            {
                const F32 cur = gSavedSettings.getF32("RenderFarClip");
                if (cur > kInRealmSlFarClip)
                {
                    s_saved_far_clip = cur;
                    s_has_saved_far = true;
                    gSavedSettings.setF32("RenderFarClip", kInRealmSlFarClip);
                }
            }
            // NOTE: Do NOT toggle RenderReflectionsEnabled or RenderDepthOfField at runtime!
            // In SL Viewer, changing RenderReflectionsEnabled triggers LLViewerShaderMgr::setShaders()
            // (recompiling 150+ shaders and freezing the main thread for ~20-25s), and changing
            // RenderDepthOfField triggers handleReleaseGLBufferChanged(). SL native water is already
            // skipped directly in pipeline.cpp via shouldRenderSlNativeWater() == false.
            (void)s_saved_water_refl;
            (void)s_has_saved_water_refl;
            (void)s_saved_dof;
            (void)s_has_saved_dof;
            if (gSavedSettings.controlExists("RenderMaxPartCount"))
            {
                const S32 cur = gSavedSettings.getS32("RenderMaxPartCount");
                if (cur > kInRealmMaxParts)
                {
                    s_saved_max_parts = cur;
                    s_has_saved_max_parts = true;
                    gSavedSettings.setS32("RenderMaxPartCount", kInRealmMaxParts);
                }
            }
            if (gSavedSettings.controlExists("BackgroundYieldTime"))
            {
                const S32 cur = gSavedSettings.getS32("BackgroundYieldTime");
                if (cur < kInRealmBgYieldMs)
                {
                    s_saved_bg_yield = cur;
                    s_has_saved_bg_yield = true;
                    gSavedSettings.setS32("BackgroundYieldTime", kInRealmBgYieldMs);
                }
            }
            if (gSavedSettings.controlExists("RenderAvatarMaxComplexity"))
            {
                const U32 cur = gSavedSettings.getU32("RenderAvatarMaxComplexity");
                if (cur == 0u || cur > kInRealmMaxComplexity)
                {
                    s_saved_max_complexity = cur;
                    s_has_saved_max_complexity = true;
                    gSavedSettings.setU32("RenderAvatarMaxComplexity", kInRealmMaxComplexity);
                }
            }
            if (gSavedSettings.controlExists("RenderAvatarMaxNonImpostors"))
            {
                const U32 cur = gSavedSettings.getU32("RenderAvatarMaxNonImpostors");
                if (cur == 0u || cur > kInRealmMaxNonImpostors)
                {
                    s_saved_max_non_impostors = cur;
                    s_has_saved_max_non_impostors = true;
                    gSavedSettings.setU32("RenderAvatarMaxNonImpostors", kInRealmMaxNonImpostors);
                }
            }
            if (gSavedSettings.controlExists("RenderMaxTextureResolution"))
            {
                const U32 cur = gSavedSettings.getU32("RenderMaxTextureResolution");
                if (cur == 0u || cur > kInRealmMaxSlTexRes)
                {
                    s_saved_max_tex_res = cur;
                    s_has_saved_max_tex_res = true;
                    gSavedSettings.setU32("RenderMaxTextureResolution", kInRealmMaxSlTexRes);
                }
            }
            LL_INFOS("InRealm") << "Applied InRealm auto low-memory clamps (FarClip=128m, SL WaterRefl=OFF, DOF=OFF, MaxParts=512, BgYield=40ms, MaxComplexity=150k, MaxNonImpostors=12, MaxTexRes=1024)." << LL_ENDL;
        }
        else
        {
            // Dynamic VRAM auto-rescue (Firestorm-style DiscardBias monitor, checked every 2.0s)
            const auto now = std::chrono::steady_clock::now();
            if (std::chrono::duration<float>(now - s_last_vram_check).count() >= 2.0f)
            {
                s_last_vram_check = now;
                if (gSavedSettings.controlExists("RenderFarClip"))
                {
                    const F32 bias = LLViewerTexture::sDesiredDiscardBias;
                    const F32 cur_far = gSavedSettings.getF32("RenderFarClip");
                    if (bias > 1.5f && cur_far > kMinVramRescueFarClip)
                    {
                        if (!s_has_saved_far)
                        {
                            s_saved_far_clip = cur_far;
                            s_has_saved_far = true;
                        }
                        const F32 next_far = std::max(kMinVramRescueFarClip, cur_far - 16.0f);
                        gSavedSettings.setF32("RenderFarClip", next_far);
                        LL_INFOS("InRealm") << "VRAM pressure (discard_bias=" << bias << "): stepping SL RenderFarClip down to " << next_far << "m." << LL_ENDL;
                    }
                    else if (bias < 0.8f && cur_far < kInRealmSlFarClip)
                    {
                        const F32 target_max = s_has_saved_far ? std::min(kInRealmSlFarClip, s_saved_far_clip) : kInRealmSlFarClip;
                        if (cur_far < target_max)
                        {
                            const F32 next_far = std::min(target_max, cur_far + 16.0f);
                            gSavedSettings.setF32("RenderFarClip", next_far);
                        }
                    }
                }
            }
        }
    }
    else if (s_clamped)
    {
        if (s_has_saved_far && gSavedSettings.controlExists("RenderFarClip"))
        {
            gSavedSettings.setF32("RenderFarClip", s_saved_far_clip);
        }
        if (s_has_saved_max_parts && gSavedSettings.controlExists("RenderMaxPartCount"))
        {
            gSavedSettings.setS32("RenderMaxPartCount", s_saved_max_parts);
        }
        if (s_has_saved_bg_yield && gSavedSettings.controlExists("BackgroundYieldTime"))
        {
            gSavedSettings.setS32("BackgroundYieldTime", s_saved_bg_yield);
        }
        if (s_has_saved_max_complexity && gSavedSettings.controlExists("RenderAvatarMaxComplexity"))
        {
            gSavedSettings.setU32("RenderAvatarMaxComplexity", s_saved_max_complexity);
        }
        if (s_has_saved_max_non_impostors && gSavedSettings.controlExists("RenderAvatarMaxNonImpostors"))
        {
            gSavedSettings.setU32("RenderAvatarMaxNonImpostors", s_saved_max_non_impostors);
        }
        if (s_has_saved_max_tex_res && gSavedSettings.controlExists("RenderMaxTextureResolution"))
        {
            gSavedSettings.setU32("RenderMaxTextureResolution", s_saved_max_tex_res);
        }
        s_clamped = false;
        s_has_saved_far = false;
        s_has_saved_water_refl = false;
        s_has_saved_dof = false;
        s_has_saved_max_parts = false;
        s_has_saved_bg_yield = false;
        s_has_saved_max_complexity = false;
        s_has_saved_max_non_impostors = false;
        s_has_saved_max_tex_res = false;
        LL_INFOS("InRealm") << "Restored SL render settings (FarClip, WaterRefl, DOF, MaxParts, BgYield, AvatarComplexity, MaxTexRes)." << LL_ENDL;
    }
}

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

    // Auto-recover desktop bottom toolbar / UI controls if a previous Sidecar mobile stream
    // disconnected or crashed while HideUIControls was persisted as true.
    if (gSavedSettings.controlExists("HideUIControls") && gSavedSettings.getBOOL("HideUIControls"))
    {
        gSavedSettings.setBOOL("HideUIControls", false);
        if (gViewerWindow)
        {
            gViewerWindow->setUIVisibility(true);
        }
        LL_INFOS("InRealm") << "Restored HideUIControls=false on startup (recovered from interrupted Sidecar stream)." << LL_ENDL;
    }

    LL_INFOS("InRealm") << "InRealmSlHostBridge::initialize api=" << cloud_api_base_
                        << " token_set=" << (!gateway_token_.empty())
                        << " self=" << self_avatar_id_ << LL_ENDL;

    if (!initialized_)
    {
        parcel_changed_conn_ = gAgent.addParcelChangedCallback(
            [this]() {
                if (this->controller_.mode() == ViewerRenderMode::InRealmParcelMode &&
                    LLFloaterReg::instanceVisible("inrealm_scene_builder"))
                {
                    LL_INFOS("InRealm") << "Scene Builder is open — keeping active InRealm scene loaded across parcel boundary." << LL_ENDL;
                    return;
                }
                this->onAgentParcelChanged();
            }
        );
        initialized_ = true;
    surface_walk_enabled_ = false;
    }

    g_bridge_shutting_down.store(false);
    onAgentParcelChanged();
}

void InRealmSlHostBridge::shutdown()
{
    g_bridge_shutting_down.store(true);
    syncInRealmFarClip(false);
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
    activeCloudTerrainSpecs().clear();
}

namespace {
struct DeferredInitialFetch {
    bool active = false;
    std::chrono::steady_clock::time_point run_at{};
    std::string region_name;
    std::string region_corner;
    std::string parcel_uuid;
    int parcel_local_id = 0;
};
DeferredInitialFetch& deferredInitialFetch() {
    static DeferredInitialFetch inst;
    return inst;
}
} // namespace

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
    // Launch immediately in an async coroutine during login/region init so network download
    // and CPU GLB decoding finish in parallel without blocking login or stalling the main thread
    // (GPU uploads are FPS-throttled and heightmap baking waits 2.5s after streaming completes).
    const std::string region_corner = corner_ss.str();
    LLCoros::instance().launch(
        "InRealmRegionScenesCoro",
        [this, region_name, region_corner, parcel_uuid, parcel_local_id]() {
            this->fetchAndApplyParcelLayersAsync(region_name, region_corner, parcel_uuid, parcel_local_id);
        }
    );
}

namespace {
std::mutex& parcelPrivateSceneHookMutex()
{
    static std::mutex m;
    return m;
}
std::function<void(const std::string&, int32_t)>& parcelPrivateSceneHook()
{
    static std::function<void(const std::string&, int32_t)> cb;
    return cb;
}
} // namespace

void setInRealmParcelPrivateSceneCallback(std::function<void(const std::string&, int32_t)> cb)
{
    std::lock_guard<std::mutex> lk(parcelPrivateSceneHookMutex());
    parcelPrivateSceneHook() = std::move(cb);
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
    if (g_bridge_shutting_down.load() || req_gen != parcel_request_generation_)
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
        std::vector<FloorLayerInfo> new_floor_layers;
        activeSceneOwnerUuid().clear();

        controller_.terrainRenderer().clearAll();
        controller_.waterRenderer().clearAll();
        activeCloudTerrainSpecs().clear();
        scene_builder_.clearCloudModels();

        if (layers_val && layers_val->is_array())
        {
            const auto& layers_arr = layers_val->as_array();

            // Multi-floor parcel rule: when multiple scenes exist on the same parcel,
            // ONLY display the single scene closest beneath the avatar's feet
            // (layer_z <= avatar_z + 5m, highest Z wins; fallback to nearest Z if below all layers).
            float avatar_z_region = 20.0f;
            if (LLViewerRegion* reg = gAgent.getRegion())
            {
                avatar_z_region = reg->getPosRegionFromGlobal(gAgent.getPositionGlobal()).mV[VZ];
            }
            int best_below_idx = -1;
            float best_below_z = -1e9f;
            int best_any_idx = -1;
            float best_any_dist = 1e9f;

            for (size_t idx = 0; idx < layers_arr.size(); ++idx)
            {
                if (!layers_arr[idx].is_object()) continue;
                const auto& cand = layers_arr[idx].as_object();
                const std::string cand_parcel = json_get_string(cand, "parcel_id");
                if (!cand_parcel.empty() && cand_parcel != parcel_uuid) continue;

                float cand_z = 20.0f;
                if (const auto* fa = cand.if_contains("fixed_altitude_m"); fa && !fa->is_null())
                {
                    cand_z = json_to_float(*fa, 20.0f);
                }
                else if (const auto* ap = cand.if_contains("anchor_position");
                         ap && ap->is_array() && ap->as_array().size() == 3)
                {
                    cand_z = json_to_float(ap->as_array()[2], 20.0f);
                }

                if (cand_z <= avatar_z_region + 5.0f && cand_z > best_below_z)
                {
                    best_below_z = cand_z;
                    best_below_idx = static_cast<int>(idx);
                }
                const float dist = std::fabs(cand_z - avatar_z_region);
                if (dist < best_any_dist)
                {
                    best_any_dist = dist;
                    best_any_idx = static_cast<int>(idx);
                }
            }
            const int chosen_layer_idx = (best_below_idx >= 0) ? best_below_idx : best_any_idx;

            for (size_t idx = 0; idx < layers_arr.size(); ++idx)
            {
                if (chosen_layer_idx >= 0 && static_cast<int>(idx) != chosen_layer_idx)
                {
                    continue;
                }
                const auto& layer_val = layers_arr[idx];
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
                current_scene_title_ = matched_title;
                current_scene_is_public_ = (json_get_string(layer, "visibility", "public") == "public");
                hide_outside = json_get_bool(layer, "hide_outside_parcel", true);

                BindingPlacementSpec binding_spec;
                binding_spec.placement_mode = json_get_string(layer, "placement_mode", "parcel_center");
                binding_spec.elevation_mode = json_get_string(layer, "elevation_mode", "parcel_ground");
                binding_spec.rotation_yaw_deg = json_get_float(layer, "rotation_yaw_deg", 0.0f);
                if (const auto* ap = layer.if_contains("anchor_position");
                    ap && ap->is_array() && ap->as_array().size() == 3)
                {
                    const auto& arr = ap->as_array();
                    binding_spec.anchor_position[0] = json_to_float(arr[0], 0.0f);
                    binding_spec.anchor_position[1] = json_to_float(arr[1], 0.0f);
                    binding_spec.anchor_position[2] = json_to_float(arr[2], 0.0f);
                }
                if (const auto* off = layer.if_contains("offset");
                    off && off->is_array() && off->as_array().size() == 3)
                {
                    const auto& arr = off->as_array();
                    binding_spec.offset[0] = json_to_float(arr[0], 0.0f);
                    binding_spec.offset[1] = json_to_float(arr[1], 0.0f);
                    binding_spec.offset[2] = json_to_float(arr[2], 0.0f);
                }
                if (const auto* fa = layer.if_contains("fixed_altitude_m"); fa && !fa->is_null())
                {
                    binding_spec.fixed_altitude_m = json_to_float(*fa, 0.0f);
                }

                SceneRootSpec root_spec;
                if (const auto* m_obj_val = layer.if_contains("manifest"); m_obj_val && m_obj_val->is_object())
                {
                    if (const auto* r_val = m_obj_val->as_object().if_contains("root"); r_val && r_val->is_object())
                    {
                        const auto& r_obj = r_val->as_object();
                        root_spec.id = json_get_string(r_obj, "id", "scene_root");
                        root_spec.rotation_yaw_deg = json_get_float(r_obj, "rotationYawDegrees", 0.0f);
                        root_spec.alignment = json_get_string(r_obj, "alignment", "parcel_center");
                        root_spec.elevation_mode = json_get_string(r_obj, "elevationMode", "parcel_ground");
                        if (const auto* pv = r_obj.if_contains("pivot");
                            pv && pv->is_array() && pv->as_array().size() == 3)
                        {
                            const auto& arr = pv->as_array();
                            root_spec.pivot[0] = json_to_float(arr[0], 0.0f);
                            root_spec.pivot[1] = json_to_float(arr[1], 0.0f);
                            root_spec.pivot[2] = json_to_float(arr[2], 0.0f);
                        }
                    }
                }

                // Compute parcel AABB center & native SL ground height (never InRealm terrain height).
                std::optional<std::array<float, 3>> parcel_center_and_ground;
                if (LLParcel* p = LLViewerParcelMgr::getInstance()->getAgentParcel())
                {
                    if (LLViewerRegion* reg = gAgent.getRegion())
                    {
                        const LLVector3 aabb_min = p->getAABBMin();
                        const LLVector3 aabb_max = p->getAABBMax();
                        const float cx = 0.5f * (aabb_min.mV[VX] + aabb_max.mV[VX]);
                        const float cy = 0.5f * (aabb_min.mV[VY] + aabb_max.mV[VY]);
                        const float gz = reg->getLand().resolveHeightRegion(cx, cy);
                        if (std::isfinite(cx) && std::isfinite(cy) && std::isfinite(gz))
                        {
                            parcel_center_and_ground = std::array<float, 3>{cx, cy, gz};
                        }
                    }
                }

                // Compute the single authoritative SceneRoot world transform once for all renderers.
                const ComputedRootTransform root_transform =
                    computeRootTransform(binding_spec, root_spec, parcel_center_and_ground);
                if (!root_transform.valid)
                {
                    LL_WARNS("InRealm") << "Skipping layer due to invalid SceneRoot transform: "
                                        << root_transform.error << LL_ENDL;
                    continue;
                }
                const std::array<float, 3> anchor = root_transform.world_root;

                // Track region-local anchor Z & floor radio stream for vertical culling (+80/-50m) and audio
                FloorLayerInfo fl;
                fl.anchor_z_region = anchor[2];
                fl.layer_radius_z = std::max(json_get_float(layer, "layer_radius_z", 60.0f), 1.0f);
                fl.audio_stream_url = json_get_string(layer, "audio_stream_url");
                if (!fl.audio_stream_url.empty())
                {
                    if (LLFloater* ctrl_fl = LLFloaterReg::findInstance("inrealm_control"))
                    {
                        if (auto* stream_edit = ctrl_fl->findChild<LLUICtrl>("input_inrealm_stream"))
                        {
                            if (stream_edit->getValue().asString().empty())
                            {
                                stream_edit->setValue(fl.audio_stream_url);
                            }
                        }
                    }
                }
                new_floor_layers.push_back(std::move(fl));

                const std::string layer_owner_uuid = json_get_string(layer, "owner_avatar_uuid");
                if (!layer_owner_uuid.empty())
                {
                    activeSceneOwnerUuid() = layer_owner_uuid;
                }

                // Auto-apply persisted shared env_settings so every visitor sees identical sky/ocean/aurora/filter!
                if (const auto* es = layer.if_contains("env_settings"); es && es->is_object() && !es->as_object().empty())
                {
                    const auto& o = es->as_object();
                    LiveEnvState& env = liveEnvState();
                    if (o.if_contains("wave"))            setLiveOceanWaveHeight(json_get_float(o, "wave", 0.48f));
                    if (o.if_contains("speed"))           setLiveOceanWaveSpeed(json_get_float(o, "speed", 1.05f));
                    if (o.if_contains("wave_dir"))        setLiveOceanWaveDirection(json_get_float(o, "wave_dir", 20.0f));
                    if (o.if_contains("water_mode"))      setLiveWaterMode(json_get_int(o, "water_mode", 0));
    if (o.if_contains("water_level_offset")) setLiveWaterLevelOffset(json_get_float(o, "water_level_offset", 0.0f));
                    if (o.if_contains("foam"))            setLiveOceanFoamScale(json_get_float(o, "foam", 1.25f));
                    if (o.if_contains("shore"))           setLiveOceanShoreWidth(json_get_float(o, "shore", 1.0f));
                    if (o.if_contains("opacity"))         setLiveOceanOpacity(json_get_float(o, "opacity", 0.94f));
                    if (o.if_contains("reflect"))         setLiveOceanReflectivity(json_get_float(o, "reflect", 0.92f));
                    if (o.if_contains("water_hue"))       setLiveOceanWaterHue(json_get_float(o, "water_hue", 0.25f));
                    if (o.if_contains("water_sky_sync"))  setLiveOceanSkySync(json_get_float(o, "water_sky_sync", 0.45f));
                    if (o.if_contains("glass_sea"))       setLiveOceanGlassSea(json_get_float(o, "glass_sea", 0.0f));
                    if (o.if_contains("seabed_range"))   setLiveOceanSeabedEnabled(json_get_float(o, "seabed_range", 25.0f));
                    else if (o.if_contains("seabed"))    setLiveOceanSeabedEnabled(json_get_float(o, "seabed", 25.0f));
                    if (o.if_contains("grass_height"))    setLiveGrassHeight(json_get_float(o, "grass_height", 0.44f));
                    if (o.if_contains("grass_wind"))      setLiveGrassWind(json_get_float(o, "grass_wind", 1.0f));
                    if (o.if_contains("glb_wind"))        setInRealmGlbWindStrength(json_get_float(o, "glb_wind", 0.60f));
                    if (o.if_contains("foliage_scale"))   setInRealmGlbFoliageScale(json_get_float(o, "foliage_scale", 1.00f));
                    if (o.if_contains("flowers"))         setLiveFlowerDensity(json_get_float(o, "flowers", 0.40f));
                    if (o.if_contains("slope"))           setLiveSlopeIntensity(json_get_float(o, "slope", 1.0f));
                    if (o.if_contains("sand_tint"))       setLiveSandTint(json_get_float(o, "sand_tint", 0.85f));
                    if (o.if_contains("terrain_shade"))   setLiveTerrainShade(json_get_float(o, "terrain_shade", 1.0f));
                    if (o.if_contains("ground_biome"))    setInRealmGroundBiome(json_get_int(o, "ground_biome", 0));
                    if (o.if_contains("cloud"))           env.cloud_density = std::clamp(json_get_float(o, "cloud", 0.72f), 0.0f, 2.5f);
                    if (o.if_contains("sun"))             env.sun_elev = std::clamp(json_get_float(o, "sun", 0.62f), -0.30f, 0.98f);
                    if (o.if_contains("sun_azim"))        env.sun_azim_deg = std::clamp(json_get_float(o, "sun_azim", 38.0f), 0.0f, 360.0f);
                    if (o.if_contains("moon_elev"))       env.moon_elev = std::clamp(json_get_float(o, "moon_elev", 0.42f), 0.05f, 0.92f);
                    if (o.if_contains("moon_azim"))       env.moon_azim_deg = std::clamp(json_get_float(o, "moon_azim", 48.0f), 0.0f, 360.0f);
                    if (o.if_contains("moon"))            env.moon_phase = std::clamp(json_get_float(o, "moon", 0.50f), 0.0f, 1.0f);
                    if (o.if_contains("stars"))           env.star_density = std::clamp(json_get_float(o, "stars", 0.85f), 0.0f, 2.0f);
                    if (o.if_contains("aurora"))          env.aurora_intensity = std::clamp(json_get_float(o, "aurora", 0.0f), 0.0f, 1.5f);
                    if (o.if_contains("haze"))            env.haze_density = std::clamp(json_get_float(o, "haze", 0.0f), 0.0f, 1.0f);
                    else                                  env.haze_density = 0.0f;
                    if (o.if_contains("filter_strength")) env.filter_strength = std::clamp(json_get_float(o, "filter_strength", 0.78f), 0.0f, 1.0f);
                    if (o.if_contains("weather_mode"))    env.weather_mode = json_get_int(o, "weather_mode", 0);
                    else                                  env.weather_mode = 0;
                    if (o.if_contains("season_mode"))     env.season_mode = std::clamp(json_get_int(o, "season_mode", 0), 0, 3);
                    else                                  env.season_mode = 0;
                    if (o.if_contains("auto_day_night"))  env.auto_day_night = (json_get_int(o, "auto_day_night", 0) != 0);
                    else                                  env.auto_day_night = false;
                    if (o.if_contains("auto_weather"))    env.auto_weather = (json_get_int(o, "auto_weather", 0) != 0);
                    else                                  env.auto_weather = false;
                    if (o.if_contains("auto_season"))     env.auto_season = (json_get_int(o, "auto_season", 0) != 0);
                    else                                  env.auto_season = false;
                    env.auto_cycle_mode = 3; // Real-time location/local clock only
                    if (o.if_contains("location_name"))   env.location_name = json_get_string(o, "location_name", "");
                    else                                  env.location_name.clear();
                    if (o.if_contains("location_lat"))    env.location_lat = static_cast<double>(json_get_float(o, "location_lat", 0.0f));
                    else                                  env.location_lat = 0.0;
                    if (o.if_contains("location_lon"))    env.location_lon = static_cast<double>(json_get_float(o, "location_lon", 0.0f));
                    else                                  env.location_lon = 0.0;
                    if (o.if_contains("location_valid"))  env.location_valid = (json_get_int(o, "location_valid", 0) != 0);
                    else                                  env.location_valid = false;
                    if (o.if_contains("location_utc_offset_sec")) env.location_utc_offset_sec = json_get_int(o, "location_utc_offset_sec", 0);
                    else                                  env.location_utc_offset_sec = 0;
                    env.location_next_refresh_sec = -1.0;
                    if (o.if_contains("season_strength")) setInRealmGlbSeasonStrength(json_get_float(o, "season_strength", 1.0f));
                    else                                  setInRealmGlbSeasonStrength(env.season_mode == 0 ? 0.0f : 1.0f);
                    if (o.if_contains("season_color_seed")) setInRealmGlbSeasonColorSeed(json_get_int(o, "season_color_seed", 0));
                    if (o.if_contains("grass_density"))   setInRealmGrassDensity(json_get_float(o, "grass_density", 0.55f));
                    if (o.if_contains("grass_height"))    setInRealmGrassHeight(json_get_float(o, "grass_height", 0.45f));
                    if (o.if_contains("grass_sway"))      setInRealmGrassSway(json_get_float(o, "grass_sway", 0.80f));
                    if (o.if_contains("grass_floor_elev")) setInRealmGrassMaxElev(json_get_float(o, "grass_floor_elev", 0.0f));
                    else                                   setInRealmGrassMaxElev(0.0f); // Ignore legacy ceiling "grass_max_elev" (e.g. 10.0)
                    if (o.if_contains("grass_flowers"))   setInRealmGrassFlowerRatio(json_get_float(o, "grass_flowers", 0.38f));
                    if (o.if_contains("grass_seed"))      setInRealmGrassSeed(json_get_int(o, "grass_seed", 1));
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
                    syncEnvToOcean();
                }

                // Convert region-local anchor coordinates into Viewer Agent render space
                std::array<float, 3> render_anchor = anchor;
                if (LLViewerRegion* cur_region = gAgent.getRegion())
                {
                    const LLVector3 anchor_agent = cur_region->getPosAgentFromRegion(
                        LLVector3(anchor[0], anchor[1], anchor[2])
                    );
                    render_anchor = {anchor_agent.mV[VX], anchor_agent.mV[VY], anchor_agent.mV[VZ]};
                    LL_INFOS("InRealm") << "Converted anchor to agent space: ("
                                        << render_anchor[0] << ", " << render_anchor[1] << ", " << render_anchor[2] << ")" << LL_ENDL;
                }

                const auto* man_val = layer.if_contains("manifest");
                const auto* assets_val = layer.if_contains("assets");
                const std::string manifest_str = man_val ? boost::json::serialize(*man_val) : "{}";
                const std::string assets_str = assets_val ? boost::json::serialize(*assets_val) : "[]";

                std::string load_err;
                const std::string layer_scene_id = json_get_string(layer, "scene_id");
                if (!loadDownloadedLayerAssets(
                        layer_scene_id,
                        json_get_int(layer, "revision_number", 1),
                        render_anchor,
                        root_transform.world_yaw_rad,
                        manifest_str,
                        assets_str,
                        load_err))
                {
                    LL_WARNS("InRealm") << "loadDownloadedLayerAssets failed for scene=" << layer_scene_id
                                        << ": " << load_err << LL_ENDL;
                    controller_.onSceneAssetLoadFailed(load_err);
                    return;
                }
                else
                {
                    bool ocean_enabled = true;
                    if (const auto* oe = layer.if_contains("ocean_enabled"); oe && oe->is_bool())
                    {
                        ocean_enabled = oe->as_bool();
                    }
                    std::string ground_type = json_get_string(layer, "ground_type");
                    if (ground_type.empty())
                    {
                        if (const auto* m_obj_val = layer.if_contains("manifest"); m_obj_val && m_obj_val->is_object())
                        {
                            ground_type = json_get_string(m_obj_val->as_object(), "ground_type");
                        }
                    }
                    if (ground_type.empty())
                    {
                        ground_type = ocean_enabled ? "ocean" : "none";
                    }
                    LLStringUtil::toLower(ground_type);
                    int target_biome = 0;
                    if (ground_type == "swiss_meadow" || ground_type == "grassland" || ground_type == "meadow") target_biome = 4;
                    else if (ground_type == "swiss_alpine" || ground_type == "alpine" || ground_type == "slope") target_biome = 5;
                    else if (ground_type == "snow_alpine" || ground_type == "snow") target_biome = 6;
                    else if (ground_type == "stream_valley" || ground_type == "stream") target_biome = 7;
                    else if (ground_type == "alpine_valley") target_biome = 11;
                    else if (ground_type == "desert_dunes" || ground_type == "desert") target_biome = 8;
                    else if (ground_type == "autumn_plains" || ground_type == "autumn") target_biome = 9;
                    else if (ground_type == "forest_glade" || ground_type == "forest") target_biome = 10;
                    else if (ground_type == "ocean" || ground_type == "none") target_biome = 0;
                    else target_biome = getInRealmGroundBiome();

                    if (target_biome >= 4)
                    {
                        controller_.waterRenderer().removeWaterLayer(layer_scene_id);
                        setInRealmGroundBiome(target_biome);
                        controller_.terrainRenderer().removeLayer("__sl_land_overlay__");
                        TerrainLayerSpec bg = buildBaseBiomeTerrainSpec(
                            "__ground_biome_surround__",
                            render_anchor,
                            root_transform.world_yaw_rad,
                            target_biome,
                            getLiveSlopeIntensity());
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
        }

        ParcelIsolationConfig cfg = controller_.parcelFilter().config();
        cfg.hide_outside_objects = hide_outside;
        cfg.hide_outside_avatars = hide_outside;
        controller_.parcelFilter().setConfig(cfg);

        const bool effective_has_scene = found_matching_parcel || g_local_basic_active;
        const std::string effective_title = found_matching_parcel
            ? matched_title
            : (g_local_basic_active ? "Basic" : "");
        LL_INFOS("InRealm") << "Applying parcel state: parcel=" << parcel_local_id
                            << " matched=" << found_matching_parcel
                            << " local_basic=" << g_local_basic_active
                            << " title=" << effective_title << LL_ENDL;
        controller_.onParcelChanged(parcel_uuid, parcel_local_id, effective_has_scene, effective_title);
        if (found_matching_parcel && isAgentAvatarValid())
        {
            // Trigger clean BOM/baked texture composite on initial parcel entry so head/hands never stay unbaked
            gAgentAvatarp->forceBakeAllTextures(false);
            // Automatically sync current_user_is_creator_ once on first parcel entry so Creators
            // can open Scene Builder (Ctrl+Alt+B) immediately without manually refreshing Official Scenes.
            static bool s_auto_role_synced = false;
            if (!s_auto_role_synced && !current_user_is_creator_)
            {
                s_auto_role_synced = true;
                fetchScenesListAsync(nullptr);
            }
        }

        // Auto-generate a 1:1 shape-conforming SL land overlay ONLY when there are no GLB scene models & no Base Biome ground
        if (getInRealmGroundBiome() < 4 && scene_builder_.itemsSnapshot().empty())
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

    // Also load any owner-placed Private Plant Pack Scene on this parcel for ALL visitors (no paywall/limit)
    if (!g_bridge_shutting_down.load() && req_gen == parcel_request_generation_)
    {
        std::function<void(const std::string&, int32_t)> cb;
        {
            std::lock_guard<std::mutex> lk(parcelPrivateSceneHookMutex());
            cb = parcelPrivateSceneHook();
        }
        if (cb)
        {
            cb(region_name, parcel_local_id);
        }
    }
}

bool InRealmSlHostBridge::loadDownloadedLayerAssets(
    const std::string& scene_id,
    int revision_number,
    const std::array<float, 3>& anchor_pos,
    float root_yaw_rad,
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
        terrain.rotation_yaw_rad = root_yaw_rad;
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
                    std::string sm_err;
                    if (!InRealmAssetLoader::decodeSplatmapPng(
                            sm_bytes, terrain.grid_width, terrain.grid_height, terrain.splat_weights, sm_err))
                    {
                        LL_WARNS("InRealm") << "Skipping splatmap for scene=" << scene_id << ": " << sm_err << LL_ENDL;
                        terrain.splat_weights.clear();
                    }
                }
            }
        }

        bool has_glb_models = false;
        bool has_glb_terrain = false;
        std::array<float, 3> glb_terrain_offset{0.0f, 0.0f, 0.0f};
        if (const auto* cv = manifest.if_contains("content"); cv && cv->is_object())
        {
            if (const auto* mv = cv->as_object().if_contains("models"); mv && mv->is_array() && !mv->as_array().empty())
            {
                has_glb_models = true;
                for (const auto& m_val : mv->as_array())
                {
                    if (!m_val.is_object()) continue;
                    const auto& mo = m_val.as_object();
                    const std::string ma = json_get_string(mo, "asset");
                    if (ma == "models/terrain.glb" ||
                        (ma.size() >= 12 && ma.compare(ma.size() - 12, 12, "/terrain.glb") == 0))
                    {
                        has_glb_terrain = true;
                        if (const auto* pa = mo.if_contains("position"); pa && pa->is_array() && pa->as_array().size() == 3)
                        {
                            const auto& arr = pa->as_array();
                            glb_terrain_offset = {
                                json_to_float(arr[0], 0.0f),
                                json_to_float(arr[1], 0.0f),
                                json_to_float(arr[2], 0.0f)
                            };
                        }
                        break;
                    }
                }
            }
        }
        if (!has_glb_models)
        {
            if (const auto* mv = manifest.if_contains("models"); mv && mv->is_array() && !mv->as_array().empty())
            {
                has_glb_models = true;
            }
        }

        const bool has_real_heightmap = (terrain.grid_width >= 4 && terrain.grid_height >= 4);
        // If the scene ships models/terrain.glb (which carries its own 1024x1024 PBR textures and exact
        // SetRootPoint-shifted position matching all trees/rocks), ALWAYS skip the duplicate heightmap.png
        // layer (which stays at local (0,0,0) and causes both double mountains and trees standing in water).
        if (manifest.if_contains("terrain") && !has_glb_terrain && (has_real_heightmap || !has_glb_models))
        {
            if (terrain.grid_width < 2 || terrain.grid_height < 2)
            {
                terrain.grid_width = 2;
                terrain.grid_height = 2;
                terrain.normalized_heights = {0.2f, 0.2f, 0.2f, 0.2f};
            }
            controller_.terrainRenderer().upsertLayer(terrain);
            if (has_glb_models)
            {
                controller_.terrainRenderer().removeLayer("__sl_land_overlay__");
            }
            activeCloudTerrainSpecs()[scene_id] = terrain;
        }
        else
        {
            if (has_glb_terrain)
            {
                LL_INFOS("InRealm") << "Skipping duplicate heightmap.png terrain for scene=" << scene_id
                                    << " because scene provides models/terrain.glb at offset=("
                                    << glb_terrain_offset[0] << ", "
                                    << glb_terrain_offset[1] << ", "
                                    << glb_terrain_offset[2] << ")" << LL_ENDL;
            }
            controller_.terrainRenderer().removeLayer(scene_id);
            if (has_glb_models)
            {
                controller_.terrainRenderer().removeLayer("__sl_land_overlay__");
            }
            activeCloudTerrainSpecs().erase(scene_id);
        }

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
                water.rotation_yaw_rad = root_yaw_rad;
                controller_.waterRenderer().upsertWaterLayer(water);
            }
        }
        else
        {
            WaterLayerSpec default_water;
            default_water.scene_id = scene_id;
            default_water.anchor_position = anchor_pos;
            default_water.rotation_yaw_rad = root_yaw_rad;
            default_water.size_meters = {512.0f, 512.0f};
            // For skybox scenes without explicit water (e.g. Private Scene on a high platform),
            // keep InRealm water at region sea level instead of flooding the skybox floor at anchor_pos[2].
            float sea_z = 20.0f;
            if (LLViewerRegion* wr = gAgent.getRegion())
            {
                sea_z = wr->getWaterHeight();
            }
            default_water.local_water_level_offset =
                (!has_glb_terrain && anchor_pos[2] > sea_z + 15.0f) ? (sea_z - anchor_pos[2]) : 0.0f;
            controller_.waterRenderer().upsertWaterLayer(default_water);
        }

        // Optional custom water/flowmap.png override (R/G=local flow dir, B=rapids speed); falls back to auto-baked valley flowmap
        std::string flowmap_path;
        if (const auto* t_val = manifest.if_contains("terrain"); t_val && t_val->is_object())
        {
            flowmap_path = json_get_string(t_val->as_object(), "flowmap");
        }
        if (flowmap_path.empty())
        {
            if (const auto* w_val = manifest.if_contains("water"); w_val && w_val->is_object())
            {
                flowmap_path = json_get_string(w_val->as_object(), "flowmap");
            }
        }
        if (flowmap_path.empty() && grants_by_path.find("water/flowmap.png") != grants_by_path.end())
        {
            flowmap_path = "water/flowmap.png";
        }
        if (!flowmap_path.empty())
        {
            auto fm_it = grants_by_path.find(flowmap_path);
            if (fm_it != grants_by_path.end())
            {
                std::vector<uint8_t> fm_bytes;
                std::string fm_err;
                if (InRealmAssetLoader::downloadAndVerifyGrant(fm_it->second, fm_bytes, fm_err) && !fm_bytes.empty())
                {
                    LLPointer<LLImagePNG> png = new LLImagePNG();
                    U8* buf = png->allocateData(static_cast<S32>(fm_bytes.size()));
                    if (buf)
                    {
                        std::memcpy(buf, fm_bytes.data(), fm_bytes.size());
                        LLPointer<LLImageRaw> raw = new LLImageRaw();
                        if (png->updateData() && png->decode(raw, 0.0f) && raw->getWidth() > 0 && raw->getHeight() > 0 && raw->getComponents() >= 3)
                        {
                            const int fw = raw->getWidth();
                            const int fh = raw->getHeight();
                            const int comps = raw->getComponents();
                            const U8* src = raw->getData();
                            std::vector<uint8_t> rgb(static_cast<size_t>(fw) * fh * 3);
                            for (size_t i = 0; i < static_cast<size_t>(fw) * fh; ++i)
                            {
                                rgb[i * 3 + 0] = src[i * comps + 0];
                                rgb[i * 3 + 1] = src[i * comps + 1];
                                rgb[i * 3 + 2] = src[i * comps + 2];
                            }
                            setCustomWaterFlowmapRgb(rgb, fw, fh);
                            LL_INFOS("InRealm") << "Loaded custom water flowmap: " << flowmap_path << " (" << fw << "x" << fh << ")" << LL_ENDL;
                        }
                    }
                }
            }
        }
        else
        {
            clearCustomWaterFlowmap();
        }

        g_active_scene_cap_season = false;
        const bool is_private_manifest =
            manifest.if_contains("visibility") && manifest.at("visibility").is_string() &&
            std::string(manifest.at("visibility").as_string().c_str()) == "private";
        if (const auto* caps_val = manifest.if_contains("capabilities"); caps_val && caps_val->is_object())
        {
            const auto& co = caps_val->as_object();
            const bool c_ocean = co.if_contains("ocean") && co.at("ocean").is_bool() && co.at("ocean").as_bool();
            const bool c_river = co.if_contains("river") && co.at("river").is_bool() && co.at("river").as_bool();
            const bool c_lake = (co.if_contains("lake") && co.at("lake").is_bool() && co.at("lake").as_bool()) ||
                                (co.if_contains("river_lake") && co.at("river_lake").is_bool() && co.at("river_lake").as_bool() && !c_river);
            g_active_scene_cap_season =
                (co.if_contains("season") && co.at("season").is_bool() && co.at("season").as_bool()) ||
                is_private_manifest;
            if (c_river && !c_ocean && !c_lake)
            {
                setLiveWaterMode(2); // Dedicated River/Stream rendering mode
            }
            else if (c_lake && !c_ocean)
            {
                setLiveWaterMode(1); // Dedicated Calm Lake rendering mode
            }
            else if (c_ocean && !c_lake && !c_river)
            {
                setLiveWaterMode(0);
            }
        }
        else if (is_private_manifest)
        {
            g_active_scene_cap_season = true;
        }
        if (!g_active_scene_cap_season)
        {
            LiveEnvState& env = liveEnvState();
            env.auto_season = false;
            env.season_mode = 0;
            setInRealmGlbSeason(0);
            setInRealmGlbSeasonStrength(0.0f);
        }
        if (const auto* mes = manifest.if_contains("env_settings"); mes && mes->is_object())
        {
            const auto& mo = mes->as_object();
            if (mo.if_contains("foliage_scale")) setInRealmGlbFoliageScale(json_get_float(mo, "foliage_scale", 1.0f));
            if (mo.if_contains("glb_wind"))      setInRealmGlbWindStrength(json_get_float(mo, "glb_wind", 0.60f));
            if (mo.if_contains("water_level_offset")) setLiveWaterLevelOffset(json_get_float(mo, "water_level_offset", 0.0f));
        }

        // Load GLB models from formatVersion 1 manifests (content.models)
        std::string water_asset_path;
        if (const auto* w_val = manifest.if_contains("water"); w_val && w_val->is_string())
        {
            water_asset_path.assign(w_val->as_string().c_str(), w_val->as_string().size());
        }
        scene_builder_.setCurrentCloudScene(scene_id, water_asset_path);
        scene_builder_.setAnchorPosition(anchor_pos);
        scene_builder_.setWorldYawRad(root_yaw_rad);
        if (const auto* content_val = manifest.if_contains("content"); content_val && content_val->is_object())
        {
            const auto& content_obj = content_val->as_object();
            if (const auto* models_val = content_obj.if_contains("models"); models_val && models_val->is_array())
            {
                scene_builder_.clearCloudModels();
                // Deduplicate downloads & GLB parsing per unique asset path (500 trees sharing 8 GLBs -> only 8 reads!)
                std::unordered_set<std::string> fetched_assets;
                for (const auto& m_val : models_val->as_array())
                {
                    if (!m_val.is_object()) continue;
                    const auto& m = m_val.as_object();
                    const std::string m_id = json_get_string(m, "id", "model");
                    const std::string m_name = json_get_string(m, "name", m_id);
                    const std::string m_asset = json_get_string(m, "asset");
                    auto it = grants_by_path.find(m_asset);
                    if (it == grants_by_path.end()) continue;

                    std::vector<uint8_t> glb_bytes;
                    if (fetched_assets.find(m_asset) == fetched_assets.end())
                    {
                        if (!InRealmAssetLoader::downloadAndVerifyGrant(it->second, glb_bytes, out_error))
                        {
                            return false;
                        }
                        fetched_assets.insert(m_asset);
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
        return true;
    }

    if (obj->isSelected())
    {
        return true;
    }

    // Vertical band culling: hide objects >80m above or >50m below active scene anchor_z
    if (!is_hud_or_attachment && !isRegionZWithinVerticalBand(obj->getPositionRegion().mV[VZ]))
    {
        return false;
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
    if (!isRegionZRangeWithinVerticalBand(rmin.mV[VZ], rmax.mV[VZ]))
    {
        return false;
    }
    const LLVector3& pmin = agent_parcel->getAABBMin();
    const LLVector3& pmax = agent_parcel->getAABBMax();
    // If parcel AABB is not yet populated/valid (0,0,0), fail-open so per-object inAgentParcel() handles visibility
    if (pmax.mV[VX] <= pmin.mV[VX] + 0.5f || pmax.mV[VY] <= pmin.mV[VY] + 0.5f)
    {
        return true;
    }

    const float obj_min_x = llmin(rmin.mV[VX], rmax.mV[VX]);
    const float obj_max_x = llmax(rmin.mV[VX], rmax.mV[VX]);
    const float obj_min_y = llmin(rmin.mV[VY], rmax.mV[VY]);
    const float obj_max_y = llmax(rmin.mV[VY], rmax.mV[VY]);

    if (obj_max_x >= pmin.mV[VX] && obj_min_x <= pmax.mV[VX] &&
        obj_max_y >= pmin.mV[VY] && obj_min_y <= pmax.mV[VY])
    {
        return true;
    }
    const LLVector3 center_reg = (rmin + rmax) * 0.5f;
    return LLViewerParcelMgr::getInstance()->inAgentParcel(region->getPosGlobalFromRegion(center_reg));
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

    // Vertical band culling: hide avatars >80m above or >50m below active scene anchor_z
    if (LLViewerRegion* region = gAgent.getRegion())
    {
        const float av_z_region = region->getPosRegionFromGlobal(avatar->getPositionGlobal()).mV[VZ];
        if (!isRegionZWithinVerticalBand(av_z_region))
        {
            return false;
        }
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
    // Hide SL's native water when an InRealm scene is active on the current parcel;
    // InRealm renders its own 4-Cascade FFT Ultra-Water + sky dome for InRealm scenes.
    // On parcels with no InRealm scene, allow SL native water to render normally.
    return !(controller_.mode() == ViewerRenderMode::InRealmParcelMode && controller_.parcelHasInRealmScene());
}

bool InRealmSlHostBridge::shouldRenderSlNativeTerrain() const
{
    return !(controller_.mode() == ViewerRenderMode::InRealmParcelMode && controller_.parcelHasInRealmScene());
}

bool InRealmSlHostBridge::shouldRenderSlNativeSky() const
{
    // Preserve SL native gSky / LLEnvironment sky and atmospheric lighting.
    return true;
}

void InRealmSlHostBridge::syncWaterAnchorFromBuilder()
{
    const auto anchor = scene_builder_.anchorPosition();
    const float yaw_rad = scene_builder_.worldYawRad();
    const auto existing = controller_.waterRenderer().layers();
    for (auto spec : existing)
    {
        spec.anchor_position = anchor;
        spec.rotation_yaw_rad = yaw_rad;
        controller_.waterRenderer().upsertWaterLayer(spec);
    }
    // Also move & rotate all loaded cloud scene terrain layers (e.g. Wolfgangsee heightmap) in lockstep with GLB + Water!
    for (auto& [sid, tspec] : activeCloudTerrainSpecs())
    {
        tspec.anchor_position = anchor;
        tspec.rotation_yaw_rad = yaw_rad;
        controller_.terrainRenderer().upsertLayer(tspec);
    }
    const int biome = getInRealmGroundBiome();
    if (biome >= 4)
    {
        TerrainLayerSpec bg = buildBaseBiomeTerrainSpec(
            "__ground_biome_surround__",
            anchor,
            yaw_rad,
            biome,
            getLiveSlopeIntensity());
        controller_.terrainRenderer().upsertLayer(bg);
    }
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
uniform float u_haze_density;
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
    if (u_haze_density > 0.001)
    {
        float haze_band = pow(1.0 - clamp(abs(dir.z), 0.0, 1.0), mix(3.2, 1.4, clamp(u_haze_density, 0.0, 1.0)));
        sky = mix(sky, u_horizon_color, clamp(haze_band * u_haze_density * 0.95, 0.0, 0.92));
    }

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
    GLint u_haze_density = -1;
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
    st.u_haze_density     = glGetUniformLocation(prog, "u_haze_density");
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

static bool isViewerWindowMinimized()
{
    return (gViewerWindow && gViewerWindow->getWindow() && gViewerWindow->getWindow()->getMinimized());
}

void InRealmSlHostBridge::renderSkyPass(double elapsed_seconds, const LLVector3& camera_pos_agent)
{
    syncInRealmFarClip(controller_.mode() == ViewerRenderMode::InRealmParcelMode);
    if (isViewerWindowMinimized())
    {
        return;
    }
    // Auto-detect teleport / region change / late-arriving parcel info (checked every ~1.0s)
    // so returning from another region always auto-rezzes the last bound scene without clicking Rez Scene.
    static double s_last_parcel_poll_sec = -10.0;
    static std::string s_last_seen_region;
    static std::string s_last_seen_parcel;
    static float s_last_seen_avatar_z = -1e9f;
    static bool s_was_builder_visible = false;
    const bool builder_visible = LLFloaterReg::instanceVisible("inrealm_scene_builder");
    if (initialized_ && s_was_builder_visible && !builder_visible)
    {
        s_was_builder_visible = false;
        // Hide 3D gizmo & root marker cleanly when Scene Builder closes;
        // NEVER reload the entire scene if the avatar is still in the same parcel!
        scene_builder_.setGizmoVisible(false);
        scene_builder_.setRootMarkerVisible(false);
        LLViewerRegion* reg = gAgent.getRegion();
        LLParcel* par = LLViewerParcelMgr::getInstance()->getAgentParcel();
        if (reg && par)
        {
            const std::string cur_reg = reg->getName();
            const std::string cur_par = par->getID().asString();
            if (!cur_reg.empty() && !cur_par.empty() &&
                !s_last_seen_parcel.empty() &&
                (cur_reg != s_last_seen_region || cur_par != s_last_seen_parcel))
            {
                s_last_seen_region = cur_reg;
                s_last_seen_parcel = cur_par;
                onAgentParcelChanged();
            }
        }
    }
    else
    {
        s_was_builder_visible = builder_visible;
    }
    // Helper: compute tm and hemisphere-aware season for active location (or local computer clock)
    auto getActiveLocationClock = [](const LiveEnvState& env, std::tm& out_tm, int& out_season) {
        const std::time_t now_t = std::time(nullptr);
        if (env.location_valid)
        {
            const std::time_t loc_t = now_t + static_cast<std::time_t>(env.location_utc_offset_sec);
#ifdef _WIN32
            gmtime_s(&out_tm, &loc_t);
#else
            gmtime_r(&loc_t, &out_tm);
#endif
        }
        else
        {
#ifdef _WIN32
            localtime_s(&out_tm, &now_t);
#else
            localtime_r(&now_t, &out_tm);
#endif
        }
        const int m = out_tm.tm_mon + 1; // 1..12
        int season = (m >= 3 && m <= 5) ? 0 :
                     ((m >= 6 && m <= 8) ? 1 :
                     ((m >= 9 && m <= 11) ? 2 : 3));
        if (env.location_valid && env.location_lat < 0.0)
        {
            season = (season + 2) % 4; // Southern hemisphere
        }
        out_season = season;
    };

    auto updateLocationUi = [](const std::string& status_msg, bool sync_checkboxes) {
        const char* targets[2] = { "inrealm_control", "inrealm_scene_settings" };
        for (const char* name : targets)
        {
            if (LLFloater* fl = LLFloaterReg::findInstance(name))
            {
                if (auto* st = fl->findChild<LLTextBox>("txt_inrealm_location_status"))
                {
                    st->setText(status_msg);
                }
                if (sync_checkboxes)
                {
                    LiveEnvState& e = liveEnvState();
                    if (auto* c = fl->findChild<LLCheckBoxCtrl>("chk_auto_day_night")) c->setValue(e.auto_day_night);
                    if (auto* c = fl->findChild<LLCheckBoxCtrl>("chk_auto_weather"))   c->setValue(e.auto_weather);
                    if (auto* c = fl->findChild<LLCheckBoxCtrl>("chk_auto_season"))
                    {
                        c->setVisible(g_active_scene_cap_season);
                        c->setEnabled(g_active_scene_cap_season);
                        c->setValue(g_active_scene_cap_season && e.auto_season);
                    }
                    if (auto* ed = fl->findChild<LLLineEditor>("input_inrealm_location"))
                    {
                        if (!e.location_name.empty()) ed->setText(e.location_name);
                    }
                }
            }
        }
    };

    auto mapWmoToWeatherMode = [](int wmo, float precip_mm, float rain_mm, float snow_cm) -> int {
        if (wmo == 0 || wmo == 1) return 0; // clear
        if (wmo == 2 || wmo == 3 || wmo == 45 || wmo == 48) return 1; // overcast/fog
        if (wmo >= 95) return 4; // thunderstorm
        if ((wmo >= 71 && wmo <= 77) || wmo == 85 || wmo == 86 || snow_cm > 0.05f) return 3; // snow
        // Light/moderate drizzle from Open-Meteo grid model (e.g. Chengdu wmo=51..55 with precip<0.5mm or rain==0) feels overcast/misty, NOT actual rain!
        if (wmo >= 51 && wmo <= 55 && (precip_mm < 0.5f || rain_mm < 0.1f)) return 1;
        if ((wmo >= 51 && wmo <= 67) || (wmo >= 80 && wmo <= 82)) return 2; // rain/showers
        return 0;
    };

    auto weatherModeZh = [](int wm) -> const char* {
        switch (wm)
        {
            case 1: return "Overcast/Fog";
            case 2: return "Rain";
            case 3: return "Snow";
            case 4: return "Thunderstorm";
            default: return "Clear";
        }
    };

    auto seasonZh = [](int s) -> const char* {
        switch (s)
        {
            case 1: return "Summer";
            case 2: return "Autumn";
            case 3: return "Winter";
            default: return "Spring";
        }
    };

    auto applyHourStateHelper = [](LiveEnvState& env, double hour_24) {
        while (hour_24 < 0.0) hour_24 += 24.0;
        while (hour_24 >= 24.0) hour_24 -= 24.0;
        const float ang = static_cast<float>((hour_24 - 6.0) / 24.0 * 6.28318530718);
        const float s_raw = std::sin(ang); // -1 midnight .. 0 sunrise/sunset .. +1 noon
        env.sun_elev = std::clamp(s_raw * 0.72f + (s_raw < 0.0f ? 0.0f : 0.04f), -0.30f, 0.85f);
        env.sun_azim_deg = static_cast<float>(std::fmod(hour_24 * 15.0 + 180.0, 360.0));
        env.moon_elev = std::clamp(-s_raw * 0.65f, 0.05f, 0.88f);
        env.moon_azim_deg = static_cast<float>(std::fmod(env.sun_azim_deg + 180.0, 360.0));

        auto lerp3 = [](float out[3], const float a[3], const float b[3], float t) {
            t = std::clamp(t, 0.0f, 1.0f);
            out[0] = a[0] + (b[0] - a[0]) * t;
            out[1] = a[1] + (b[1] - a[1]) * t;
            out[2] = a[2] + (b[2] - a[2]) * t;
        };
        const float kNightZ[3]   = {0.008f, 0.015f, 0.048f};
        const float kNightH[3]   = {0.022f, 0.040f, 0.088f};
        const float kNightS[3]   = {0.55f,  0.64f,  0.82f};
        const float kMornZ[3]    = {0.14f,  0.30f,  0.62f};
        const float kMornH[3]    = {0.86f,  0.64f,  0.50f};
        const float kMornS[3]    = {1.00f,  0.82f,  0.62f};
        const float kNoonZ[3]    = {0.08f,  0.26f,  0.58f};
        const float kNoonH[3]    = {0.42f,  0.62f,  0.78f};
        const float kNoonS[3]    = {1.00f,  0.95f,  0.86f};
        const float kEvenZ[3]    = {0.12f,  0.18f,  0.42f};
        const float kEvenH[3]    = {0.84f,  0.44f,  0.28f};
        const float kEvenS[3]    = {1.00f,  0.62f,  0.34f};

        if (hour_24 < 5.0 || hour_24 >= 20.0) {
            lerp3(env.zenith_rgb, kNightZ, kNightZ, 0.0f);
            lerp3(env.horizon_rgb, kNightH, kNightH, 0.0f);
            lerp3(env.sun_rgb, kNightS, kNightS, 0.0f);
            env.star_density = 1.35f;
        } else if (hour_24 < 7.5) {
            const float t = static_cast<float>((hour_24 - 5.0) / 2.5);
            lerp3(env.zenith_rgb, kNightZ, kMornZ, t);
            lerp3(env.horizon_rgb, kNightH, kMornH, t);
            lerp3(env.sun_rgb, kNightS, kMornS, t);
            env.star_density = 1.35f + (0.40f - 1.35f) * t;
        } else if (hour_24 < 10.5) {
            const float t = static_cast<float>((hour_24 - 7.5) / 3.0);
            lerp3(env.zenith_rgb, kMornZ, kNoonZ, t);
            lerp3(env.horizon_rgb, kMornH, kNoonH, t);
            lerp3(env.sun_rgb, kMornS, kNoonS, t);
            env.star_density = 0.40f + (0.30f - 0.40f) * t;
        } else if (hour_24 < 16.5) {
            lerp3(env.zenith_rgb, kNoonZ, kNoonZ, 0.0f);
            lerp3(env.horizon_rgb, kNoonH, kNoonH, 0.0f);
            lerp3(env.sun_rgb, kNoonS, kNoonS, 0.0f);
            env.star_density = 0.30f;
        } else if (hour_24 < 18.5) {
            const float t = static_cast<float>((hour_24 - 16.5) / 2.0);
            lerp3(env.zenith_rgb, kNoonZ, kEvenZ, t);
            lerp3(env.horizon_rgb, kNoonH, kEvenH, t);
            lerp3(env.sun_rgb, kNoonS, kEvenS, t);
            env.star_density = 0.30f + (0.85f - 0.30f) * t;
        } else {
            const float t = static_cast<float>((hour_24 - 18.5) / 1.5);
            lerp3(env.zenith_rgb, kEvenZ, kNightZ, t);
            lerp3(env.horizon_rgb, kEvenH, kNightH, t);
            lerp3(env.sun_rgb, kEvenS, kNightS, t);
            env.star_density = 0.85f + (1.35f - 0.85f) * t;
        }
        syncEnvToOcean();
    };

    auto launchLocationSync = [this, getActiveLocationClock, updateLocationUi, mapWmoToWeatherMode, weatherModeZh, seasonZh, applyHourStateHelper](const std::string& raw_query, bool enable_all_auto) {
        std::string query = raw_query;
        LLStringUtil::trim(query);
        const bool by_ip = query.empty();
        liveEnvState().location_status = by_ip ? "Detecting local weather by IP..." : ("Syncing " + query + "...");
        updateLocationUi(liveEnvState().location_status, false);

        auto urlEncode = [](const std::string& s) -> std::string {
            std::string out;
            out.reserve(s.size() * 3);
            static const char* kHex = "0123456789ABCDEF";
            for (unsigned char c : s)
            {
                if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                    c == '-' || c == '_' || c == '.' || c == '~')
                {
                    out.push_back(static_cast<char>(c));
                }
                else
                {
                    out.push_back('%');
                    out.push_back(kHex[(c >> 4) & 0xF]);
                    out.push_back(kHex[c & 0xF]);
                }
            }
            return out;
        };

        const std::string geo_url = by_ip
            ? "https://ipapi.co/json/"
            : ("https://geocoding-api.open-meteo.com/v1/search?name=" + urlEncode(query) + "&count=1&format=json");

        LLCoros::instance().launch("InRealmSyncLocationCoro", [this, geo_url, query, by_ip, enable_all_auto, getActiveLocationClock, updateLocationUi, mapWmoToWeatherMode, weatherModeZh, seasonZh, applyHourStateHelper]() {
            LLCore::HttpOptions::ptr_t options = std::make_shared<LLCore::HttpOptions>();
            options->setFollowRedirects(true);
            options->setRetries(1);
            options->setTimeout(15);
            LLCoreHttpUtil::HttpCoroutineAdapter::ptr_t adapter =
                std::make_shared<LLCoreHttpUtil::HttpCoroutineAdapter>("InRealmSyncLocation", LLCore::HttpRequest::DEFAULT_POLICY_ID);
            LLCore::HttpHeaders::ptr_t headers = std::make_shared<LLCore::HttpHeaders>();
            headers->append("Accept", "application/json");
            LLCore::HttpRequest::ptr_t req = std::make_shared<LLCore::HttpRequest>();

            double lat = 0.0, lon = 0.0;
            std::string display_name = query;
            bool need_geocode = true;
            if (!enable_all_auto && liveEnvState().location_valid && liveEnvState().location_name == query)
            {
                lat = liveEnvState().location_lat;
                lon = liveEnvState().location_lon;
                need_geocode = false;
            }

            if (need_geocode)
            {
                auto parseOpenMeteoGeo = [&](const LLSD& res, double& out_lat, double& out_lon, std::string& out_name) -> bool {
                    LLCore::HttpStatus st = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(
                        res[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS]);
                    if (!st) return false;
                    try
                    {
                        const auto& bin = res[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_RAW].asBinary();
                        auto jv = boost::json::parse(std::string(bin.begin(), bin.end()));
                        if (!jv.is_object() || !jv.as_object().if_contains("results") ||
                            !jv.as_object().at("results").is_array() || jv.as_object().at("results").as_array().empty())
                            return false;
                        const auto& r0 = jv.as_object().at("results").as_array()[0].as_object();
                        out_lat = static_cast<double>(json_get_float(r0, "latitude", 0.0f));
                        out_lon = static_cast<double>(json_get_float(r0, "longitude", 0.0f));
                        const std::string nm = json_get_string(r0, "name", query);
                        const std::string cc = json_get_string(r0, "country_code", "");
                        out_name = cc.empty() ? nm : (nm + ", " + cc);
                        return true;
                    }
                    catch (...) { return false; }
                };

                bool geo_ok = false;
                LLSD geo_res = adapter->getRawAndSuspend(req, geo_url, options, headers);
                if (by_ip)
                {
                    LLCore::HttpStatus geo_st = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(
                        geo_res[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS]);
                    if (geo_st)
                    {
                        try
                        {
                            const auto& bin = geo_res[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_RAW].asBinary();
                            auto jv = boost::json::parse(std::string(bin.begin(), bin.end()));
                            if (jv.is_object())
                            {
                                const auto& ro = jv.as_object();
                                lat = static_cast<double>(json_get_float(ro, "latitude", 0.0f));
                                lon = static_cast<double>(json_get_float(ro, "longitude", 0.0f));
                                if (std::fabs(lat) >= 0.0001 || std::fabs(lon) >= 0.0001)
                                {
                                    const std::string nm = json_get_string(ro, "city", "");
                                    const std::string cc = json_get_string(ro, "country_code", "");
                                    display_name = !nm.empty() ? (cc.empty() ? nm : (nm + ", " + cc)) : (cc.empty() ? "IP Location" : cc);
                                    geo_ok = true;
                                }
                            }
                        }
                        catch (...) {}
                    }
                }
                else
                {
                    geo_ok = parseOpenMeteoGeo(geo_res, lat, lon, display_name);
                    if (!geo_ok)
                    {
                        // Retry Open-Meteo with language=zh (handles native-language city names like Chengdu / Tokyo / Paris)
                        LLSD zh_res = adapter->getRawAndSuspend(req, geo_url + "&language=zh", options, headers);
                        geo_ok = parseOpenMeteoGeo(zh_res, lat, lon, display_name);
                    }
                    if (!geo_ok)
                    {
                        // Final global fallback: OpenStreetMap Nominatim (supports ALL languages worldwide)
                        const std::string nom_url =
                            "https://nominatim.openstreetmap.org/search?q=" +
                            geo_url.substr(geo_url.find("name=") + 5, geo_url.find("&count=") - (geo_url.find("name=") + 5)) +
                            "&format=json&limit=1";
                        LLCore::HttpHeaders::ptr_t nom_hdr = std::make_shared<LLCore::HttpHeaders>();
                        nom_hdr->append("Accept", "application/json");
                        nom_hdr->append("User-Agent", "InRealmViewer/1.0");
                        LLSD nom_res = adapter->getRawAndSuspend(req, nom_url, options, nom_hdr);
                        LLCore::HttpStatus nom_st = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(
                            nom_res[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS]);
                        if (nom_st)
                        {
                            try
                            {
                                const auto& bin = nom_res[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_RAW].asBinary();
                                auto jv = boost::json::parse(std::string(bin.begin(), bin.end()));
                                if (jv.is_array() && !jv.as_array().empty() && jv.as_array()[0].is_object())
                                {
                                    const auto& r0 = jv.as_array()[0].as_object();
                                    const std::string s_lat = json_get_string(r0, "lat", "");
                                    const std::string s_lon = json_get_string(r0, "lon", "");
                                    if (!s_lat.empty() && !s_lon.empty())
                                    {
                                        lat = std::atof(s_lat.c_str());
                                        lon = std::atof(s_lon.c_str());
                                        const std::string nm = json_get_string(r0, "name", query);
                                        display_name = nm.empty() ? query : nm;
                                        geo_ok = true;
                                    }
                                }
                            }
                            catch (...) {}
                        }
                    }
                }
                if (!geo_ok)
                {
                    liveEnvState().location_status = by_ip ? "IP geolocation failed; please enter a city name" : ("City not found: " + query);
                    updateLocationUi(liveEnvState().location_status, false);
                    return;
                }
            }

            const std::string wx_url = llformat(
                "https://api.open-meteo.com/v1/forecast?latitude=%.4f&longitude=%.4f&current=weather_code,temperature_2m,cloud_cover,precipitation,rain,showers,snowfall&timezone=auto",
                lat, lon);
            LLSD wx_res = adapter->getRawAndSuspend(req, wx_url, options, headers);
            LLCore::HttpStatus wx_st = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(
                wx_res[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS]);
            if (!wx_st)
            {
                liveEnvState().location_status = "Failed to fetch weather (network error)";
                updateLocationUi(liveEnvState().location_status, false);
                return;
            }
            try
            {
                const auto& bin = wx_res[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_RAW].asBinary();
                auto jv = boost::json::parse(std::string(bin.begin(), bin.end()));
                if (!jv.is_object())
                {
                    liveEnvState().location_status = "Failed to parse weather data";
                    updateLocationUi(liveEnvState().location_status, false);
                    return;
                }
                const auto& o = jv.as_object();
                const int utc_off = json_get_int(o, "utc_offset_seconds", 0);
                int wmo = 0;
                float temp_c = 20.0f;
                float cloud_pct = 30.0f;
                float precip_mm = 0.0f;
                float rain_mm = 0.0f;
                float snow_cm = 0.0f;
                if (const auto* cur = o.if_contains("current"); cur && cur->is_object())
                {
                    const auto& co = cur->as_object();
                    wmo = json_get_int(co, "weather_code", 0);
                    temp_c = json_get_float(co, "temperature_2m", 20.0f);
                    cloud_pct = json_get_float(co, "cloud_cover", 30.0f);
                    precip_mm = json_get_float(co, "precipitation", 0.0f);
                    rain_mm = json_get_float(co, "rain", 0.0f);
                    snow_cm = json_get_float(co, "snowfall", 0.0f);
                }

                LiveEnvState& env = liveEnvState();
                env.location_name = display_name;
                env.location_lat = lat;
                env.location_lon = lon;
                env.location_valid = true;
                env.location_utc_offset_sec = utc_off;
                env.location_wmo_code = wmo;
                env.location_temp_c = temp_c;
                env.location_next_refresh_sec = static_cast<double>(std::time(nullptr)) + 600.0;

                if (enable_all_auto)
                {
                    env.auto_day_night = true;
                    env.auto_weather = true;
                    env.auto_season = g_active_scene_cap_season;
                }
                if (!g_active_scene_cap_season)
                {
                    env.auto_season = false;
                }

                const int wm = mapWmoToWeatherMode(wmo, precip_mm, rain_mm, snow_cm);
                LL_INFOS("InRealm") << "Weather sync: " << display_name
                                    << " wmo=" << wmo << " temp=" << temp_c
                                    << " cloud=" << cloud_pct << " precip=" << precip_mm
                                    << " rain=" << rain_mm << " snow=" << snow_cm
                                    << " -> mode=" << wm << LL_ENDL;
                if (env.auto_weather)
                {
                    env.weather_mode = wm;
                    if (wm == 0)      { env.cloud_density = std::clamp(0.35f + cloud_pct * 0.0045f, 0.30f, 0.85f); env.haze_density = 0.0f; }
                    else if (wm == 1) { env.cloud_density = std::clamp(1.15f + cloud_pct * 0.005f, 1.15f, 1.65f); env.haze_density = 0.25f; }
                    else if (wm == 2) { env.cloud_density = 1.75f; env.haze_density = 0.55f; }
                    else if (wm == 3) { env.cloud_density = 1.45f; env.haze_density = 0.35f; }
                    else              { env.cloud_density = 2.20f; env.haze_density = 1.00f; }
                }

                std::tm loc_tm{};
                int loc_season = 0;
                getActiveLocationClock(env, loc_tm, loc_season);
                if (env.auto_day_night)
                {
                    const double h = static_cast<double>(loc_tm.tm_hour) +
                                     static_cast<double>(loc_tm.tm_min) / 60.0 +
                                     static_cast<double>(loc_tm.tm_sec) / 3600.0;
                    applyHourStateHelper(env, h);
                }
                if (env.auto_season && g_active_scene_cap_season)
                {
                    env.season_mode = loc_season;
                    setInRealmGlbSeason(loc_season);
                    setInRealmGlbSeasonStrength(1.0f);
                }

                if (env.auto_season && g_active_scene_cap_season)
                {
                    env.location_status = llformat("%s · %02d:%02d · %s %.0f°C · %s",
                        display_name.c_str(), loc_tm.tm_hour, loc_tm.tm_min,
                        weatherModeZh(wm), temp_c, seasonZh(loc_season));
                }
                else
                {
                    env.location_status = llformat("%s · %02d:%02d · %s %.0f°C",
                        display_name.c_str(), loc_tm.tm_hour, loc_tm.tm_min,
                        weatherModeZh(wm), temp_c);
                }
                updateLocationUi(env.location_status, enable_all_auto);
            }
            catch (...)
            {
                liveEnvState().location_status = "Weather data parse error";
                updateLocationUi(liveEnvState().location_status, false);
            }
        });
    };

    // Auto-cycle: Real-time clock, weather & hemisphere-aware season synced to Location (or local computer clock)
    {
        LiveEnvState& env = liveEnvState();
        if (controller_.mode() == ViewerRenderMode::InRealmParcelMode &&
            (env.auto_day_night || env.auto_weather || env.auto_season))
        {
            std::tm loc_tm{};
            int loc_season = 0;
            getActiveLocationClock(env, loc_tm, loc_season);

            if (env.auto_day_night)
            {
                const double hour_24 = static_cast<double>(loc_tm.tm_hour) +
                                       static_cast<double>(loc_tm.tm_min) / 60.0 +
                                       static_cast<double>(loc_tm.tm_sec) / 3600.0;
                applyHourStateHelper(env, hour_24);
            }

            if (env.auto_season && g_active_scene_cap_season && env.season_mode != loc_season)
            {
                env.season_mode = loc_season;
                setInRealmGlbSeason(loc_season);
                setInRealmGlbSeasonStrength(1.0f);
            }

            if (env.auto_weather)
            {
                static bool s_ip_auto_attempted = false;
                if (env.location_valid && !env.location_name.empty())
                {
                    const double now_epoch = static_cast<double>(std::time(nullptr));
                    if (env.location_next_refresh_sec < 0.0 || now_epoch >= env.location_next_refresh_sec)
                    {
                        env.location_next_refresh_sec = now_epoch + 600.0;
                        launchLocationSync(env.location_name, false);
                    }
                }
                else if (!s_ip_auto_attempted && env.location_name.empty())
                {
                    s_ip_auto_attempted = true;
                    launchLocationSync("", false);
                }
            }
        }
    }

    // Smooth rain wetness ramp (1.0 during Rain/Storm, smoothly evaporates over ~25s when dry)
    static double s_last_wet_sec = -1.0;
    {
        const double dt = (s_last_wet_sec >= 0.0 && elapsed_seconds >= s_last_wet_sec)
            ? std::min(elapsed_seconds - s_last_wet_sec, 0.25) : 0.016;
        s_last_wet_sec = elapsed_seconds;
        const int wm = liveEnvState().weather_mode;
        const bool is_raining = (wm == 2 || wm == 4);
        float w = getInRealmRainWetness();
        if (is_raining) {
            w = std::min(1.0f, w + static_cast<float>(dt) * 0.18f);
        } else {
            w = std::max(0.0f, w - static_cast<float>(dt) * 0.04f); // ~25s smooth evaporation
        }
        setInRealmRainWetness(w);
        setInRealmWeatherSnow(wm == 3 ? 1.0f : 0.0f);
    }

    // Update procedural rain + soft gust wind audio volume (gentle & atmospheric)
    {
        float target_rain_audio = 0.0f;
        float target_wind_audio = 0.0f;
        if (controller_.mode() == ViewerRenderMode::InRealmParcelMode)
        {
            const int wm = liveEnvState().weather_mode;
            if (wm == 2)      { target_rain_audio = 0.28f; target_wind_audio = 0.16f; }
            else if (wm == 4) { target_rain_audio = 0.48f; target_wind_audio = 0.28f; }
        }
        weatherAudio().setTargetRainVolume(target_rain_audio, target_wind_audio);
    }

    // Record snow footprints for walking avatar in Snow / Winter mode (10-minute / 600s lifetime)
    if (controller_.mode() == ViewerRenderMode::InRealmParcelMode)
    {
        const auto& env = liveEnvState();
        const bool snowy = (env.weather_mode == 3);
        if (snowy && !gAgent.getFlying())
        {
            static LLVector3 s_last_step_pos(0.0f, 0.0f, -1e5f);
            static bool s_step_right = false;
            const LLVector3 av_pos = gAgent.getPositionAgent();
            const float dx = av_pos.mV[VX] - s_last_step_pos.mV[VX];
            const float dy = av_pos.mV[VY] - s_last_step_pos.mV[VY];
            const float dist2 = dx * dx + dy * dy;
            if (s_last_step_pos.mV[VZ] < -1e4f || dist2 >= 0.46f * 0.46f)
            {
                float foot_z = av_pos.mV[VZ] - 0.85f;
                float glb_z = 0.0f;
                if (scene_builder_.sampleGlbSurfaceHeight(av_pos.mV[VX], av_pos.mV[VY], glb_z))
                {
                    if (std::fabs(glb_z - (av_pos.mV[VZ] - 0.85f)) < 1.6f)
                    {
                        foot_z = glb_z;
                    }
                }
                // Snap footprint cleanly onto exposed outdoor SL floor top_z (and skip if indoors under a roof!)
                bool under_roof = false;
                {
                    auto& rs = slRoofStore();
                    std::lock_guard<std::mutex> lk(rs.mtx);
                    float best_floor_z = -1e5f;
                    for (const auto& rf : rs.roofs)
                    {
                        const float rdx = av_pos.mV[VX] - rf.cx;
                        const float rdy = av_pos.mV[VY] - rf.cy;
                        const float lx = rdx * rf.cos_ny - rdy * rf.sin_ny;
                        const float ly = rdx * rf.sin_ny + rdy * rf.cos_ny;
                        if (std::fabs(lx) <= rf.hx && std::fabs(ly) <= rf.hy)
                        {
                            if (rf.top_z > av_pos.mV[VZ] + 0.5f)
                            {
                                under_roof = true;
                            }
                            else if (std::fabs(rf.top_z - foot_z) < 0.85f && rf.top_z > best_floor_z)
                            {
                                best_floor_z = rf.top_z;
                            }
                        }
                    }
                    if (best_floor_z > -1e4f)
                    {
                        foot_z = best_floor_z;
                    }
                }
                if (!under_roof)
                {
                    const LLVector3 fwd = gAgent.getAtAxis();
                    const float yaw = std::atan2(fwd.mV[VY], fwd.mV[VX]);
                    const float side = s_step_right ? -0.11f : 0.11f;
                    const float fx = av_pos.mV[VX] - std::sin(yaw) * side;
                    const float fy = av_pos.mV[VY] + std::cos(yaw) * side;
                    const double now_fp = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
                    addInRealmSnowFootprint(fx, fy, foot_z, yaw, now_fp, s_step_right);
                    s_step_right = !s_step_right;
                }
                s_last_step_pos = av_pos;
            }
        }
    }

    // Periodically scan grounded SL buildings/floors & roofs in the current parcel (every ~0.5s)
    // so GPU 3D meadow grass carves out underneath SL houses AND physical rain never leaks through roofs!
    static double s_last_grass_scan_sec = -10.0;
    if (controller_.mode() == ViewerRenderMode::InRealmParcelMode &&
        (elapsed_seconds - s_last_grass_scan_sec >= 0.5 || elapsed_seconds < s_last_grass_scan_sec))
    {
        s_last_grass_scan_sec = elapsed_seconds;
        std::vector<GrassCutoutObb> cutouts;
        cutouts.reserve(64);
        std::vector<SlRoofOccluder> roofs;
        roofs.reserve(96);
        std::vector<SlVerticalWall> walls;
        walls.reserve(96);
        const auto anchor = scene_builder_.anchorPosition();
        const float av_z_scan = gAgent.getPositionAgent().mV[VZ];
        // Use avatar's actual altitude band so skyboxes (e.g. Z=802m) are never skipped when water is at Z=20m!
        float base_z = (std::fabs(anchor[2] - av_z_scan) <= 25.0f && anchor[2] > 0.1f)
            ? anchor[2]
            : std::max(av_z_scan - 0.85f, 0.0f);
        auto* parcel_mgr = LLViewerParcelMgr::getInstance();
        const S32 num_objs = gObjectList.getNumObjects();
        std::vector<GrassCutoutObb> large_cutouts;
        std::vector<GrassCutoutObb> small_cutouts;
        large_cutouts.reserve(64);
        small_cutouts.reserve(64);
        for (S32 i = 0; i < num_objs; ++i)
        {
            LLViewerObject* obj = gObjectList.getObject(i);
            if (!obj || obj->isDead() || obj->isAvatar() || obj->isAttachment())
            {
                continue;
            }
            if (obj->getPCode() != LL_PCODE_VOLUME)
            {
                continue;
            }
            if (parcel_mgr && !parcel_mgr->inAgentParcel(obj->getPositionGlobal()))
            {
                continue;
            }
            const LLVector3 pos = obj->getPositionAgent();
            const LLVector3 scl = obj->getScale();
            if (scl.mV[VX] < 0.7f && scl.mV[VY] < 0.7f)
            {
                continue;
            }
            const float min_z = pos.mV[VZ] - scl.mV[VZ] * 0.5f;
            const float max_z = pos.mV[VZ] + scl.mV[VZ] * 0.5f;
            if (min_z > base_z + 45.0f || max_z < base_z - 2.0f)
            {
                continue;
            }
            const LLQuaternion rot = obj->getRenderRotation();
            F32 roll = 0.0f, pitch = 0.0f, yaw = 0.0f;
            rot.getEulerAngles(&roll, &pitch, &yaw);

            // Transform all 3 local axes into world space so 90-degree rotated glass/walls are classified accurately!
            LLVector3 axes[3] = {
                LLVector3(1.0f, 0.0f, 0.0f) * rot,
                LLVector3(0.0f, 1.0f, 0.0f) * rot,
                LLVector3(0.0f, 0.0f, 1.0f) * rot
            };
            float halfs[3] = { scl.mV[VX] * 0.5f, scl.mV[VY] * 0.5f, scl.mV[VZ] * 0.5f };
            // Find thinnest axis
            int thin_i = 0;
            if (halfs[1] < halfs[thin_i]) thin_i = 1;
            if (halfs[2] < halfs[thin_i]) thin_i = 2;
            const int u_i = (thin_i + 1) % 3;
            const int v_i = (thin_i + 2) % 3;
            const LLVector3& thin_ax = axes[thin_i];
            const float thin_h = halfs[thin_i];

            // Only thin vertical glass panes (total thickness <= 0.08m -> half_t <= 0.041m) get rain streaks!
            const bool is_vertical_panel = (std::fabs(thin_ax.mV[VZ]) < 0.35f && thin_h <= 0.041f &&
                                            std::max(halfs[u_i], halfs[v_i]) >= 0.45f);
            const bool is_horizontal_slab = (std::fabs(thin_ax.mV[VZ]) > 0.72f &&
                                             halfs[u_i] >= 0.40f && halfs[v_i] >= 0.40f);

            if (is_horizontal_slab && roofs.size() < 96)
            {
                // True horizontal floor/roof: compute world-space horizontal orientation & exact top Z
                const float world_top_z = pos.mV[VZ]
                    + std::fabs(axes[0].mV[VZ]) * halfs[0]
                    + std::fabs(axes[1].mV[VZ]) * halfs[1]
                    + std::fabs(axes[2].mV[VZ]) * halfs[2];
                const float u_yaw = std::atan2(axes[u_i].mV[VY], axes[u_i].mV[VX]);
                SlRoofOccluder rf;
                rf.cx = pos.mV[VX];
                rf.cy = pos.mV[VY];
                rf.cos_ny = std::cos(-u_yaw);
                rf.sin_ny = std::sin(-u_yaw);
                rf.hx = std::clamp(halfs[u_i] + 0.08f, 0.35f, 64.0f);
                rf.hy = std::clamp(halfs[v_i] + 0.08f, 0.35f, 64.0f);
                rf.top_z = world_top_z;
                roofs.push_back(rf);
            }
            else if (is_vertical_panel && walls.size() < 96)
            {
                // Single exterior face only for thin vertical glass pane (<= 0.05m thick)
                const bool u_is_vert = (std::fabs(axes[u_i].mV[VZ]) > std::fabs(axes[v_i].mV[VZ]));
                const int h_i = u_is_vert ? v_i : u_i;
                const int z_i = u_is_vert ? u_i : v_i;
                LLVector3 t_vec(axes[h_i].mV[VX], axes[h_i].mV[VY], 0.0f);
                const float t_len = t_vec.length();
                LLVector3 n_vec(thin_ax.mV[VX], thin_ax.mV[VY], 0.0f);
                const float n_len = n_vec.length();
                if (t_len > 0.1f && n_len > 0.1f && halfs[z_i] >= 0.45f)
                {
                    t_vec /= t_len;
                    n_vec /= n_len;
                    const float offset = thin_h + 0.012f;
                    SlVerticalWall vw;
                    vw.cx = pos.mV[VX] + n_vec.mV[VX] * offset;
                    vw.cy = pos.mV[VY] + n_vec.mV[VY] * offset;
                    vw.cz = pos.mV[VZ];
                    vw.half_w = std::min(halfs[h_i], 32.0f);
                    vw.half_h = std::min(halfs[z_i], 24.0f);
                    vw.tx = t_vec.mV[VX];
                    vw.ty = t_vec.mV[VY];
                    vw.nx = n_vec.mV[VX];
                    vw.ny = n_vec.mV[VY];
                    vw.is_glass = 1.0f;
                    walls.push_back(vw);
                }
            }
            else if (scl.mV[VX] >= 1.5f && scl.mV[VY] >= 1.5f && roofs.size() < 96)
            {
                // Chunky 3D building / mesh house bounding box -> still acts as rain roof occluder
                SlRoofOccluder rf;
                rf.cx = pos.mV[VX];
                rf.cy = pos.mV[VY];
                rf.cos_ny = std::cos(-yaw);
                rf.sin_ny = std::sin(-yaw);
                rf.hx = std::clamp(scl.mV[VX] * 0.5f + 0.10f, 0.35f, 64.0f);
                rf.hy = std::clamp(scl.mV[VY] * 0.5f + 0.10f, 0.35f, 64.0f);
                rf.top_z = max_z;
                roofs.push_back(rf);
            }

            if (min_z <= base_z + 12.0f && max_z >= base_z - 3.0f)
            {
                GrassCutoutObb obb;
                obb.cx = pos.mV[VX];
                obb.cy = pos.mV[VY];
                if (is_horizontal_slab)
                {
                    const float u_yaw = std::atan2(axes[u_i].mV[VY], axes[u_i].mV[VX]);
                    obb.half_x = std::clamp(halfs[u_i] + 0.28f, 0.4f, 64.0f);
                    obb.half_y = std::clamp(halfs[v_i] + 0.28f, 0.4f, 64.0f);
                    obb.yaw_rad = u_yaw;
                }
                else
                {
                    obb.half_x = std::clamp(scl.mV[VX] * 0.5f + 0.25f, 0.4f, 64.0f);
                    obb.half_y = std::clamp(scl.mV[VY] * 0.5f + 0.25f, 0.4f, 64.0f);
                    obb.yaw_rad = yaw;
                }
                if (std::max(obb.half_x, obb.half_y) >= 1.4f)
                {
                    if (large_cutouts.size() < 64) large_cutouts.push_back(obb);
                }
                else
                {
                    if (small_cutouts.size() < 64) small_cutouts.push_back(obb);
                }
            }
        }
        // Always prioritize large floors/houses first so small furniture never crowds out floor cutouts!
        cutouts = std::move(large_cutouts);
        for (const auto& sc : small_cutouts)
        {
            if (cutouts.size() >= 64) break;
            cutouts.push_back(sc);
        }
        setInRealmGrassCutouts(cutouts);
        {
            const int cn = std::min(static_cast<int>(cutouts.size()), 64);
            float xy_yaw[64 * 4] = {};
            float half2[64 * 2] = {};
            for (int ci = 0; ci < cn; ++ci)
            {
                xy_yaw[ci * 4 + 0] = cutouts[ci].cx;
                xy_yaw[ci * 4 + 1] = cutouts[ci].cy;
                xy_yaw[ci * 4 + 2] = std::cos(-cutouts[ci].yaw_rad);
                xy_yaw[ci * 4 + 3] = std::sin(-cutouts[ci].yaw_rad);
                half2[ci * 2 + 0]  = cutouts[ci].half_x;
                half2[ci * 2 + 1]  = cutouts[ci].half_y;
            }
            setTerrainGrassCutoutsRaw(xy_yaw, half2, cn);
        }
        {
            auto& rs = slRoofStore();
            std::lock_guard<std::mutex> lk(rs.mtx);
            rs.roofs = std::move(roofs);
            rs.walls = std::move(walls);
        }
    }

    if (initialized_ && (elapsed_seconds - s_last_parcel_poll_sec >= 1.0 || elapsed_seconds < s_last_parcel_poll_sec))
    {
        s_last_parcel_poll_sec = elapsed_seconds;
        LLViewerRegion* reg = gAgent.getRegion();
        LLParcel* par = LLViewerParcelMgr::getInstance()->getAgentParcel();
        if (reg && par)
        {
            const std::string cur_reg = reg->getName();
            const std::string cur_par = par->getID().asString();
            const float cur_z = reg->getPosRegionFromGlobal(gAgent.getPositionGlobal()).mV[VZ];
            const bool moved_floor = (s_last_seen_avatar_z > -1e8f && std::fabs(cur_z - s_last_seen_avatar_z) >= 25.0f);
            if (!cur_reg.empty() && !cur_par.empty() &&
                (cur_reg != s_last_seen_region || cur_par != s_last_seen_parcel || moved_floor))
            {
                if (controller_.mode() == ViewerRenderMode::InRealmParcelMode &&
                    LLFloaterReg::instanceVisible("inrealm_scene_builder"))
                {
                    // Keep active scene loaded while flying/editing in Scene Builder
                }
                else
                {
                    s_last_seen_region = cur_reg;
                    s_last_seen_parcel = cur_par;
                    s_last_seen_avatar_z = cur_z;
                    onAgentParcelChanged();
                }
            }
        }
    }

    // Poll unpaid 5-minute trial status every 15s (1-min warning toast + auto-derez on expiry).
    if (initialized_ && controller_.mode() == ViewerRenderMode::InRealmParcelMode)
    {
        pollTrialStatusIfNeeded(this, elapsed_seconds);
    }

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
    if (st.u_haze_density >= 0) glUniform1f(st.u_haze_density, env.haze_density);
    glUniform1f(st.u_moon_phase, env.moon_phase);
    setInRealmHaze(env.haze_density, env.horizon_rgb);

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

void renderWeatherParticles(double elapsed_seconds, const LLVector3& camera_pos_agent, const InRealmSceneBuilder& scene_builder)
{
    const int mode = liveEnvState().weather_mode;
    if (mode < 2 || !gUIProgram.mProgramObject)
    {
        return;
    }

    const bool is_snow = (mode == 3);
    const bool is_storm = (mode == 4);
    const int count = is_storm ? 460 : (is_snow ? 200 : 240);
    const float t = static_cast<float>(elapsed_seconds);
    const float area = 36.0f;
    const float height = 18.0f;
    const float fall_speed = is_snow ? 1.8f : (is_storm ? 10.5f : 7.5f);
    const float streak_len = is_snow ? 0.14f : (is_storm ? 0.95f : 0.65f);
    const float slant_x = is_storm ? -0.18f : (is_snow ? 0.06f : -0.05f);
    const LLColor4U col = is_snow
        ? LLColor4U(LLColor4(0.92f, 0.95f, 1.0f, 0.72f))
        : LLColor4U(LLColor4(0.72f, 0.88f, 0.92f, is_storm ? 0.42f : 0.34f));

    LLGLState blend_state(GL_BLEND, GL_TRUE);
    LLGLState cull_state(GL_CULL_FACE, GL_FALSE);
    gGL.setSceneBlendType(LLRender::BT_ALPHA);
    // Preserve dst alpha (SL HDR Glow/Bloom channel) so bright rain/snow never triggers white bloom
    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);
    LLGLDepthTest depth_test(GL_TRUE, GL_FALSE, GL_LEQUAL);
    gGL.setColorMask(true, false);

    gGL.matrixMode(LLRender::MM_MODELVIEW);
    gGL.pushMatrix();
    gGL.loadMatrix(gGLModelView);

    // Ensure SL's shader cache is synchronized after raw OpenGL puddle/wall passes
    LLGLSLShader::unbind();
    gUIProgram.bind();
    if (LLViewerFetchedTexture::sWhiteImagep.notNull())
    {
        gGL.getTexUnit(0)->bind(LLViewerFetchedTexture::sWhiteImagep, true);
    }

    std::vector<SlRoofOccluder> roofs;
    {
        auto& rs = slRoofStore();
        std::lock_guard<std::mutex> lk(rs.mtx);
        roofs = rs.roofs;
    }
    auto sampleRoofTopZ = [&](float wx, float wy) -> float {
        float top_z = -1e5f;
        float glb_z = 0.0f;
        if (scene_builder.sampleGlbSurfaceHeight(wx, wy, glb_z))
        {
            top_z = glb_z;
        }
        for (const auto& rf : roofs)
        {
            const float dx = wx - rf.cx;
            const float dy = wy - rf.cy;
            const float lx = dx * rf.cos_ny - dy * rf.sin_ny;
            const float ly = dx * rf.sin_ny + dy * rf.cos_ny;
            if (std::fabs(lx) <= rf.hx && std::fabs(ly) <= rf.hy)
            {
                if (rf.top_z > top_z) top_z = rf.top_z;
            }
        }
        return top_z;
    };

    if (is_snow)
    {
        // Lush swirling billboard snowflakes (batched <= 2700 verts/call so SL gGL immediate buffer never overflows!)
        const int snow_count = 960;
        const float snow_area = 26.0f;
        const float snow_h = 14.0f;
        const LLVector3 cam_right(static_cast<float>(gGLModelView[0]), static_cast<float>(gGLModelView[4]), static_cast<float>(gGLModelView[8]));
        const LLVector3 cam_up(static_cast<float>(gGLModelView[1]), static_cast<float>(gGLModelView[5]), static_cast<float>(gGLModelView[9]));

        int batch_verts = 0;
        gGL.begin(LLRender::TRIANGLES);
        for (int i = 0; i < snow_count; ++i)
        {
            const float seed1 = std::sin(static_cast<float>(i) * 12.9898f) * 43758.5453f;
            const float seed2 = std::sin(static_cast<float>(i) * 78.233f) * 24634.6345f;
            const float seed3 = std::sin(static_cast<float>(i) * 39.425f) * 19371.1234f;
            const float seed4 = std::sin(static_cast<float>(i) * 91.137f) * 31415.9265f;
            const float fx = (seed1 - std::floor(seed1)) - 0.5f;
            const float fy = (seed2 - std::floor(seed2)) - 0.5f;
            const float fz = (seed3 - std::floor(seed3));
            const float fs = (seed4 - std::floor(seed4));

            const float spd = 0.85f + fs * 1.15f;
            const float drift_x = std::sin(t * (0.75f + fs * 0.6f) + static_cast<float>(i) * 1.37f) * 1.15f + t * 0.35f;
            const float drift_y = std::cos(t * (0.65f + fs * 0.5f) + static_cast<float>(i) * 0.91f) * 0.95f;
            const float wx_rel = std::fmod(fx * snow_area + drift_x + snow_area * 100.0f, snow_area) - snow_area * 0.5f;
            const float wy_rel = std::fmod(fy * snow_area + drift_y + snow_area * 100.0f, snow_area) - snow_area * 0.5f;
            const float x = camera_pos_agent.mV[VX] + wx_rel;
            const float y = camera_pos_agent.mV[VY] + wy_rel;
            const float z_norm = std::fmod(fz - t * (spd / snow_h), 1.0f);
            const float z_wrap = (z_norm < 0.0f) ? (z_norm + 1.0f) : z_norm;
            const float z = camera_pos_agent.mV[VZ] + (z_wrap - 0.35f) * snow_h;

            const float roof_z = sampleRoofTopZ(x, y);
            if (roof_z > -1e4f && z <= roof_z + 0.04f) continue;

            const float dist2 = wx_rel * wx_rel + wy_rel * wy_rel + (z - camera_pos_agent.mV[VZ]) * (z - camera_pos_agent.mV[VZ]);
            if (dist2 < 0.9f * 0.9f) continue;

            if (batch_verts >= 2700)
            {
                gGL.end();
                gGL.flush();
                gGL.begin(LLRender::TRIANGLES);
                batch_verts = 0;
            }

            const float dist = std::sqrt(dist2);
            const float r = (0.018f + fs * 0.022f) * (1.0f + dist * 0.012f);
            const float alpha = (0.76f + 0.20f * fs) * std::clamp((dist - 0.9f) * 0.70f, 0.0f, 1.0f);
            const LLColor4U center_c(LLColor4(0.98f, 0.99f, 1.0f, alpha));
            const LLColor4U edge_c(LLColor4(0.90f, 0.95f, 1.0f, alpha * 0.32f));
            const LLVector3 cpos(x, y, z);
            constexpr int kHex = 6;
            for (int k = 0; k < kHex; ++k)
            {
                const float a0 = static_cast<float>(k) * (6.2831853f / kHex);
                const float a1 = static_cast<float>(k + 1) * (6.2831853f / kHex);
                const LLVector3 p0 = cpos + cam_right * (std::cos(a0) * r) + cam_up * (std::sin(a0) * r);
                const LLVector3 p1 = cpos + cam_right * (std::cos(a1) * r) + cam_up * (std::sin(a1) * r);
                gGL.color4ubv(center_c.mV); gGL.texCoord2f(0.5f, 0.5f); gGL.vertex3fv(cpos.mV);
                gGL.color4ubv(edge_c.mV);   gGL.texCoord2f(0.5f, 0.5f); gGL.vertex3fv(p0.mV);
                gGL.color4ubv(edge_c.mV);   gGL.texCoord2f(0.5f, 0.5f); gGL.vertex3fv(p1.mV);
            }
            batch_verts += kHex * 3;
        }
        gGL.end();
    }
    else
    {
        // Clear, distance-compensated tapered raindrops (batched <= 2700 verts/call + front-facing winding!)
        const int rain_count = is_storm ? 1080 : 760;
        const float rain_area = 24.0f;
        const float rain_h = 15.0f;
        const float day_bright = std::clamp((liveEnvState().sun_elev + 0.16f) / 0.34f, 0.48f, 1.0f);
        const LLVector3 cam_right(static_cast<float>(gGLModelView[0]), static_cast<float>(gGLModelView[4]), static_cast<float>(gGLModelView[8]));

        int batch_verts = 0;
        gGL.begin(LLRender::TRIANGLES);
        for (int i = 0; i < rain_count; ++i)
        {
            const float seed1 = std::sin(static_cast<float>(i) * 12.9898f) * 43758.5453f;
            const float seed2 = std::sin(static_cast<float>(i) * 78.233f) * 24634.6345f;
            const float seed3 = std::sin(static_cast<float>(i) * 39.425f) * 19371.1234f;
            const float seed4 = std::sin(static_cast<float>(i) * 91.137f) * 31415.9265f;
            const float fx = (seed1 - std::floor(seed1)) - 0.5f;
            const float fy = (seed2 - std::floor(seed2)) - 0.5f;
            const float fz = (seed3 - std::floor(seed3));
            const float fs = (seed4 - std::floor(seed4));

            const float spd = fall_speed * (0.78f + fs * 0.48f);
            // Soft, slightly larger teardrops (clear without turning into harsh white lines)
            const float len = (is_storm ? 0.56f : 0.42f) * (0.68f + fs * 0.55f);
            const float sx_tilt = slant_x * (0.80f + fs * 0.45f);

            const float z_norm = std::fmod(fz - t * (spd / rain_h), 1.0f);
            const float z_wrap = (z_norm < 0.0f) ? (z_norm + 1.0f) : z_norm;
            const float z = camera_pos_agent.mV[VZ] + (z_wrap - 0.35f) * rain_h;
            // Align horizontal wind drift strictly with the raindrop streak angle (slope = dx / -dz)
            const float wind_slope = slant_x;
            float rx = std::fmod(fx * rain_area + (1.0f - z_wrap) * rain_h * wind_slope, rain_area);
            if (rx >  rain_area * 0.5f) rx -= rain_area;
            if (rx < -rain_area * 0.5f) rx += rain_area;
            const float ry = fy * rain_area;
            const float x = camera_pos_agent.mV[VX] + rx;
            const float y = camera_pos_agent.mV[VY] + ry;
            (void)sx_tilt;

            const float dist2 = rx * rx + ry * ry;
            if (dist2 < 0.85f * 0.85f) continue;

            // Physical collision: never penetrate SL roofs/floors or InRealm GLB surfaces
            const float roof_z = sampleRoofTopZ(x, y);
            if (roof_z > -1e4f && z <= roof_z + 0.02f) continue;
            const float z_bot = (roof_z > -1e4f) ? std::max(z - len, roof_z + 0.02f) : (z - len);

            if (batch_verts >= 2700)
            {
                gGL.end();
                gGL.flush();
                gGL.begin(LLRender::TRIANGLES);
                batch_verts = 0;
            }

            const float dist = std::sqrt(dist2);
            const float dist_fade = std::clamp(1.0f - dist / (rain_area * 0.58f), 0.18f, 1.0f);
            const float head_a = (is_storm ? 0.44f : 0.32f) * (0.58f + 0.42f * fs) * dist_fade * (0.65f + 0.35f * day_bright);
            const float half_w = (0.011f + fs * 0.007f) * (1.0f + dist * 0.035f);
            const LLColor4U tail_c(LLColor4(0.72f * day_bright, 0.82f * day_bright, 0.92f * day_bright, head_a * 0.06f));
            const LLColor4U head_c(LLColor4(0.80f * day_bright, 0.89f * day_bright, 0.97f * day_bright, head_a));

            const float drop_dz = std::max(0.0f, z - z_bot);
            const LLVector3 p_top(x, y, z);
            const LLVector3 p_bot(x + drop_dz * wind_slope, y, z_bot);
            const LLVector3 hw = cam_right * half_w;
            const LLVector3 hw_t = cam_right * (half_w * 0.40f);

            const LLVector3 tl = p_top - hw_t;
            const LLVector3 tr = p_top + hw_t;
            const LLVector3 bl = p_bot - hw;
            const LLVector3 br = p_bot + hw;

            // Front-facing CCW winding (tl -> bl -> br, tl -> br -> tr)
            gGL.color4ubv(tail_c.mV); gGL.texCoord2f(0.5f, 0.5f); gGL.vertex3fv(tl.mV);
            gGL.color4ubv(head_c.mV); gGL.texCoord2f(0.5f, 0.5f); gGL.vertex3fv(bl.mV);
            gGL.color4ubv(head_c.mV); gGL.texCoord2f(0.5f, 0.5f); gGL.vertex3fv(br.mV);
            gGL.color4ubv(tail_c.mV); gGL.texCoord2f(0.5f, 0.5f); gGL.vertex3fv(tl.mV);
            gGL.color4ubv(head_c.mV); gGL.texCoord2f(0.5f, 0.5f); gGL.vertex3fv(br.mV);
            gGL.color4ubv(tail_c.mV); gGL.texCoord2f(0.5f, 0.5f); gGL.vertex3fv(tr.mV);
            batch_verts += 6;
        }
        gGL.end();

        gGL.begin(LLRender::LINES);
        const int splash_count = is_storm ? 42 : 24;
        const float splash_area = 26.0f;
        for (int s = 0; s < splash_count; ++s)
        {
            const float seed_s = std::sin(static_cast<float>(s) * 91.731f) * 43758.5453f;
            const float fs = seed_s - std::floor(seed_s);
            const float rate_s = 1.1f + fs * 1.4f;
            const float ph_tot = t * rate_s + fs * 17.3f;
            const float ph_raw = std::fmod(ph_tot, 1.0f);
            const int cycle = static_cast<int>(std::floor(ph_tot));
            const float gate_v = std::sin(static_cast<float>(s * 19 + cycle * 43) * 12.9898f) * 43758.5453f;
            if ((gate_v - std::floor(gate_v)) < 0.32f) continue; // random gaps so ripples are not metronomic
            const float h1 = std::sin(static_cast<float>(s * 31 + cycle * 17) * 12.9898f) * 43758.5453f;
            const float h2 = std::sin(static_cast<float>(s * 47 + cycle * 23) * 78.233f) * 24634.6345f;
            const float h3 = std::sin(static_cast<float>(s * 59 + cycle * 13) * 39.425f) * 19371.1234f;
            const float fr3 = h3 - std::floor(h3);
            const float sx = camera_pos_agent.mV[VX] + ((h1 - std::floor(h1)) - 0.5f) * splash_area;
            const float sy = camera_pos_agent.mV[VY] + ((h2 - std::floor(h2)) - 0.5f) * splash_area;
            const float sz = sampleRoofTopZ(sx, sy);
            if (sz < -1e4f) continue;

            const float alpha = (1.0f - ph_raw) * (is_storm ? 0.26f : 0.18f) * (0.45f + 0.55f * day_bright);
            const LLColor4U scol(LLColor4(0.74f * day_bright, 0.84f * day_bright, 0.92f * day_bright, alpha));
            const float r = 0.02f + ph_raw * (0.09f + fr3 * 0.14f);
            const float z0 = sz + 0.022f;
            constexpr int kRing = 8;
            for (int k = 0; k < kRing; ++k)
            {
                const float a0 = static_cast<float>(k) * (6.2831853f / static_cast<float>(kRing));
                const float a1 = static_cast<float>(k + 1) * (6.2831853f / static_cast<float>(kRing));
                gGL.color4ubv(scol.mV);
                gGL.texCoord2f(0.5f, 0.5f); gGL.vertex3f(sx + std::cos(a0) * r, sy + std::sin(a0) * r, z0);
                gGL.color4ubv(scol.mV);
                gGL.texCoord2f(0.5f, 0.5f); gGL.vertex3f(sx + std::cos(a1) * r, sy + std::sin(a1) * r, z0);
            }
            if (ph_raw < 0.50f)
            {
                const float arc = std::sin((ph_raw / 0.50f) * 3.14159265f) * 0.11f;
                for (int d = 0; d < 3; ++d)
                {
                    const float da = static_cast<float>(d) * 2.094395f + static_cast<float>(s);
                    const float dr = 0.018f + ph_raw * 0.065f;
                    gGL.color4ubv(scol.mV);
                    gGL.texCoord2f(0.5f, 0.5f); gGL.vertex3f(sx + std::cos(da) * dr * 0.4f, sy + std::sin(da) * dr * 0.4f, z0);
                    gGL.color4ubv(scol.mV);
                    gGL.texCoord2f(0.5f, 0.5f); gGL.vertex3f(sx + std::cos(da) * dr, sy + std::sin(da) * dr, z0 + arc);
                }
            }
        }
        gGL.end();
    }

    // Thunderstorm rolling thunder audio (visual lightning bolts removed per user preference)
    if (is_storm)
    {
        static double s_next_thunder_sec = 0.0;
        static uint32_t s_thunder_seed = 0x7A219B5Du;
        if (s_next_thunder_sec <= 0.0 || elapsed_seconds >= s_next_thunder_sec)
        {
            s_thunder_seed = s_thunder_seed * 1664525u + 1013904223u;
            const float u2 = static_cast<float>((s_thunder_seed >> 8) & 0xFFFFu) / 65535.0f;
            s_thunder_seed = s_thunder_seed * 1664525u + 1013904223u;
            const float u3 = static_cast<float>((s_thunder_seed >> 8) & 0xFFFFu) / 65535.0f;
            const float dist = 85.0f + u2 * 85.0f;
            s_next_thunder_sec = elapsed_seconds + 4.5 + static_cast<double>(u3) * 6.5;
            weatherAudio().triggerThunder(dist);
        }
    }

    gGL.flush();
    gUIProgram.unbind();
    gGL.setSceneBlendType(LLRender::BT_ALPHA);
    gGL.popMatrix();
    gGL.setColorMask(true, true);
}

void InRealmSlHostBridge::updateSurfaceWalk()
{
    // Disabled (removed per user request)
}

void InRealmSlHostBridge::renderWorldPass(double elapsed_seconds, const LLVector3& camera_pos_agent)
{
    flushPendingSystemTips();
    // Also let any deferred fetch remain cleared (immediate prefetch now handles login parallel load)
    deferredInitialFetch().active = false;
    const bool active = (controller_.mode() == ViewerRenderMode::InRealmParcelMode);
    updateFloorStreamAudio(elapsed_seconds, active);
    std::array<float, 3> cam{camera_pos_agent.mV[VX], camera_pos_agent.mV[VY], camera_pos_agent.mV[VZ]};
    scene_builder_.setRootMarkerVisible(LLFloaterReg::instanceVisible("inrealm_scene_builder"));
    if (!active)
    {
        return;
    }

    // Gather up to 16 nearest SL local Point Lights (house lamps, porch lights, glowing prims) for GLB & 3D grass
    {
        struct LightCand {
            float dist2;
            float px, py, pz, rad;
            float cr, cg, cb, falloff;
        };
        std::vector<LightCand> cands;
        cands.reserve(32);
        const S32 num_objs = gObjectList.getNumObjects();
        for (S32 i = 0; i < num_objs; ++i)
        {
            LLViewerObject* obj = gObjectList.getObject(i);
            if (!obj || obj->isDead() || obj->getPCode() != LL_PCODE_VOLUME) continue;
            LLVOVolume* vol = static_cast<LLVOVolume*>(obj);
            if (!vol->getIsLightFast()) continue;
            const float rad = vol->getLightRadius();
            const float inten = vol->getLightIntensity();
            if (rad <= 0.1f || inten <= 0.005f) continue;
            const LLVector3 pos = vol->getPositionAgent();
            const float dx = pos.mV[VX] - cam[0];
            const float dy = pos.mV[VY] - cam[1];
            const float dz = pos.mV[VZ] - cam[2];
            const float d2 = dx * dx + dy * dy + dz * dz;
            if (d2 > 140.0f * 140.0f) continue;
            const LLColor3 col = vol->getLightLinearColor();
            cands.push_back({
                d2,
                pos.mV[VX], pos.mV[VY], pos.mV[VZ], rad,
                col.mV[0], col.mV[1], col.mV[2], vol->getLightFalloff()
            });
        }
        if (cands.size() > 16)
        {
            std::partial_sort(cands.begin(), cands.begin() + 16, cands.end(),
                [](const LightCand& a, const LightCand& b) { return a.dist2 < b.dist2; });
            cands.resize(16);
        }
        float pos_rad[16 * 4];
        float col_fall[16 * 4];
        const int n = static_cast<int>(cands.size());
        for (int i = 0; i < n; ++i)
        {
            pos_rad[i * 4 + 0] = cands[i].px;
            pos_rad[i * 4 + 1] = cands[i].py;
            pos_rad[i * 4 + 2] = cands[i].pz;
            pos_rad[i * 4 + 3] = cands[i].rad;
            col_fall[i * 4 + 0] = cands[i].cr;
            col_fall[i * 4 + 1] = cands[i].cg;
            col_fall[i * 4 + 2] = cands[i].cb;
            col_fall[i * 4 + 3] = cands[i].falloff;
        }
        setInRealmPointLights(pos_rad, col_fall, n);
    }

    // Single-layer bidirectional visibility:
    // If avatar is >30m below a scene's root_point_z (2m hysteresis), hide it;
    // when above multiple layers, render ONLY the single highest qualifying layer underfoot.
    const float avatar_z = gAgent.getPositionAgent().mV[VZ];
    float active_layer_z = 0.0f;
    const bool has_visible_layer = selectActiveSingleLayer(avatar_z, active_layer_z);
    if (!has_visible_layer)
    {
        return;
    }

    renderSkyPass(elapsed_seconds, camera_pos_agent);
    if (g_inrealm_debug_show_hm)
    {
        controller_.terrainRenderer().renderAllLayers(cam, elapsed_seconds);
    }
    if (g_inrealm_debug_show_glb)
    {
        scene_builder_.renderAll(cam);
    }
}

void InRealmSlHostBridge::renderPostAlphaPass(double elapsed_seconds, const LLVector3& camera_pos_agent)
{
    if (controller_.mode() != ViewerRenderMode::InRealmParcelMode)
    {
        releaseInRealmPlanarReflectionFbo();
        return;
    }
    {
        float active_layer_z = 0.0f;
        if (!selectActiveSingleLayer(gAgent.getPositionAgent().mV[VZ], active_layer_z))
        {
            return;
        }
    }
    if (isViewerWindowMinimized())
    {
        return;
    }
    std::array<float, 3> cam{camera_pos_agent.mV[VX], camera_pos_agent.mV[VY], camera_pos_agent.mV[VZ]};
    float water_z = 0.0f;
    unsigned int refl_tex = 0;
    int vp_w = 0, vp_h = 0;
    const float wetness = getInRealmRainWetness();
    const bool has_water = (getInRealmGroundBiome() < 4) && controller_.waterRenderer().primaryWaterLevelZ(water_z);
    if (has_water)
    {
        refl_tex = scene_builder_.renderPlanarReflection(cam, water_z, vp_w, vp_h);
        setPlanarReflectionForWater(refl_tex, vp_w, vp_h);
        setInRealmPlanarReflectionTex(refl_tex, vp_w, vp_h);
    }
    else if (wetness > 0.02f)
    {
        const float ground_z = scene_builder_.anchorPosition()[2];
        refl_tex = scene_builder_.renderPlanarReflection(cam, ground_z, vp_w, vp_h);
        setPlanarReflectionForWater(0, 0, 0);
        setInRealmPlanarReflectionTex(refl_tex, vp_w, vp_h);
    }
    else
    {
        setPlanarReflectionForWater(0, 0, 0);
        setInRealmPlanarReflectionTex(0, 0, 0);
        releaseInRealmPlanarReflectionFbo();
    }
    // Defer first-time FFT ocean shader compilation until queued GLB models finish uploading
    // so the visitor smoothly lands in the scene first without a startup stall.
    static bool s_water_ready_once = false;
    static double s_water_defer_start = -1.0;
    bool allow_water_render = s_water_ready_once;
    if (!allow_water_render)
    {
        if (s_water_defer_start < 0.0)
        {
            s_water_defer_start = elapsed_seconds;
        }
        const bool models_busy = scene_builder_.hasPendingCloudModels();
        const double waited = elapsed_seconds - s_water_defer_start;
        if ((!models_busy && waited >= 0.8) || waited >= 6.0)
        {
            s_water_ready_once = true;
            allow_water_render = true;
        }
    }
    if (allow_water_render)
    {
        controller_.waterRenderer().renderWaterLayers(elapsed_seconds, cam);
    }

    // Outdoor SL floors: render reflective rain puddles OR soft snow cover ONLY when weather is Snow (Winter != automatic snow!)
    const auto& cur_env = liveEnvState();
    const float snow_amount = (cur_env.weather_mode == 3) ? 1.0f : 0.0f;
    if (wetness > 0.02f || snow_amount > 0.02f)
    {
        std::vector<SlRoofOccluder> roofs;
        {
            auto& rs = slRoofStore();
            std::lock_guard<std::mutex> lk(rs.mtx);
            roofs = rs.roofs;
        }
        std::vector<float> floor_obbs;
        floor_obbs.reserve(roofs.size() * 8);
        std::vector<float> roof_xy_yaw;
        std::vector<float> roof_half_z;
        roof_xy_yaw.reserve(32 * 4);
        roof_half_z.reserve(32 * 3);
        float nearest_floor_z = 0.0f;
        float nearest_d2 = 1e18f;
        for (size_t i = 0; i < roofs.size(); ++i)
        {
            const auto& rf = roofs[i];
            if (rf.hx < 1.0f || rf.hy < 1.0f) continue;

            // Collect roof OBBs for per-pixel indoor cutout in the shader (so giant floors with a house in the middle still get outdoor snow & puddles!)
            if (roof_half_z.size() / 3 < 32)
            {
                roof_xy_yaw.push_back(rf.cx);
                roof_xy_yaw.push_back(rf.cy);
                roof_xy_yaw.push_back(rf.cos_ny);
                roof_xy_yaw.push_back(rf.sin_ny);
                roof_half_z.push_back(rf.hx);
                roof_half_z.push_back(rf.hy);
                roof_half_z.push_back(rf.top_z);
            }

            floor_obbs.push_back(rf.cx);
            floor_obbs.push_back(rf.cy);
            floor_obbs.push_back(rf.top_z);
            floor_obbs.push_back(rf.hx);
            floor_obbs.push_back(rf.hy);
            floor_obbs.push_back(rf.cos_ny);
            floor_obbs.push_back(-rf.sin_ny);
            floor_obbs.push_back(0.0f);

            // Prefer ground floors near avatar feet (never let a high house roof steal the global reflection plane!)
            const float av_z_p = gAgent.getPositionAgent().mV[VZ];
            const bool near_ground = (rf.top_z >= av_z_p - 2.0f && rf.top_z <= av_z_p + 1.5f);
            const float d2 = (rf.cx - cam[0]) * (rf.cx - cam[0]) + (rf.cy - cam[1]) * (rf.cy - cam[1]);
            const float eff_d2 = near_ground ? d2 : (d2 + 100000.0f);
            if (eff_d2 < nearest_d2)
            {
                nearest_d2 = eff_d2;
                nearest_floor_z = rf.top_z;
            }
        }
        const int floor_count = static_cast<int>(floor_obbs.size() / 8);
        const int roof_cut_count = static_cast<int>(roof_half_z.size() / 3);
        if (floor_count > 0)
        {
            unsigned int floor_refl_tex = refl_tex;
            int f_vp_w = vp_w, f_vp_h = vp_h;
            if (snow_amount <= 0.02f && (!has_water || std::fabs(nearest_floor_z - water_z) > 1.2f))
            {
                // Keep SL floor reflection local — do NOT overwrite the global lake/ocean planar reflection texture!
                floor_refl_tex = scene_builder_.renderPlanarReflection(cam, nearest_floor_z, f_vp_w, f_vp_h);
            }
            renderInRealmSlFloorPuddles(
                floor_obbs.data(), floor_count,
                roof_xy_yaw.empty() ? nullptr : roof_xy_yaw.data(),
                roof_half_z.empty() ? nullptr : roof_half_z.data(),
                roof_cut_count,
                cam.data(), floor_refl_tex, f_vp_w, f_vp_h, wetness, snow_amount);
        }
    }

    // Vertical SL walls & glass windows: slow downward-trickling raindrop streaks on exterior rain-facing sides only!
    if (wetness > 0.02f)
    {
        std::vector<SlVerticalWall> walls;
        std::vector<SlRoofOccluder> roofs_chk;
        {
            auto& rs = slRoofStore();
            std::lock_guard<std::mutex> lk(rs.mtx);
            walls = rs.walls;
            roofs_chk = rs.roofs;
        }
        std::vector<float> wall_buf;
        wall_buf.reserve(walls.size() * 10);
        for (const auto& w : walls)
        {
            const float dx = w.cx - cam[0];
            const float dy = w.cy - cam[1];
            if (dx * dx + dy * dy > 52.0f * 52.0f) continue;
            // Ensure the single rain-streak face sits on the exterior (non-sheltered) side of the glass!
            const float wall_top_z = w.cz + w.half_h;
            auto isShelteredAt = [&](float px, float py) -> bool {
                for (const auto& rf : roofs_chk)
                {
                    if (rf.top_z < wall_top_z - 0.15f) continue;
                    const float rdx = px - rf.cx;
                    const float rdy = py - rf.cy;
                    const float lx = rdx * rf.cos_ny - rdy * rf.sin_ny;
                    const float ly = rdx * rf.sin_ny + rdy * rf.cos_ny;
                    if (std::fabs(lx) <= rf.hx - 0.15f && std::fabs(ly) <= rf.hy - 0.15f)
                    {
                        return true;
                    }
                }
                return false;
            };
            const bool pos_sheltered = isShelteredAt(w.cx + w.nx * 0.35f, w.cy + w.ny * 0.35f);
            const bool neg_sheltered = isShelteredAt(w.cx - w.nx * 0.35f, w.cy - w.ny * 0.35f);
            if (pos_sheltered && neg_sheltered) continue;
            const float fcx = pos_sheltered ? (w.cx - w.nx * 0.05f) : w.cx;
            const float fcy = pos_sheltered ? (w.cy - w.ny * 0.05f) : w.cy;
            const float fnx = pos_sheltered ? -w.nx : w.nx;
            const float fny = pos_sheltered ? -w.ny : w.ny;
            wall_buf.push_back(fcx);
            wall_buf.push_back(fcy);
            wall_buf.push_back(w.cz);
            wall_buf.push_back(w.half_w);
            wall_buf.push_back(w.half_h);
            wall_buf.push_back(w.tx);
            wall_buf.push_back(w.ty);
            wall_buf.push_back(fnx);
            wall_buf.push_back(fny);
            wall_buf.push_back(w.is_glass);
        }
        const int wcnt = static_cast<int>(wall_buf.size() / 10);
        if (wcnt > 0)
        {
            renderInRealmSlWallRainStreaks(wall_buf.data(), wcnt, cam.data(), wetness);
        }
    }

    // Draw 10-minute snow footprints AFTER SL floor snow layer so footprints appear crisply on top of SL floor snow!
    {
        const double now_fp = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        renderInRealmSnowFootprintsPublic(now_fp);
    }

    renderWeatherParticles(elapsed_seconds, camera_pos_agent, scene_builder_);
}

void InRealmSlHostBridge::exitToStandardSlManually()
{
    syncInRealmFarClip(false);
    weatherAudio().setTargetRainVolume(0.0f);
    LLEnvironment::instance().setSelectedEnvironment(LLEnvironment::ENV_PARCEL);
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
        g_local_basic_active = false;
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

namespace {
void appendInRealmSlIdentityHeaders(const LLCore::HttpHeaders::ptr_t& headers, std::string* out_username = nullptr);
std::string extractErrorDetailFromLLSD(const LLSD& res, const LLCore::HttpStatus& st);
} // namespace

bool InRealmSlHostBridge::canCurrentUserModifyScene() const
{
    // Fail-closed:
    // - Must have a bound Viewer Key and be in an active Rezzed InRealm scene.
    // - Public scenes: ONLY Creators can view/modify scene items.
    // - Private scenes: the owning avatar (User or Creator) can view/modify scene items.
    const std::string secret = gSavedSettings.getString("InRealmViewerSecret");
    if (secret.empty())
    {
        return false;
    }
    if (controller_.mode() != ViewerRenderMode::InRealmParcelMode ||
        scene_builder_.currentCloudSceneId().empty())
    {
        return false;
    }
    if (current_scene_is_public_)
    {
        return current_user_is_creator_;
    }
    if (activeSceneOwnerUuid().empty())
    {
        return false;
    }
    const std::string self_id = gAgent.getID().asString();
    return !self_id.empty() && LLStringUtil::compareInsensitive(activeSceneOwnerUuid(), self_id) == 0;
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

        // Allow personal viewer toggles, screen filters, and payment/parcel actions for everyone;
        // FAIL-CLOSED:
        // - "builder" (viewing/editing scene items) follows canCurrentUserModifyScene()
        //   (Creators for public scenes; owning User/Creator for private scenes).
        // - Environment commands (Sky/Water/Land/Stream/Save) require the parcel's active scene owner.
        const bool is_unrestricted_cmd =
            (lower_verb == "on" || lower_verb == "off" ||
             lower_verb == "filter" || lower_verb == "filter_strength" ||
             lower_verb == "direct_pay" || lower_verb == "change_parcel" || lower_verb == "pay_parcel" ||
             lower_verb == "hm" || lower_verb == "heightmap" || lower_verb == "glb");
        const std::string self_id = gAgent.getID().asString();
        const bool is_parcel_scene_owner =
            !gSavedSettings.getString("InRealmViewerSecret").empty() &&
            controller_.mode() == ViewerRenderMode::InRealmParcelMode &&
            !scene_builder_.currentCloudSceneId().empty() &&
            !activeSceneOwnerUuid().empty() &&
            !self_id.empty() &&
            LLStringUtil::compareInsensitive(activeSceneOwnerUuid(), self_id) == 0;
        // In Basic / local mode (no cloud Full scene currently rezzed — e.g. after downgrading Full -> Basic
        // or picking a Basic biome before turning InRealm ON), allow the local user with a bound Viewer key
        // to tune Basic ground/water/sky without blocking them on a non-existent Full scene owner.
        // Other users' paid Full scenes stay protected.
        const bool is_local_basic_mode =
            !gSavedSettings.getString("InRealmViewerSecret").empty() &&
            scene_builder_.currentCloudSceneId().empty();
        if (lower_verb == "builder")
        {
            if (!canCurrentUserModifyScene())
            {
                showSystemTipSafe("InRealm: Only Creators can view or edit Public Scene items. Use a Private Scene to view and edit items.");
                return true;
            }
            LLFloaterReg::toggleInstance("inrealm_scene_builder");
            return true;
        }
        if (!is_unrestricted_cmd && !is_parcel_scene_owner && !is_local_basic_mode && !canCurrentUserModifyScene())
        {
            showSystemTipSafe("InRealm: Unauthorized — only the paid owner of this rezzed scene can modify Sky, Water, Land, or Objects.");
            return true;
        }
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
        if (lower_verb == "wave_dir" || lower_verb == "wavedir" || verb == "波向")
        {
            if (iss >> val) setLiveOceanWaveDirection(val);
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
        if (lower_verb == "glass" || lower_verb == "glass_sea")
        {
            float val = 0.0f;
            if (iss >> val)
            {
                val = std::clamp(val, 0.0f, 1.0f);
                setLiveWaterMode(0);
                setLiveOceanGlassSea(val);
            }
            return true;
        }
        if (lower_verb == "hm" || lower_verb == "heightmap")
        {
            std::string arg;
            if (iss >> arg)
            {
                for (auto& ch : arg) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                if (arg == "off" || arg == "0" || arg == "hide") g_inrealm_debug_show_hm = false;
                else if (arg == "on" || arg == "1" || arg == "show") g_inrealm_debug_show_hm = true;
                else g_inrealm_debug_show_hm = !g_inrealm_debug_show_hm;
            }
            else
            {
                g_inrealm_debug_show_hm = !g_inrealm_debug_show_hm;
            }
            showSystemTipSafe(std::string("[InRealm Debug] heightmap.png terrain: ") + (g_inrealm_debug_show_hm ? "ON" : "OFF"));
            LL_INFOS("InRealm") << "debug toggle hm=" << (g_inrealm_debug_show_hm ? "ON" : "OFF") << LL_ENDL;
            return true;
        }
        if (lower_verb == "glb")
        {
            std::string arg;
            if (iss >> arg)
            {
                for (auto& ch : arg) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                if (arg == "off" || arg == "0" || arg == "hide") g_inrealm_debug_show_glb = false;
                else if (arg == "on" || arg == "1" || arg == "show") g_inrealm_debug_show_glb = true;
                else g_inrealm_debug_show_glb = !g_inrealm_debug_show_glb;
            }
            else
            {
                g_inrealm_debug_show_glb = !g_inrealm_debug_show_glb;
            }
            showSystemTipSafe(std::string("[InRealm Debug] GLB models/terrain: ") + (g_inrealm_debug_show_glb ? "ON" : "OFF"));
            LL_INFOS("InRealm") << "debug toggle glb=" << (g_inrealm_debug_show_glb ? "ON" : "OFF") << LL_ENDL;
            return true;
        }
        if (lower_verb == "water_style")
        {
            std::string style;
            if (iss >> style) {
                for (auto& ch : style) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                if (style == "glass" || style == "tropical" || style == "1") {
                    setLiveWaterMode(0);
                    setLiveOceanGlassSea(1.0f);
                    setLiveOceanSeabedEnabled(1.0f);
                    setLiveOceanWaveHeight(0.20f);
                    setLiveOceanShoreWidth(0.45f);
                    setLiveOceanOpacity(0.82f);
                    setLiveOceanReflectivity(0.72f);
                    setLiveOceanWaterHue(0.08f);
                } else {
                    setLiveWaterMode(0);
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
        if (lower_verb == "ground" || verb == "地面" || verb == "草地" || verb == "坡地" || verb == "雪地" || verb == "溪流" || verb == "沙漠" || verb == "秋天" || verb == "森林")
        {
            std::string mode;
            if (!(iss >> mode))
            {
                if (verb == "坡地") mode = "alpine";
                else if (verb == "雪地") mode = "snow";
                else if (verb == "溪流") mode = "stream";
                else if (verb == "沙漠") mode = "desert";
                else if (verb == "秋天") mode = "autumn";
                else if (verb == "森林") mode = "forest";
                else mode = "meadow";
            }
            for (auto& ch : mode) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));

            std::array<float, 3> anchor = scene_builder_.anchorPosition();
            const LLVector3 agent_pos = gAgent.getPositionAgent();
            float feet_z = agent_pos.mV[VZ] - 0.85f;
            if (LLViewerRegion* cur_region = gAgent.getRegion())
            {
                const LLVector3 reg_pos = cur_region->getPosRegionFromAgent(agent_pos);
                const float ground_z = std::max(cur_region->getLand().resolveHeightRegion(reg_pos.mV[VX], reg_pos.mV[VY]),
                                                cur_region->getWaterHeight());
                if (feet_z < ground_z) feet_z = ground_z;
            }
            const bool has_existing_anchor =
                (std::fabs(anchor[0]) > 0.1f || std::fabs(anchor[1]) > 0.1f || std::fabs(anchor[2]) > 0.1f);
            const bool same_altitude_band = has_existing_anchor && (std::fabs(anchor[2] - feet_z) <= 20.0f);
            if (!same_altitude_band)
            {
                float px = agent_pos.mV[VX];
                float py = agent_pos.mV[VY];
                if (LLParcel* cur_parcel = LLViewerParcelMgr::getInstance()->getAgentParcel())
                {
                    const LLVector3& pmin = cur_parcel->getAABBMin();
                    const LLVector3& pmax = cur_parcel->getAABBMax();
                    if (pmax.mV[VX] > pmin.mV[VX] + 0.5f && pmax.mV[VY] > pmin.mV[VY] + 0.5f)
                    {
                        LLVector3 pc(0.5f * (pmin.mV[VX] + pmax.mV[VX]), 0.5f * (pmin.mV[VY] + pmax.mV[VY]), feet_z);
                        if (LLViewerRegion* cur_region = gAgent.getRegion())
                        {
                            LLVector3 pa = cur_region->getPosAgentFromRegion(pc);
                            px = pa.mV[VX];
                            py = pa.mV[VY];
                        }
                    }
                }
                anchor = {px, py, feet_z};
                scene_builder_.setAnchorPosition(anchor);
            }
            g_local_basic_active = true;
            if (controller_.mode() != ViewerRenderMode::InRealmParcelMode)
            {
                const auto cfg = controller_.parcelFilter().config();
                controller_.onParcelChanged(cfg.active_parcel_uuid, cfg.active_parcel_local_id, true, "Basic");
                controller_.enableInRealmModeManually();
            }
            const float yaw_rad = scene_builder_.worldYawRad();

            if (mode == "ocean" || mode == "water" || mode == "海" || mode == "海洋")
            {
                scene_builder_.clearCloudModels();
                scene_builder_.setCurrentCloudScene("", "");
                g_active_scene_cap_season = false;
                liveEnvState().auto_season = false;
                liveEnvState().season_mode = 0;
                setInRealmGlbSeason(0);
                setInRealmGlbSeasonStrength(0.0f);
                controller_.terrainRenderer().clearAll();
                activeCloudTerrainSpecs().clear();
                setInRealmGroundBiome(0);
                WaterLayerSpec water;
                water.scene_id = "__live_ocean__";
                water.anchor_position = anchor;
                water.rotation_yaw_rad = yaw_rad;
                water.size_meters = {1024.0f, 1024.0f};
                controller_.waterRenderer().upsertWaterLayer(water);
                showSystemTipSafe("InRealm Ground: Ocean");
            }
            else
            {
                int biome_id = 4;
                std::string label = "Swiss Meadow (68x68m flat + 3D grass)";
                if (mode == "alpine" || mode == "slope" || mode == "slopes" || mode == "swiss_alpine" || mode == "坡地") {
                    biome_id = 5; label = "Swiss Alpine Slopes (68x68m flat + slopes + 3D grass)";
                } else if (mode == "snow" || mode == "snow_alpine" || mode == "snowfield" || mode == "雪地") {
                    biome_id = 6; label = "Alpine Snowfield (68x68m flat snow + drifts/peaks)";
                } else if (mode == "stream" || mode == "stream_valley" || mode == "creek" || mode == "溪流") {
                    biome_id = 7; label = "Alpine Stream Valley (68x68m flat + meandering brook)";
                } else if (mode == "alpine_valley" || mode == "雪山河谷") {
                    biome_id = 11; label = "Snow Mountain River Valley (80x80m meadow + river + close snow peaks)";
                } else if (mode == "desert" || mode == "desert_dunes" || mode == "dunes" || mode == "沙漠") {
                    biome_id = 8; label = "Golden Desert Dunes (68x68m flat + wind-sculpted dunes)";
                } else if (mode == "autumn" || mode == "autumn_plains" || mode == "fall" || mode == "秋天" || mode == "秋天原野") {
                    biome_id = 9; label = "Golden Autumn Plains (68x68m flat + golden tall grass)";
                } else if (mode == "forest" || mode == "forest_glade" || mode == "woods" || mode == "森林") {
                    biome_id = 10; label = "Alpine Pine Forest Glade (68x68m clearing + 3D pine forest)";
                }

                scene_builder_.clearCloudModels();
                scene_builder_.setCurrentCloudScene("", "");
                const bool is_land_basic = (biome_id >= 4 && biome_id != 8 && biome_id != 2);
                g_active_scene_cap_season = is_land_basic;
                if (!is_land_basic)
                {
                    liveEnvState().auto_season = false;
                    liveEnvState().season_mode = 0;
                    setInRealmGlbSeason(0);
                    setInRealmGlbSeasonStrength(0.0f);
                }
                controller_.terrainRenderer().clearAll();
                activeCloudTerrainSpecs().clear();
                setInRealmGroundBiome(biome_id);
                // Ensure Basic Land always has visible 3D grass even if a previous scene set grass_height to 0
                if (getLiveGrassHeight() < 0.25f)
                {
                    setLiveGrassHeight(0.65f);
                }
                if ((biome_id == 8 || biome_id == 2) && liveEnvState().weather_mode == 3)
                {
                    applyWeatherMode("clear");
                }
                controller_.waterRenderer().clearAll();
                controller_.terrainRenderer().removeLayer("__sl_land_overlay__");
                syncEnvToOcean();
                TerrainLayerSpec bg = buildBaseBiomeTerrainSpec(
                    "__ground_biome_surround__",
                    anchor,
                    yaw_rad,
                    biome_id,
                    getLiveSlopeIntensity());
                controller_.terrainRenderer().upsertLayer(bg);
                showSystemTipSafe("InRealm Ground: " + label);
            }
            return true;
        }
        if (lower_verb == "grass_height")
        {
            if (iss >> val)
            {
                const float clamped = std::clamp(val, 0.0f, 4.80f);
                setInRealmGrassHeight(clamped);
                setLiveGrassHeight(clamped);
            }
            return true;
        }
        if (lower_verb == "grass_wind")
        {
            if (iss >> val) setLiveGrassWind(val);
            return true;
        }
        if (lower_verb == "flowers")
        {
            if (iss >> val) setLiveFlowerDensity(val);
            return true;
        }
        if (lower_verb == "sand_tint" || lower_verb == "sand_color" || verb == "沙色")
        {
            if (iss >> val)
            {
                setLiveSandTint(std::clamp(val, 0.0f, 1.0f));
            }
            return true;
        }
        if (lower_verb == "terrain_shade" || lower_verb == "texture_shade" || verb == "纹理深浅")
        {
            if (iss >> val)
            {
                setLiveTerrainShade(std::clamp(val, 0.35f, 1.65f));
            }
            return true;
        }
        if (lower_verb == "slope")
        {
            if (iss >> val)
            {
                setLiveSlopeIntensity(val);
                const int biome = getInRealmGroundBiome();
                if (biome >= 4)
                {
                    TerrainLayerSpec bg = buildBaseBiomeTerrainSpec(
                        "__ground_biome_surround__",
                        scene_builder_.anchorPosition(),
                        scene_builder_.worldYawRad(),
                        biome,
                        getLiveSlopeIntensity());
                    controller_.terrainRenderer().upsertLayer(bg);
                }
            }
            return true;
        }
        if (lower_verb == "seabed_range" || lower_verb == "seabed" || verb == "海床")
        {
            std::string mode;
            if (iss >> mode) {
                for (auto& ch : mode) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                if (mode == "on" || mode == "true") {
                    setLiveOceanSeabedEnabled(25.0f);
                } else if (mode == "off" || mode == "false") {
                    setLiveOceanSeabedEnabled(0.0f);
                } else {
                    try {
                        setLiveOceanSeabedEnabled(std::stof(mode));
                    } catch (...) {
                        setLiveOceanSeabedEnabled(getLiveOceanSeabedEnabled() > 0.5f ? 0.0f : 25.0f);
                    }
                }
            } else {
                setLiveOceanSeabedEnabled(getLiveOceanSeabedEnabled() > 0.5f ? 0.0f : 25.0f);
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
        if (lower_verb == "haze" || verb == "雾霾")
        {
            if (iss >> val)
            {
                liveEnvState().haze_density = std::clamp(val, 0.0f, 1.0f);
                setInRealmHaze(liveEnvState().haze_density, liveEnvState().horizon_rgb);
            }
            return true;
        }
        if (lower_verb == "save_env" || lower_verb == "save_private" || lower_verb == "save_public")
        {
            const bool is_private_save = (lower_verb == "save_private" || lower_verb == "save_public");
            const bool is_public_save = (lower_verb == "save_public");
            std::string private_title;
            if (is_private_save)
            {
                std::getline(iss, private_title);
                while (!private_title.empty() && std::isspace(static_cast<unsigned char>(private_title.front())))
                {
                    private_title.erase(private_title.begin());
                }
                if (private_title.empty()) private_title = is_public_save ? "New Public Scene" : "My Preset";
            }
            const std::string live_api = gSavedSettings.getString("InRealmCloudApiBase");
            LLViewerRegion* region = gAgent.getRegion();
            const std::string scene_id = scene_builder_.currentCloudSceneId();
            if (live_api.empty() || !region)
            {
                showSystemTipSafe("InRealm: configure InRealmCloudApiBase first.");
                return true;
            }
            if (!is_private_save && scene_id.empty())
            {
                showSystemTipSafe("InRealm: select and load a cloud scene first.");
                return true;
            }

            float wave_h, wave_s, foam, shore, opacity, reflect;
            getLiveOceanTuningSnapshot(wave_h, wave_s, foam, shore, opacity, reflect);
            float water_hue = 0.25f, water_sky_sync = 0.45f;
            getLiveOceanColorTuning(water_hue, water_sky_sync);
            const LiveEnvState env = liveEnvState();
            std::string stream_url;
            if (LLFloater* ctrl_fl = LLFloaterReg::findInstance("inrealm_control"))
            {
                if (auto* stream_edit = ctrl_fl->findChild<LLUICtrl>("input_inrealm_stream"))
                {
                    stream_url = stream_edit->getValue().asString();
                    LLStringUtil::trim(stream_url);
                }
            }
            {
                std::lock_guard<std::mutex> lock(floorState().mtx);
                if (!stream_url.empty())
                {
                    floorState().local_override_url = stream_url;
                }
                else
                {
                    stream_url = floorState().local_override_url.empty()
                        ? floorState().active_stream_url
                        : floorState().local_override_url;
                }
            }

            boost::json::object es;
            es["wave"] = wave_h;
            es["speed"] = wave_s;
            es["wave_dir"] = getLiveOceanWaveDirection();
            es["water_mode"] = getLiveWaterMode();
            es["water_level_offset"] = getLiveWaterLevelOffset();
            es["foam"] = foam;
            es["shore"] = shore;
            es["opacity"] = opacity;
            es["reflect"] = reflect;
            es["water_hue"] = water_hue;
            es["water_sky_sync"] = water_sky_sync;
            es["glass_sea"] = getLiveOceanGlassSea();
            es["seabed"] = getLiveOceanSeabedEnabled();
            es["seabed_range"] = getLiveOceanSeabedEnabled();
            es["ground_biome"] = getInRealmGroundBiome();
            es["grass_height"] = getLiveGrassHeight();
            es["grass_wind"] = getLiveGrassWind();
            es["glb_wind"] = getInRealmGlbWindStrength();
            es["foliage_scale"] = getInRealmGlbFoliageScale();
            es["flowers"] = getLiveFlowerDensity();
            es["slope"] = getLiveSlopeIntensity();
                    es["sand_tint"] = getLiveSandTint();
                    es["terrain_shade"] = getLiveTerrainShade();
            es["cloud"] = env.cloud_density;
            es["sun"] = env.sun_elev;
            es["sun_azim"] = env.sun_azim_deg;
            es["moon_elev"] = env.moon_elev;
            es["moon_azim"] = env.moon_azim_deg;
            es["moon"] = env.moon_phase;
            es["stars"] = env.star_density;
            es["aurora"] = env.aurora_intensity;
            es["filter_strength"] = env.filter_strength;
            es["haze"] = env.haze_density;
            es["weather_mode"] = env.weather_mode;
            es["season_mode"] = env.season_mode;
            es["auto_day_night"] = env.auto_day_night ? 1 : 0;
            es["auto_weather"] = env.auto_weather ? 1 : 0;
            es["auto_season"] = env.auto_season ? 1 : 0;
            es["auto_cycle_mode"] = 3;
            es["location_name"] = env.location_name;
            es["location_lat"] = env.location_lat;
            es["location_lon"] = env.location_lon;
            es["location_valid"] = env.location_valid ? 1 : 0;
            es["location_utc_offset_sec"] = env.location_utc_offset_sec;
            es["season_strength"] = getInRealmGlbSeasonStrength();
            es["season_color_seed"] = getInRealmGlbSeasonColorSeed();
            es["grass_density"] = getInRealmGrassDensity();
            es["grass_height"] = getInRealmGrassHeight();
            es["grass_sway"] = getInRealmGrassSway();
            es["grass_floor_elev"] = getInRealmGrassMaxElev();
            es["grass_flowers"] = getInRealmGrassFlowerRatio();
            es["grass_seed"] = getInRealmGrassSeed();
            es["filter_mode"] = env.world_filter_mode;
            es["zenith_rgb"] = boost::json::array{env.zenith_rgb[0], env.zenith_rgb[1], env.zenith_rgb[2]};
            es["horizon_rgb"] = boost::json::array{env.horizon_rgb[0], env.horizon_rgb[1], env.horizon_rgb[2]};
            es["sun_rgb"] = boost::json::array{env.sun_rgb[0], env.sun_rgb[1], env.sun_rgb[2]};

            const auto anchor_agent = scene_builder_.anchorPosition();
            const LLVector3 anchor_reg_v = region->getPosRegionFromAgent(LLVector3(anchor_agent[0], anchor_agent[1], anchor_agent[2]));
            const std::array<float, 3> anchor = {anchor_reg_v.mV[VX], anchor_reg_v.mV[VY], anchor_reg_v.mV[VZ]};
            const float yaw_deg = scene_builder_.worldYawRad() * (180.0f / 3.14159265358979323846f);

            boost::json::object payload;
            payload["region_name"] = region->getName();
            if (LLParcel* cur_parcel = LLViewerParcelMgr::getInstance()->getAgentParcel())
            {
                const LLUUID pid = cur_parcel->getID();
                if (pid.notNull())
                {
                    payload["parcel_uuid"] = pid.asString();
                }
            }
            auto builder_items = is_private_save ? scene_builder_.itemsSnapshot() : std::vector<SceneBuilderItem>{};
            bool is_plantpack_only_private = false;
            if (is_private_save && !is_public_save)
            {
                std::vector<SceneBuilderItem> pp_only;
                for (const auto& it : builder_items)
                {
                    if (it.id.rfind("plantpack:", 0) == 0)
                    {
                        pp_only.push_back(it);
                    }
                }
                if (!pp_only.empty())
                {
                    builder_items = std::move(pp_only);
                    is_plantpack_only_private = true;
                }
            }
            if (is_private_save)
            {
                payload["title"] = private_title;
                payload["source_scene_id"] = is_plantpack_only_private ? "" : scene_id;
                payload["visibility"] = is_public_save ? "public" : "private";
            }
            payload["anchor_x"] = anchor[0];
            payload["anchor_y"] = anchor[1];
            payload["anchor_z"] = anchor[2];
            payload["rotation_yaw_deg"] = yaw_deg;
            payload["audio_stream_url"] = stream_url;
            payload["env_settings"] = std::move(es);
            if (!is_private_save)
            {
                auto current_items = scene_builder_.itemsSnapshot();
                if (!current_items.empty())
                {
                    boost::json::array keep_ids;
                    for (const auto& it : current_items)
                    {
                        if (it.id.rfind("plantpack:", 0) == 0) continue; // exclude private plant pack items
                        keep_ids.push_back(boost::json::value(it.id));
                    }
                    payload["keep_model_ids"] = std::move(keep_ids);
                }
            }

            std::string api_base = live_api;
            while (!api_base.empty() && api_base.back() == '/') api_base.pop_back();
            const std::string url = is_private_save
                ? (api_base + "/api/v1/inrealm/scenes/save-private")
                : (api_base + "/api/v1/inrealm/scenes/" + scene_id + "/placement");

            LLCoros::instance().launch(
                "InRealmSaveEnvCoro",
                [this, api_base, url, payload = std::move(payload), builder_items = std::move(builder_items), anchor, yaw_deg, is_private_save, is_public_save, private_title]() mutable {
                    LLCore::HttpOptions::ptr_t options = std::make_shared<LLCore::HttpOptions>();
                    options->setFollowRedirects(false);
                    options->setRetries(0);
                    LLCoreHttpUtil::HttpCoroutineAdapter::ptr_t adapter =
                        std::make_shared<LLCoreHttpUtil::HttpCoroutineAdapter>("InRealmSaveEnv", LLCore::HttpRequest::DEFAULT_POLICY_ID);
                    LLCore::HttpRequest::ptr_t req = std::make_shared<LLCore::HttpRequest>();

                    if (is_private_save && !builder_items.empty())
                    {
                        auto urlEncodeSimple = [](const std::string& s) {
                            std::ostringstream o;
                            for (unsigned char c : s) {
                                if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') o << c;
                                else {
                                    char buf[4];
                                    std::snprintf(buf, sizeof(buf), "%%%02X", c);
                                    o << buf;
                                }
                            }
                            return o.str();
                        };
                        struct UploadedInfo { std::string asset_path; std::string sha256; size_t size_bytes{0}; };
                        std::unordered_map<std::string, UploadedInfo> uploaded_cache;
                        boost::json::array models_arr;
                        int idx = 0;
                        for (const auto& item : builder_items)
                        {
                            ++idx;
                            std::string apath = item.cloud_asset_path;
                            std::string sha;
                            size_t sz = 0;
                            std::string local_src = item.local_glb_path;
                            if (local_src.empty() && !item.cloud_asset_path.empty())
                            {
                                std::error_code ec;
                                if (std::filesystem::exists(
                                        std::filesystem::path(reinterpret_cast<const char8_t*>(item.cloud_asset_path.c_str())), ec))
                                {
                                    local_src = item.cloud_asset_path;
                                }
                            }
                            if (!local_src.empty())
                            {
                                auto cit = uploaded_cache.find(local_src);
                                if (cit != uploaded_cache.end())
                                {
                                    apath = cit->second.asset_path;
                                    sha = cit->second.sha256;
                                    sz = cit->second.size_bytes;
                                }
                                else
                                {
                                    const std::filesystem::path local_p(
                                        reinterpret_cast<const char8_t*>(local_src.c_str()));
                                    std::ifstream ifs(local_p, std::ios::binary);
                                    if (ifs)
                                    {
                                        std::string bytes((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
                                        if (!bytes.empty())
                                        {
                                            auto u8fn = local_p.filename().u8string();
                                            std::string fname(reinterpret_cast<const char*>(u8fn.data()), u8fn.size());
                                            // Compute SHA256 first to check if cloud already has this exact GLB (instant dedup)
                                            unsigned char digest[EVP_MAX_MD_SIZE];
                                            unsigned int dlen = 0;
                                            std::string local_sha_hex;
                                            if (EVP_Digest(bytes.data(), bytes.size(), digest, &dlen, EVP_sha256(), nullptr) == 1 && dlen == 32)
                                            {
                                                static const char kHex[] = "0123456789abcdef";
                                                local_sha_hex.reserve(64);
                                                for (unsigned int i = 0; i < dlen; ++i)
                                                {
                                                    local_sha_hex.push_back(kHex[(digest[i] >> 4) & 0xF]);
                                                    local_sha_hex.push_back(kHex[digest[i] & 0xF]);
                                                }
                                            }
                                            bool dedup_hit = false;
                                            if (local_sha_hex.size() == 64)
                                            {
                                                const std::string chk_url = api_base + "/api/v1/inrealm/assets/check-hash?sha256=" + local_sha_hex + "&filename=" + urlEncodeSimple(fname);
                                                LLCore::HttpOptions::ptr_t chk_opts = std::make_shared<LLCore::HttpOptions>();
                                                chk_opts->setFollowRedirects(false);
                                                chk_opts->setRetries(0);
                                                chk_opts->setTimeout(20);
                                                LLCore::HttpHeaders::ptr_t chk_hdrs = std::make_shared<LLCore::HttpHeaders>();
                                                chk_hdrs->append("Accept", "application/json");
                                                appendInRealmSlIdentityHeaders(chk_hdrs);
                                                LLSD chk_res = adapter->getRawAndSuspend(req, chk_url, chk_opts, chk_hdrs);
                                                LLCore::HttpStatus chk_st = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(
                                                    chk_res[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS]);
                                                if (chk_st && chk_res.has(LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_RAW))
                                                {
                                                    const LLSD::Binary& cbin = chk_res[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_RAW].asBinary();
                                                    try {
                                                        auto cjv = boost::json::parse(std::string(reinterpret_cast<const char*>(cbin.data()), cbin.size()));
                                                        if (cjv.is_object()) {
                                                            const auto& cjo = cjv.as_object();
                                                            if (cjo.if_contains("exists") && cjo.at("exists").is_bool() && cjo.at("exists").as_bool()) {
                                                                if (cjo.if_contains("asset_path") && cjo.at("asset_path").is_string()) apath = std::string(cjo.at("asset_path").as_string());
                                                                if (cjo.if_contains("sha256") && cjo.at("sha256").is_string()) sha = std::string(cjo.at("sha256").as_string());
                                                                if (cjo.if_contains("size_bytes") && cjo.at("size_bytes").is_int64()) sz = static_cast<size_t>(cjo.at("size_bytes").as_int64());
                                                                if (!apath.empty()) {
                                                                    uploaded_cache[local_src] = UploadedInfo{apath, sha, sz};
                                                                    dedup_hit = true;
                                                                    showSystemTipSafe("InRealm: Instant upload reused existing GLB (" + fname + ")");
                                                                    LL_INFOS("InRealm") << "Deduplicated GLB upload via SHA256: " << fname << " -> " << apath << LL_ENDL;
                                                                }
                                                            }
                                                        }
                                                    } catch (...) {}
                                                }
                                            }
                                            if (!dedup_hit)
                                            {
                                                std::string up_url = api_base + "/api/v1/inrealm/assets/upload-raw?filename=" + urlEncodeSimple(fname) + "&name=" + urlEncodeSimple(item.name);
                                                {
                                                    std::ostringstream tss;
                                                    tss << std::fixed << std::setprecision(1) << "InRealm: Uploading GLB (" << fname << ", " << (bytes.size() / 1048576.0) << " MB)...";
                                                    showSystemTipSafe(tss.str());
                                                }
                                                LLCore::BufferArray::ptr_t up_body(new LLCore::BufferArray());
                                                up_body->append(bytes.data(), bytes.size());
                                                LLCore::HttpOptions::ptr_t up_options = std::make_shared<LLCore::HttpOptions>();
                                                up_options->setFollowRedirects(false);
                                                up_options->setRetries(1);
                                                up_options->setTimeout(120);
                                                up_options->setTransferTimeout(900);
                                                LLCore::HttpHeaders::ptr_t up_headers = std::make_shared<LLCore::HttpHeaders>();
                                                up_headers->append("Content-Type", "model/gltf-binary");
                                                up_headers->append("Accept", "application/json");
                                                appendInRealmSlIdentityHeaders(up_headers);
                                                LLSD up_res = adapter->postRawAndSuspend(req, up_url, up_body, up_options, up_headers);
                                                LLCore::HttpStatus up_st = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(
                                                    up_res[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS]);
                                                if (up_st && up_res.has(LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_RAW))
                                                {
                                                    const LLSD::Binary& bin = up_res[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_RAW].asBinary();
                                                    try {
                                                        auto jv = boost::json::parse(std::string(reinterpret_cast<const char*>(bin.data()), bin.size()));
                                                        if (jv.is_object()) {
                                                            const auto& jo = jv.as_object();
                                                            if (jo.if_contains("asset_path") && jo.at("asset_path").is_string()) apath = std::string(jo.at("asset_path").as_string());
                                                            if (jo.if_contains("sha256") && jo.at("sha256").is_string()) sha = std::string(jo.at("sha256").as_string());
                                                            if (jo.if_contains("size_bytes") && jo.at("size_bytes").is_int64()) sz = static_cast<size_t>(jo.at("size_bytes").as_int64());
                                                            uploaded_cache[local_src] = UploadedInfo{apath, sha, sz};
                                                        }
                                                    } catch (...) {}
                                                }
                                                else
                                                {
                                                    LL_WARNS("InRealm") << "Failed to upload local GLB " << fname << ": " << up_st.toString() << LL_ENDL;
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                            if (apath.empty()) continue;
                            // Convert Euler XYZ degrees to quaternion [x, y, z, w]
                            const float d2r = 3.14159265358979323846f / 180.0f;
                            const float hx = item.rotation_deg[0] * 0.5f * d2r;
                            const float hy = item.rotation_deg[1] * 0.5f * d2r;
                            const float hz = item.rotation_deg[2] * 0.5f * d2r;
                            const float cx = std::cos(hx), sx = std::sin(hx);
                            const float cy = std::cos(hy), sy = std::sin(hy);
                            const float cz = std::cos(hz), sz_r = std::sin(hz);
                            const float qx = sx * cy * cz - cx * sy * sz_r;
                            const float qy = cx * sy * cz + sx * cy * sz_r;
                            const float qz = cx * cy * sz_r - sx * sy * cz;
                            const float qw = cx * cy * cz + sx * sy * sz_r;

                            boost::json::object mo;
                            mo["id"] = item.id.empty() ? ("glb_" + std::to_string(idx)) : item.id;
                            mo["name"] = item.name;
                            mo["asset"] = apath;
                            if (!sha.empty()) {
                                mo["sha256"] = sha;
                                mo["size_bytes"] = static_cast<int64_t>(sz);
                            }
                            mo["position"] = boost::json::array{item.position[0], item.position[1], item.position[2]};
                            mo["rotation"] = boost::json::array{qx, qy, qz, qw};
                            mo["scale"] = boost::json::array{item.scale[0], item.scale[1], item.scale[2]};
                            models_arr.push_back(std::move(mo));
                        }
                        if (!models_arr.empty())
                        {
                            payload["models"] = std::move(models_arr);
                        }
                    }

                    const std::string body_str = boost::json::serialize(payload);
                    LLCore::BufferArray::ptr_t raw_body(new LLCore::BufferArray());
                    raw_body->append(body_str.data(), body_str.size());
                    LLCore::HttpHeaders::ptr_t headers = std::make_shared<LLCore::HttpHeaders>();
                    headers->append("Content-Type", "application/json");
                    headers->append("Accept", "application/json");
                    appendInRealmSlIdentityHeaders(headers);
                    LLSD result = adapter->postRawAndSuspend(req, url, raw_body, options, headers);
                    LLCore::HttpStatus status = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(
                        result[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS]);
                    if (status)
                    {
                        LL_INFOS("InRealm") << "InRealmSaveEnv OK: url=" << url
                                            << " anchor=(" << anchor[0] << "," << anchor[1] << "," << anchor[2] << ")" << LL_ENDL;
                        std::ostringstream oss;
                        if (is_private_save)
                        {
                            oss << (is_public_save ? "InRealm: Published public scene \"" : "InRealm: Saved as My Preset \"") << private_title << "\"";
                            if (is_public_save)
                            {
                                onAgentParcelChanged();
                            }
                        }
                        else
                        {
                            oss << std::fixed << std::setprecision(1)
                                << "InRealm: saved (" << anchor[0] << ", " << anchor[1] << ", " << anchor[2]
                                << ") yaw=" << yaw_deg << "°";
                        }
                        showSystemTipSafe(oss.str());
                    }
                    else
                    {
                        std::string detail = status.toString();
                        if (result.has(LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_RAW))
                        {
                            const LLSD::Binary& bin = result[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_RAW].asBinary();
                            if (!bin.empty())
                            {
                                detail += ": " + std::string(reinterpret_cast<const char*>(bin.data()), std::min<size_t>(bin.size(), 200));
                            }
                        }
                        LL_WARNS("InRealm") << "InRealmSaveEnv failed: " << detail << " url=" << url << LL_ENDL;
                        showSystemTipSafe("InRealm: save failed (" + detail + ")");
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
        if (lower_verb == "auto" || verb == "自动")
        {
            std::string sub;
            if (iss >> sub)
            {
                LLStringUtil::toLower(sub);
                LiveEnvState& env = liveEnvState();
                if (sub == "location" || sub == "city" || sub == "loc")
                {
                    std::string rest;
                    std::getline(iss, rest);
                    LLStringUtil::trim(rest);
                    const bool by_ip = rest.empty();
                    env.location_name = by_ip ? "" : rest;
                    env.location_valid = false; // wait until geocode/IP succeeds before tick fetches weather
                    env.location_next_refresh_sec = -1.0;
                    // Respect user's checkbox selections; only auto-enable day+weather (and season if supported)
                    // when ALL three are currently unchecked. Never force season ON when scene lacks cap_season.
                    if (!env.auto_day_night && !env.auto_weather && !env.auto_season)
                    {
                        env.auto_day_night = true;
                        env.auto_weather = true;
                        env.auto_season = g_active_scene_cap_season;
                    }
                    if (!g_active_scene_cap_season)
                    {
                        env.auto_season = false;
                    }
                    env.location_status = by_ip ? "Detecting local weather by IP..." : ("Syncing " + rest + "...");
                    for (const char* name : { "inrealm_control", "inrealm_scene_settings" })
                    {
                        if (LLFloater* fl = LLFloaterReg::findInstance(name))
                        {
                            if (auto* st = fl->findChild<LLTextBox>("txt_inrealm_location_status"))
                                st->setText(env.location_status);
                            if (auto* c = fl->findChild<LLCheckBoxCtrl>("chk_auto_day_night")) c->setValue(env.auto_day_night);
                            if (auto* c = fl->findChild<LLCheckBoxCtrl>("chk_auto_weather"))   c->setValue(env.auto_weather);
                            if (auto* c = fl->findChild<LLCheckBoxCtrl>("chk_auto_season"))
                            {
                                c->setValue(env.auto_season);
                                c->setEnabled(g_active_scene_cap_season);
                            }
                        }
                    }
                    // Force fresh geocode (or IP lookup when empty)
                    auto urlEncode = [](const std::string& s) -> std::string {
                        std::string out;
                        out.reserve(s.size() * 3);
                        static const char* kHex = "0123456789ABCDEF";
                        for (unsigned char c : s)
                        {
                            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                                c == '-' || c == '_' || c == '.' || c == '~')
                                out.push_back(static_cast<char>(c));
                            else
                            {
                                out.push_back('%');
                                out.push_back(kHex[(c >> 4) & 0xF]);
                                out.push_back(kHex[c & 0xF]);
                            }
                        }
                        return out;
                    };
                    const std::string geo_url = by_ip
                        ? "https://ipapi.co/json/"
                        : ("https://geocoding-api.open-meteo.com/v1/search?name=" + urlEncode(rest) + "&count=1&format=json");
                    LLCoros::instance().launch("InRealmSyncLocationCmdCoro", [geo_url, rest, by_ip]() {
                        LLCore::HttpOptions::ptr_t options = std::make_shared<LLCore::HttpOptions>();
                        options->setFollowRedirects(true);
                        options->setRetries(1);
                        options->setTimeout(15);
                        LLCoreHttpUtil::HttpCoroutineAdapter::ptr_t adapter =
                            std::make_shared<LLCoreHttpUtil::HttpCoroutineAdapter>("InRealmSyncLocationCmd", LLCore::HttpRequest::DEFAULT_POLICY_ID);
                        LLCore::HttpHeaders::ptr_t headers = std::make_shared<LLCore::HttpHeaders>();
                        headers->append("Accept", "application/json");
                        LLCore::HttpRequest::ptr_t req = std::make_shared<LLCore::HttpRequest>();
                        LLSD geo_res = adapter->getRawAndSuspend(req, geo_url, options, headers);
                        LLCore::HttpStatus geo_st = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(
                            geo_res[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS]);
                        auto setStatus = [](const std::string& msg) {
                            liveEnvState().location_status = msg;
                            for (const char* name : { "inrealm_control", "inrealm_scene_settings" })
                            {
                                if (LLFloater* fl = LLFloaterReg::findInstance(name))
                                {
                                    if (auto* st = fl->findChild<LLTextBox>("txt_inrealm_location_status"))
                                        st->setText(msg);
                                }
                            }
                        };
                        double lat = 0.0, lon = 0.0;
                        std::string display_name = rest;
                        bool geo_ok = false;
                        auto parseOmGeo = [&](const LLSD& res) -> bool {
                            LLCore::HttpStatus st = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(
                                res[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS]);
                            if (!st) return false;
                            try
                            {
                                const auto& bin = res[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_RAW].asBinary();
                                auto jv = boost::json::parse(std::string(bin.begin(), bin.end()));
                                if (!jv.is_object() || !jv.as_object().if_contains("results") ||
                                    !jv.as_object().at("results").is_array() || jv.as_object().at("results").as_array().empty())
                                    return false;
                                const auto& r0 = jv.as_object().at("results").as_array()[0].as_object();
                                lat = static_cast<double>(json_get_float(r0, "latitude", 0.0f));
                                lon = static_cast<double>(json_get_float(r0, "longitude", 0.0f));
                                const std::string nm = json_get_string(r0, "name", rest);
                                const std::string cc = json_get_string(r0, "country_code", "");
                                display_name = cc.empty() ? nm : (nm + ", " + cc);
                                return true;
                            }
                            catch (...) { return false; }
                        };
                        if (by_ip)
                        {
                            LLCore::HttpStatus geo_st = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(
                                geo_res[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS]);
                            if (geo_st)
                            {
                                try
                                {
                                    const auto& bin = geo_res[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_RAW].asBinary();
                                    auto jv = boost::json::parse(std::string(bin.begin(), bin.end()));
                                    if (jv.is_object())
                                    {
                                        const auto& ro = jv.as_object();
                                        lat = static_cast<double>(json_get_float(ro, "latitude", 0.0f));
                                        lon = static_cast<double>(json_get_float(ro, "longitude", 0.0f));
                                        if (std::fabs(lat) >= 0.0001 || std::fabs(lon) >= 0.0001)
                                        {
                                            const std::string nm = json_get_string(ro, "city", "");
                                            const std::string cc = json_get_string(ro, "country_code", "");
                                            display_name = !nm.empty() ? (cc.empty() ? nm : (nm + ", " + cc)) : (cc.empty() ? "IP Location" : cc);
                                            geo_ok = true;
                                        }
                                    }
                                }
                                catch (...) {}
                            }
                        }
                        else
                        {
                            geo_ok = parseOmGeo(geo_res);
                            if (!geo_ok)
                            {
                                LLSD zh_res = adapter->getRawAndSuspend(req, geo_url + "&language=zh", options, headers);
                                geo_ok = parseOmGeo(zh_res);
                            }
                            if (!geo_ok)
                            {
                                const std::string nom_url =
                                    "https://nominatim.openstreetmap.org/search?q=" +
                                    geo_url.substr(geo_url.find("name=") + 5, geo_url.find("&count=") - (geo_url.find("name=") + 5)) +
                                    "&format=json&limit=1";
                                LLCore::HttpHeaders::ptr_t nom_hdr = std::make_shared<LLCore::HttpHeaders>();
                                nom_hdr->append("Accept", "application/json");
                                nom_hdr->append("User-Agent", "InRealmViewer/1.0");
                                LLSD nom_res = adapter->getRawAndSuspend(req, nom_url, options, nom_hdr);
                                LLCore::HttpStatus nom_st = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(
                                    nom_res[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS]);
                                if (nom_st)
                                {
                                    try
                                    {
                                        const auto& bin = nom_res[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_RAW].asBinary();
                                        auto jv = boost::json::parse(std::string(bin.begin(), bin.end()));
                                        if (jv.is_array() && !jv.as_array().empty() && jv.as_array()[0].is_object())
                                        {
                                            const auto& r0 = jv.as_array()[0].as_object();
                                            const std::string s_lat = json_get_string(r0, "lat", "");
                                            const std::string s_lon = json_get_string(r0, "lon", "");
                                            if (!s_lat.empty() && !s_lon.empty())
                                            {
                                                lat = std::atof(s_lat.c_str());
                                                lon = std::atof(s_lon.c_str());
                                                const std::string nm = json_get_string(r0, "name", rest);
                                                display_name = nm.empty() ? rest : nm;
                                                geo_ok = true;
                                            }
                                        }
                                    }
                                    catch (...) {}
                                }
                            }
                        }
                        if (!geo_ok)
                        {
                            setStatus(by_ip ? "IP geolocation failed; please enter a city name" : ("City not found: " + rest));
                            return;
                        }
                        LiveEnvState& e = liveEnvState();
                        e.location_name = display_name;
                        e.location_lat = lat;
                        e.location_lon = lon;
                        e.location_valid = true;
                        e.location_next_refresh_sec = -1.0; // triggers immediate weather fetch on next frame
                        for (const char* name : { "inrealm_control", "inrealm_scene_settings" })
                        {
                            if (LLFloater* fl = LLFloaterReg::findInstance(name))
                            {
                                if (auto* ed = fl->findChild<LLLineEditor>("input_inrealm_location"))
                                    ed->setText(display_name);
                            }
                        }
                        setStatus("Located " + display_name + ", fetching weather...");
                    });
                    return true;
                }
                if (sub == "reset" || sub == "cancel" || sub == "stop")
                {
                    env.auto_day_night = false;
                    env.auto_weather = false;
                    env.auto_season = false;
                    env.location_valid = false;
                    env.location_next_refresh_sec = -1.0;
                    env.location_status = "Sync cancelled (reset to spring · clear)";
                    applyWeatherMode("clear");
                    applySeasonMode("spring");
                    setInRealmGlbSeason(0);
                    setInRealmGlbSeasonStrength(0.0f);
                    for (const char* name : { "inrealm_control", "inrealm_scene_settings" })
                    {
                        if (LLFloater* fl = LLFloaterReg::findInstance(name))
                        {
                            if (auto* st = fl->findChild<LLTextBox>("txt_inrealm_location_status"))
                                st->setText(env.location_status);
                            if (auto* c = fl->findChild<LLCheckBoxCtrl>("chk_auto_day_night")) c->setValue(false);
                            if (auto* c = fl->findChild<LLCheckBoxCtrl>("chk_auto_weather"))   c->setValue(false);
                            if (auto* c = fl->findChild<LLCheckBoxCtrl>("chk_auto_season"))    c->setValue(false);
                        }
                    }
                    showSystemTipSafe("InRealm: Sync cancelled and reset to spring · clear");
                    return true;
                }
                std::string arg;
                if (iss >> arg)
                {
                    LLStringUtil::toLower(arg);
                    const bool on = (arg == "1" || arg == "on" || arg == "true" || arg == "开");
                    if (sub == "day" || sub == "day_night") env.auto_day_night = on;
                    else if (sub == "weather") env.auto_weather = on;
                    else if (sub == "season")
                    {
                        if (on && !g_active_scene_cap_season)
                        {
                            env.auto_season = false;
                            for (const char* name : { "inrealm_control", "inrealm_scene_settings" })
                            {
                                if (LLFloater* fl = LLFloaterReg::findInstance(name))
                                {
                                    if (auto* c = fl->findChild<LLCheckBoxCtrl>("chk_auto_season")) c->setValue(false);
                                }
                            }
                            showSystemTipSafe("The current scene does not support seasons; cannot enable auto season sync");
                        }
                        else
                        {
                            env.auto_season = on;
                        }
                    }
                    else if (sub == "mode") env.auto_cycle_mode = 3;
                }
            }
            return true;
        }
        if (lower_verb == "time" || verb == "时间")
        {
            std::string name;
            if (iss >> name)
            {
                LLStringUtil::toLower(name);
                liveEnvState().auto_day_night = false;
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
                liveEnvState().auto_weather = false;
                applyWeatherMode(name);
            }
            return true;
        }
        if (lower_verb == "season" || verb == "季节")
        {
            std::string name;
            if (iss >> name)
            {
                LLStringUtil::toLower(name);
                liveEnvState().auto_season = false;
                applySeasonMode(name);
            }
            return true;
        }
        if (lower_verb == "flow_dir" || verb == "流向")
        {
            if (iss >> val)
            {
                setLiveOceanWaveDirection(val);
            }
            return true;
        }
        if (lower_verb == "water_level" || lower_verb == "lake_level" || lower_verb == "river_level" || verb == "水位")
        {
            if (iss >> val)
            {
                setLiveWaterLevelOffset(std::clamp(val, -5.0f, 5.0f));
            }
            return true;
        }
        if (lower_verb == "grass_density" || verb == "草地密度")
        {
            if (iss >> val)
            {
                setInRealmGrassDensity(std::clamp(val, 0.0f, 2.0f));
            }
            return true;
        }
        if (lower_verb == "grass_height" || verb == "草地高度")
        {
            if (iss >> val)
            {
                const float clamped = std::clamp(val, 0.0f, 4.80f);
                setInRealmGrassHeight(clamped);
                setLiveGrassHeight(clamped);
            }
            return true;
        }
        if (lower_verb == "grass_sway" || verb == "草地摇摆")
        {
            if (iss >> val)
            {
                setInRealmGrassSway(std::clamp(val, 0.0f, 2.0f));
            }
            return true;
        }
        if (lower_verb == "grass_max_elev" || verb == "平地高度")
        {
            if (iss >> val)
            {
                setInRealmGrassMaxElev(std::clamp(val, 1.5f, 40.0f));
            }
            return true;
        }
        if (lower_verb == "grass_flowers" || verb == "野花比例")
        {
            if (iss >> val)
            {
                setInRealmGrassFlowerRatio(std::clamp(val, 0.0f, 1.0f));
            }
            return true;
        }
        if (lower_verb == "grass_random" || verb == "随机草丛")
        {
            randomizeInRealmGrassSeed();
            return true;
        }
        if (lower_verb == "season_strength" || verb == "季节强度")
        {
            if (iss >> val)
            {
                setInRealmGlbSeasonStrength(std::clamp(val, 0.0f, 1.0f));
            }
            return true;
        }
        if (lower_verb == "wind" || lower_verb == "glb_wind" || verb == "风力")
        {
            if (iss >> val)
            {
                const float clamped = std::clamp(val, 0.0f, 3.0f);
                setInRealmGlbWindStrength(clamped);
                setLiveGrassWind(clamped);
            }
            return true;
        }
        if (lower_verb == "foliage_scale" || verb == "植物缩放")
        {
            if (iss >> val)
            {
                setInRealmGlbFoliageScale(std::clamp(val, 0.40f, 2.50f));
            }
            return true;
        }
        if (lower_verb == "direct_pay")
        {
            int amount = 0;
            if (!(iss >> amount) || amount <= 0)
            {
                showSystemTipSafe("InRealm: invalid payment amount.");
                return true;
            }
            const std::string live_api = gSavedSettings.getString("InRealmCloudApiBase");
            LLViewerRegion* region = gAgent.getRegion();
            std::string region_name = region ? region->getName() : "";
            std::string parcel_uuid;
            if (LLParcel* parcel = LLViewerParcelMgr::getInstance()->getAgentParcel())
            {
                parcel_uuid = parcel->getID().asString();
            }
            if (live_api.empty())
            {
                showSystemTipSafe("InRealm: configure InRealmCloudApiBase first.");
                return true;
            }
            boost::json::object payload;
            payload["amount_linden"] = amount;
            payload["region_name"] = region_name;
            payload["parcel_uuid"] = parcel_uuid;
            const std::string body_str = boost::json::serialize(payload);
            std::string api_base = live_api;
            while (!api_base.empty() && api_base.back() == '/') api_base.pop_back();
            const std::string url = api_base + "/api/v1/inrealm/parcels/direct-pay";

            LLCoros::instance().launch("InRealmDirectPayCoro", [this, url, body_str, amount]() {
                LLCore::BufferArray::ptr_t raw_body(new LLCore::BufferArray());
                raw_body->append(body_str.data(), body_str.size());
                LLCore::HttpOptions::ptr_t options = std::make_shared<LLCore::HttpOptions>();
                options->setFollowRedirects(false);
                options->setRetries(0);
                LLCore::HttpHeaders::ptr_t headers = std::make_shared<LLCore::HttpHeaders>();
                headers->append("Content-Type", "application/json");
                headers->append("Accept", "application/json");
                appendInRealmSlIdentityHeaders(headers);
                LLCoreHttpUtil::HttpCoroutineAdapter::ptr_t adapter =
                    std::make_shared<LLCoreHttpUtil::HttpCoroutineAdapter>("InRealmDirectPay", LLCore::HttpRequest::DEFAULT_POLICY_ID);
                LLCore::HttpRequest::ptr_t req = std::make_shared<LLCore::HttpRequest>();
                LLSD result = adapter->postRawAndSuspend(req, url, raw_body, options, headers);
                LLCore::HttpStatus status = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(
                    result[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS]);
                if (status)
                {
                    int bal = amount;
                    int slots = 1;
                    std::string vk;
                    try
                    {
                        const auto& bin = result[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_RAW].asBinary();
                        auto v = boost::json::parse(std::string(bin.begin(), bin.end()));
                        if (v.is_object())
                        {
                            const auto& o = v.as_object();
                            bal = json_get_int(o, "paid_balance_linden", bal);
                            slots = json_get_int(o, "max_concurrent_scenes", slots);
                            vk = json_get_string(o, "viewer_key", "");
                        }
                    }
                    catch (...) {}
                    if (!vk.empty())
                    {
                        gSavedSettings.setString("InRealmViewerSecret", vk);
                        gSavedSettings.saveToFile(gDirUtilp->getExpandedFilename(LL_PATH_USER_SETTINGS, "settings.xml"), TRUE);
                        if (LLFloater* fl = LLFloaterReg::findInstance("inrealm_control"))
                        {
                            if (LLLineEditor* key_input = fl->findChild<LLLineEditor>("input_inrealm_viewer_secret"))
                            {
                                key_input->setText(vk);
                            }
                            if (LLButton* btn_ref = fl->findChild<LLButton>("btn_refresh_scenes"))
                            {
                                btn_ref->onCommit();
                            }
                        }
                    }
                    onAgentParcelChanged();
                    showSystemTipSafe("InRealm: Paid L$" + std::to_string(amount) + " to dreamhomeco! Avatar bound, key saved automatically, balance L$" +
                                      std::to_string(bal) + " (" + std::to_string(slots) + " parcel slot(s)).");
                }
                else
                {
                    const std::string detail = extractErrorDetailFromLLSD(result, status);
                    LL_WARNS("InRealm") << "direct-pay failed: " << detail << " (" << status.toString() << ")" << LL_ENDL;
                    showSystemTipSafe("InRealm: payment credit failed — " + detail);
                }
            });
            return true;
        }
        if (lower_verb == "change_parcel" || lower_verb == "pay_parcel")
        {
            const bool is_pay = (lower_verb == "pay_parcel");
            const std::string live_api = gSavedSettings.getString("InRealmCloudApiBase");
            LLViewerRegion* region = gAgent.getRegion();
            if (live_api.empty() || !region)
            {
                showSystemTipSafe("InRealm: configure InRealmCloudApiBase and enter a region first.");
                return true;
            }
            std::string parcel_uuid;
            if (LLParcel* parcel = LLViewerParcelMgr::getInstance()->getAgentParcel())
            {
                parcel_uuid = parcel->getID().asString();
            }
            const LLVector3d origin_global = region->getOriginGlobal();
            std::ostringstream corner_ss;
            corner_ss << static_cast<long long>(std::llround(origin_global.mdV[VX])) << ","
                      << static_cast<long long>(std::llround(origin_global.mdV[VY]));

            boost::json::object payload;
            payload["region_name"] = region->getName();
            payload["region_corner"] = corner_ss.str();
            payload["parcel_uuid"] = parcel_uuid;
            const std::string body_str = boost::json::serialize(payload);

            std::string api_base = live_api;
            while (!api_base.empty() && api_base.back() == '/') api_base.pop_back();
            const std::string url = api_base + (is_pay ? "/api/v1/inrealm/parcels/pay-slot" : "/api/v1/inrealm/parcels/change");

            LLCoros::instance().launch(
                is_pay ? "InRealmPayParcelCoro" : "InRealmChangeParcelCoro",
                [url, body_str, is_pay]() {
                    LLCore::BufferArray::ptr_t raw_body(new LLCore::BufferArray());
                    raw_body->append(body_str.data(), body_str.size());
                    LLCore::HttpOptions::ptr_t options = std::make_shared<LLCore::HttpOptions>();
                    options->setFollowRedirects(false);
                    options->setRetries(0);
                    LLCore::HttpHeaders::ptr_t headers = std::make_shared<LLCore::HttpHeaders>();
                    headers->append("Content-Type", "application/json");
                    headers->append("Accept", "application/json");
                    appendInRealmSlIdentityHeaders(headers);
                    LLCoreHttpUtil::HttpCoroutineAdapter::ptr_t adapter =
                        std::make_shared<LLCoreHttpUtil::HttpCoroutineAdapter>("InRealmParcelAction", LLCore::HttpRequest::DEFAULT_POLICY_ID);
                    LLCore::HttpRequest::ptr_t req = std::make_shared<LLCore::HttpRequest>();
                    LLSD result = adapter->postRawAndSuspend(req, url, raw_body, options, headers);
                    LLCore::HttpStatus status = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(result);
                    if (status)
                    {
                        const auto& bin = result[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_RAW].asBinary();
                        std::string raw(bin.begin(), bin.end());
                        std::string msg = is_pay
                            ? "InRealm: paid for +1 parcel slot! You can now Rez Scene here."
                            : "InRealm: moved active scene to this parcel!";
                        try
                        {
                            auto v = boost::json::parse(raw);
                            if (v.is_object())
                            {
                                const auto& o = v.as_object();
                                if (is_pay)
                                {
                                    const int slots = json_get_int(o, "max_concurrent_scenes", 2);
                                    const int charged = json_get_int(o, "charged_linden", 0);
                                    const int bal = json_get_int(o, "paid_balance_linden", 0);
                                    msg = "InRealm: unlocked " + std::to_string(slots) + " parcel(s) (-L$" +
                                          std::to_string(charged) + ", balance L$" + std::to_string(bal) + "). Click Rez Scene!";
                                }
                                else if (const auto* m = o.if_contains("message"); m && m->is_string())
                                {
                                    msg = "InRealm: " + std::string(m->as_string().c_str());
                                }
                            }
                        }
                        catch (...) {}
                        showSystemTipSafe(msg);
                    }
                    else
                    {
                        std::string detail = status.toString();
                        try
                        {
                            const auto& bin = result[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_RAW].asBinary();
                            if (!bin.empty())
                            {
                                auto v = boost::json::parse(std::string(bin.begin(), bin.end()));
                                if (v.is_object())
                                {
                                    const std::string d = json_get_string(v.as_object(), "detail");
                                    if (!d.empty()) detail = d;
                                }
                            }
                        }
                        catch (...) {}
                        showSystemTipSafe("InRealm: " + detail);
                    }
                }
            );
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
        [this, region_name, region_corner, command_payload]() {
            this->applyAnchorChatCommandAsync(region_name, region_corner, command_payload);
        }
    );
    return true;
}

namespace {

std::string normalizeSlUsernameForCloud(const std::string& raw)
{
    std::string out;
    out.reserve(raw.size());
    for (unsigned char ch : raw)
    {
        if (std::isalnum(ch) || ch == '.' || ch == '_' || ch == '-')
        {
            out.push_back(static_cast<char>(std::tolower(ch)));
        }
        else if (ch == ' ' && !out.empty() && out.back() != '.')
        {
            out.push_back('.');
        }
    }
    while (!out.empty() && (out.back() == '.' || out.back() == '_' || out.back() == '-'))
    {
        out.pop_back();
    }
    if (out.size() > 64) out.resize(64);
    return out;
}

std::string hmacSha256Hex(const std::string& secret, const std::string& message)
{
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int len = 0;
    HMAC(EVP_sha256(),
         secret.data(), static_cast<int>(secret.size()),
         reinterpret_cast<const unsigned char*>(message.data()), message.size(),
         digest, &len);
    std::ostringstream oss;
    oss << std::hex << std::setfill('0');
    for (unsigned int i = 0; i < len; ++i)
    {
        oss << std::setw(2) << static_cast<unsigned int>(digest[i]);
    }
    return oss.str();
}

void appendInRealmSlIdentityHeaders(const LLCore::HttpHeaders::ptr_t& headers, std::string* out_username)
{
    std::string avatar_uuid = gAgent.getID().asString();
    std::transform(avatar_uuid.begin(), avatar_uuid.end(), avatar_uuid.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

    std::string raw_name;
    if (isAgentAvatarValid())
    {
        raw_name = gAgentAvatarp->getFullname();
    }
    std::string username = normalizeSlUsernameForCloud(raw_name);
    if (username.empty()) username = "sl-avatar";
    if (out_username) *out_username = username;

    headers->append("X-InRealm-SL-Avatar-UUID", avatar_uuid);
    headers->append("X-InRealm-SL-Username", username);

    std::string secret;
    if (gSavedSettings.controlExists("InRealmViewerSecret"))
    {
        secret = gSavedSettings.getString("InRealmViewerSecret");
    }
    if (secret.empty())
    {
        if (const char* env_secret = std::getenv("INREALM_VIEWER_SECRET"); env_secret && *env_secret)
        {
            secret = env_secret;
        }
    }
    if (!secret.empty())
    {
        const std::string ts = std::to_string(static_cast<long long>(std::time(nullptr)));
        std::string nonce = LLUUID::generateNewID().asString();
        nonce.erase(std::remove(nonce.begin(), nonce.end(), '-'), nonce.end());
        const std::string payload = avatar_uuid + "|" + username + "|" + ts + "|" + nonce;
        headers->append("X-InRealm-SL-Timestamp", ts);
        headers->append("X-InRealm-SL-Nonce", nonce);
        headers->append("X-InRealm-SL-Signature", hmacSha256Hex(secret, payload));
        LL_INFOS("InRealm") << "Signed SL identity: uuid=" << avatar_uuid
                            << " user=" << username
                            << " ts=" << ts
                            << " secret_len=" << secret.size() << LL_ENDL;
    }
    else
    {
        LL_WARNS("InRealm") << "No InRealmViewerSecret configured; sending unsigned SL identity for user=" << username << LL_ENDL;
    }
}

std::string extractErrorDetailFromLLSD(const LLSD& res, const LLCore::HttpStatus& st)
{
    std::string raw;
    if (res.has(LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_RAW))
    {
        const auto& bin = res[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_RAW].asBinary();
        raw.assign(bin.begin(), bin.end());
    }
    if (!raw.empty())
    {
        try
        {
            auto v = boost::json::parse(raw);
            if (v.is_object())
            {
                if (const auto* d = v.as_object().if_contains("detail"); d && d->is_string())
                {
                    return std::string(d->as_string().c_str());
                }
            }
        }
        catch (...) {}
        if (raw.size() <= 160) return raw;
    }
    return "HTTP " + st.toString();
}

void pollTrialStatusIfNeeded(InRealmSlHostBridge* bridge, double elapsed_seconds)
{
    static double s_last_trial_poll_sec = -20.0;
    static bool s_trial_warned_this_session = false;
    if (!bridge || !(elapsed_seconds - s_last_trial_poll_sec >= 15.0 || elapsed_seconds < s_last_trial_poll_sec))
    {
        return;
    }
    s_last_trial_poll_sec = elapsed_seconds;
    const std::string live_api = gSavedSettings.getString("InRealmCloudApiBase");
    if (live_api.empty())
    {
        return;
    }
    std::string api_base = live_api;
    while (!api_base.empty() && api_base.back() == '/') api_base.pop_back();
    const std::string url = api_base + "/api/v1/inrealm/trial/status";
    LLCoros::instance().launch("InRealmTrialPollCoro", [bridge, url]() {
        LLCore::HttpOptions::ptr_t options = std::make_shared<LLCore::HttpOptions>();
        options->setFollowRedirects(false);
        options->setRetries(0);
        LLCore::HttpHeaders::ptr_t headers = std::make_shared<LLCore::HttpHeaders>();
        headers->append("Accept", "application/json");
        appendInRealmSlIdentityHeaders(headers);
        LLCoreHttpUtil::HttpCoroutineAdapter::ptr_t adapter =
            std::make_shared<LLCoreHttpUtil::HttpCoroutineAdapter>("InRealmTrialPoll", LLCore::HttpRequest::DEFAULT_POLICY_ID);
        LLCore::HttpRequest::ptr_t req = std::make_shared<LLCore::HttpRequest>();
        LLSD res = adapter->getRawAndSuspend(req, url, options, headers);
        LLCore::HttpStatus st = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(
            res[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS]);
        if (!st) return;
        const auto& bin = res[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_RAW].asBinary();
        try
        {
            auto v = boost::json::parse(std::string(bin.begin(), bin.end()));
            if (!v.is_object()) return;
            const auto& root = v.as_object();
            if (json_get_bool(root, "paid", false))
            {
                s_trial_warned_this_session = false;
                return;
            }
            if (const auto* tv = root.if_contains("trial"); tv && tv->is_object())
            {
                const auto& tr = tv->as_object();
                if (json_get_bool(tr, "warn_1min", false) && !s_trial_warned_this_session)
                {
                    s_trial_warned_this_session = true;
                    showSystemTipSafe("InRealm: Your 1-week free trial is ending soon and will auto-derez. Click 'Pay for InRealm Scene' to keep using public scenes!");
                }
                if (json_get_bool(tr, "in_cooldown", false))
                {
                    s_trial_warned_this_session = false;
                    bridge->onAgentParcelChanged();
                    showSystemTipSafe("InRealm: Your 1-week free trial has ended and the scene auto-derezzed. Click 'Pay for InRealm Scene' to continue.");
                }
            }
        }
        catch (...) {}
    });
}

} // namespace

void InRealmSlHostBridge::fetchScenesListAsync(
    std::function<void(bool, const std::vector<CloudSceneSummary>&, const std::string&)> callback)
{
    const std::string api_base_raw = gSavedSettings.getString("InRealmCloudApiBase");
    std::string api_base = api_base_raw.empty() ? "https://inrealm2-api.onrender.com" : api_base_raw;
    while (!api_base.empty() && api_base.back() == '/') api_base.pop_back();

    LLCoros::instance().launch("InRealmFetchScenesCoro", [api_base, callback]() {
        LLCore::HttpOptions::ptr_t options = std::make_shared<LLCore::HttpOptions>();
        options->setFollowRedirects(false);
        options->setRetries(0);
        LLCoreHttpUtil::HttpCoroutineAdapter::ptr_t adapter =
            std::make_shared<LLCoreHttpUtil::HttpCoroutineAdapter>("InRealmFetchScenes", LLCore::HttpRequest::DEFAULT_POLICY_ID);

        // If no Viewer Key is saved locally, auto-sync it for paid avatars or issue a
        // one-time 1-week free trial key for public scenes on first open.
        if (gSavedSettings.controlExists("InRealmViewerSecret") &&
            gSavedSettings.getString("InRealmViewerSecret").empty())
        {
            LLCore::HttpHeaders::ptr_t sync_headers = std::make_shared<LLCore::HttpHeaders>();
            sync_headers->append("Accept", "application/json");
            appendInRealmSlIdentityHeaders(sync_headers);
            LLCore::HttpRequest::ptr_t sync_req = std::make_shared<LLCore::HttpRequest>();
            LLSD sync_res = adapter->getRawAndSuspend(sync_req, api_base + "/api/v1/inrealm/viewer-key/auto-sync", options, sync_headers);
            LLCore::HttpStatus sync_st = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(
                sync_res[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS]);
            if (sync_st)
            {
                try
                {
                    const auto& sbin = sync_res[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_RAW].asBinary();
                    auto sv = boost::json::parse(std::string(sbin.begin(), sbin.end()));
                    if (sv.is_object())
                    {
                        const auto& so = sv.as_object();
                        std::string vk = json_get_string(so, "viewer_key", "");
                        const bool is_paid = json_get_bool(so, "paid", false);
                        if (const auto* cr = so.if_contains("is_creator"); cr && cr->is_bool())
                        {
                            InRealmSlHostBridge::getInstance()->current_user_is_creator_ = cr->as_bool();
                        }
                        if (!vk.empty())
                        {
                            gSavedSettings.setString("InRealmViewerSecret", vk);
                            gSavedSettings.saveToFile(gDirUtilp->getExpandedFilename(LL_PATH_USER_SETTINGS, "settings.xml"), TRUE);
                            if (LLFloater* fl = LLFloaterReg::findInstance("inrealm_control"))
                            {
                                if (LLLineEditor* key_input = fl->findChild<LLLineEditor>("input_inrealm_viewer_secret"))
                                {
                                    key_input->setText(vk);
                                }
                            }
                            if (!is_paid)
                            {
                                showSystemTipSafe("InRealm: 1-week free trial key activated for public scenes!");
                            }
                            LL_INFOS("InRealm") << "Auto-synced Viewer Key (paid=" << (is_paid ? "true" : "false") << ")." << LL_ENDL;
                        }
                    }
                }
                catch (...) {}
            }
            else if (sync_st.getType() == 403)
            {
                const std::string detail = extractErrorDetailFromLLSD(sync_res, sync_st);
                if (callback) callback(false, {}, detail);
                return;
            }
        }

        LLCore::HttpHeaders::ptr_t headers = std::make_shared<LLCore::HttpHeaders>();
        headers->append("Accept", "application/json");
        std::string sl_username;
        appendInRealmSlIdentityHeaders(headers, &sl_username);

        LLCore::HttpRequest::ptr_t req = std::make_shared<LLCore::HttpRequest>();

        LLSD res = adapter->getRawAndSuspend(req, api_base + "/api/v1/inrealm/scenes", options, headers);
        LLCore::HttpStatus st = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(
            res[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS]);
        if (!st)
        {
            const std::string detail = extractErrorDetailFromLLSD(res, st);
            LL_WARNS("InRealm") << "fetchScenesListAsync failed: " << detail << " (" << st.toString() << ")" << LL_ENDL;
            if (callback) callback(false, {}, detail);
            return;
        }
        const auto& bin = res[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_RAW].asBinary();
        std::string raw(bin.begin(), bin.end());
        std::vector<CloudSceneSummary> list;
        try
        {
            auto v = boost::json::parse(raw);
            if (v.is_object())
            {
                const auto& root = v.as_object();
                if (const auto* cr = root.if_contains("is_creator"); cr && cr->is_bool())
                {
                    InRealmSlHostBridge::getInstance()->current_user_is_creator_ = cr->as_bool();
                }
                if (const auto* auth_val = root.if_contains("authorized"); auth_val && auth_val->is_bool() && !auth_val->as_bool())
                {
                    if (callback) callback(false, {}, "Avatar '" + sl_username + "' is not authorized for InRealm scenes.");
                    return;
                }
                if (const auto* scenes_val = root.if_contains("scenes"); scenes_val && scenes_val->is_array())
                {
                    for (const auto& el : scenes_val->as_array())
                    {
                        if (!el.is_object()) continue;
                        const auto& o = el.as_object();
                        CloudSceneSummary s;
                        s.id = json_get_string(o, "scene_id", json_get_string(o, "id"));
                        s.title = json_get_string(o, "title", s.id);
                        s.status = json_get_string(o, "status", "published");
                        s.visibility = json_get_string(o, "visibility", "public");
                        if (const auto* caps_val = o.if_contains("capabilities"); caps_val && caps_val->is_object())
                        {
                            const auto& co = caps_val->as_object();
                            if (const auto* v = co.if_contains("sky"); v && v->is_bool()) s.cap_sky = v->as_bool();
                            if (const auto* v = co.if_contains("ocean"); v && v->is_bool()) s.cap_ocean = v->as_bool();
                            if (const auto* v = co.if_contains("lake"); v && v->is_bool()) s.cap_lake = v->as_bool();
                            if (const auto* v = co.if_contains("river"); v && v->is_bool()) s.cap_river = v->as_bool();
                            if (const auto* v = co.if_contains("river_lake"); v && v->is_bool()) s.cap_river_lake = v->as_bool();
                            if (s.cap_river_lake && !s.cap_lake && !s.cap_river) s.cap_lake = true;
                            if (const auto* v = co.if_contains("season"); v && v->is_bool()) s.cap_season = v->as_bool();
                            if (const auto* v = co.if_contains("wind"); v && v->is_bool()) s.cap_wind = v->as_bool();
                            if (const auto* v = co.if_contains("foliage_scale"); v && v->is_bool()) s.cap_foliage_scale = v->as_bool();
                        }
                        if (!s.id.empty()) list.push_back(std::move(s));
                    }
                }
            }
            else if (v.is_array())
            {
                for (const auto& el : v.as_array())
                {
                    if (!el.is_object()) continue;
                    const auto& o = el.as_object();
                    CloudSceneSummary s;
                    s.id = json_get_string(o, "id");
                    s.title = json_get_string(o, "title", s.id);
                    s.status = json_get_string(o, "status", "draft");
                    if (!s.id.empty()) list.push_back(std::move(s));
                }
            }
        }
        catch (const std::exception& ex)
        {
            if (callback) callback(false, {}, ex.what());
            return;
        }
        if (callback) callback(true, list, "");
    });
}

void InRealmSlHostBridge::activateCloudSceneAsync(
    const std::string& scene_id,
    std::function<void(bool, const std::string&)> callback,
    std::optional<float> override_anchor_z,
    bool confirm_extra_slot)
{
    const std::string live_api = gSavedSettings.getString("InRealmCloudApiBase");
    std::string api_base = live_api.empty() ? "https://inrealm2-api.onrender.com" : live_api;
    while (!api_base.empty() && api_base.back() == '/') api_base.pop_back();
    LLViewerRegion* region = gAgent.getRegion();
    const std::string region_name = region ? region->getName() : "";
    std::string parcel_uuid;
    float parcel_cx = 128.0f;
    float parcel_cy = 128.0f;
    if (LLParcel* cur_parcel = LLViewerParcelMgr::getInstance()->getAgentParcel())
    {
        const LLUUID pid = cur_parcel->getID();
        if (pid.notNull())
        {
            parcel_uuid = pid.asString();
        }
        const LLVector3& pmin = cur_parcel->getAABBMin();
        const LLVector3& pmax = cur_parcel->getAABBMax();
        if (pmax.mV[VX] > pmin.mV[VX] + 0.5f && pmax.mV[VY] > pmin.mV[VY] + 0.5f)
        {
            parcel_cx = 0.5f * (pmin.mV[VX] + pmax.mV[VX]);
            parcel_cy = 0.5f * (pmin.mV[VY] + pmax.mV[VY]);
        }
        else if (region)
        {
            const LLVector3 av = region->getPosRegionFromGlobal(gAgent.getPositionGlobal());
            parcel_cx = av.mV[VX];
            parcel_cy = av.mV[VY];
        }
    }
    const LLVector3 av_reg = region ? region->getPosRegionFromGlobal(gAgent.getPositionGlobal()) : LLVector3(128.0f, 128.0f, 20.0f);
    const float avatar_z = av_reg.mV[VZ];
    float target_z = override_anchor_z.has_value() ? std::clamp(*override_anchor_z, 0.0f, 4096.0f) : avatar_z;

    // Reuse the parcel's existing anchor when on the same parcel & similar altitude (within 20m in Z)
    // so switching Official / Basic / Private scenes NEVER drifts or misaligns!
    bool reused_parcel_anchor = false;
    if (!override_anchor_z.has_value() && region)
    {
        const auto cur_anchor_agent = scene_builder_.anchorPosition();
        if (std::fabs(cur_anchor_agent[0]) > 0.1f || std::fabs(cur_anchor_agent[1]) > 0.1f || std::fabs(cur_anchor_agent[2]) > 0.1f)
        {
            const LLVector3 cur_reg = region->getPosRegionFromAgent(
                LLVector3(cur_anchor_agent[0], cur_anchor_agent[1], cur_anchor_agent[2]));
            if (cur_reg.mV[VX] >= 0.0f && cur_reg.mV[VX] <= 256.0f &&
                cur_reg.mV[VY] >= 0.0f && cur_reg.mV[VY] <= 256.0f &&
                std::fabs(cur_reg.mV[VZ] - avatar_z) <= 20.0f)
            {
                parcel_cx = cur_reg.mV[VX];
                parcel_cy = cur_reg.mV[VY];
                target_z = cur_reg.mV[VZ];
                reused_parcel_anchor = true;
                LL_INFOS("InRealm") << "Reusing same-parcel anchor for Rez: ("
                                    << parcel_cx << ", " << parcel_cy << ", " << target_z << ")" << LL_ENDL;
            }
        }
    }

    // Enforce max 100m distance from avatar position on Rez Scene (only when computing a fresh anchor)
    const float dx_rez = parcel_cx - av_reg.mV[VX];
    const float dy_rez = parcel_cy - av_reg.mV[VY];
    const float dz_rez = target_z - avatar_z;
    const float dist3d_rez = std::sqrt(dx_rez * dx_rez + dy_rez * dy_rez + dz_rez * dz_rez);
    if (!reused_parcel_anchor && (std::fabs(dz_rez) > 100.0f || dist3d_rez > 100.0f))
    {
        if (std::fabs(dz_rez) > 100.0f)
        {
            char msg[180];
            std::snprintf(msg, sizeof(msg), "Rez height cannot differ from the current avatar by more than 100m (current Z=%.1f, allowed %.1f ~ %.1f)",
                avatar_z, std::max(0.0f, avatar_z - 100.0f), std::min(4096.0f, avatar_z + 100.0f));
            if (callback) callback(false, msg);
            return;
        }
        // Clamp horizontal offset within 100m sphere around avatar when standing in corner of a huge parcel
        const float max_xy = std::sqrt(std::max(0.0f, 100.0f * 100.0f - dz_rez * dz_rez));
        const float xy_len = std::sqrt(dx_rez * dx_rez + dy_rez * dy_rez);
        if (xy_len > max_xy && xy_len > 1e-3f)
        {
            parcel_cx = av_reg.mV[VX] + dx_rez * (max_xy / xy_len);
            parcel_cy = av_reg.mV[VY] + dy_rez * (max_xy / xy_len);
        }
    }

    LLCoros::instance().launch("InRealmActivateSceneCoro", [this, api_base, region_name, parcel_uuid, parcel_cx, parcel_cy, target_z, confirm_extra_slot, scene_id, callback]() {
        boost::json::object payload;
        payload["region_name"] = region_name;
        payload["parcel_uuid"] = parcel_uuid;
        payload["placement_mode"] = "parcel_center";
        payload["anchor_x"] = parcel_cx;
        payload["anchor_y"] = parcel_cy;
        payload["elevation_mode"] = "fixed_altitude";
        payload["fixed_altitude_m"] = target_z;
        payload["anchor_z"] = target_z;
        payload["confirm_extra_slot"] = confirm_extra_slot;
        std::string body_str = boost::json::serialize(payload);

        LLCore::BufferArray::ptr_t raw_body(new LLCore::BufferArray());
        raw_body->append(body_str.data(), body_str.size());

        LLCore::HttpOptions::ptr_t options = std::make_shared<LLCore::HttpOptions>();
        options->setFollowRedirects(false);
        options->setRetries(0);
        LLCore::HttpHeaders::ptr_t headers = std::make_shared<LLCore::HttpHeaders>();
        headers->append("Content-Type", "application/json");
        headers->append("Accept", "application/json");
        appendInRealmSlIdentityHeaders(headers);

        LLCoreHttpUtil::HttpCoroutineAdapter::ptr_t adapter =
            std::make_shared<LLCoreHttpUtil::HttpCoroutineAdapter>("InRealmActivateScene", LLCore::HttpRequest::DEFAULT_POLICY_ID);
        LLCore::HttpRequest::ptr_t req = std::make_shared<LLCore::HttpRequest>();

        LLSD res = adapter->postRawAndSuspend(req, api_base + "/api/v1/inrealm/scenes/" + scene_id + "/rez", raw_body, options, headers);
        LLCore::HttpStatus st = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(
            res[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS]);
        if (!st)
        {
            const std::string detail = extractErrorDetailFromLLSD(res, st);
            LL_WARNS("InRealm") << "activateCloudSceneAsync failed: " << detail << " (" << st.toString() << ")" << LL_ENDL;
            if (callback) callback(false, "Activate failed: " + detail);
            return;
        }
        g_local_basic_active = false;
        enableInRealmModeManually();
        onAgentParcelChanged();
        if (callback) callback(true, "Activated scene: " + scene_id);
    });
}

void clearInRealmPlantPackModels(InRealmSceneBuilder& builder);

void rezPrivateCloudSceneOverlayAsync(
    const std::string& scene_id,
    std::function<void(bool, const std::string&)> callback)
{
    auto* bridge = InRealmSlHostBridge::getInstance();
    if (!bridge || scene_id.empty())
    {
        if (callback) callback(false, "Invalid scene_id");
        return;
    }
    const std::string live_api = gSavedSettings.getString("InRealmCloudApiBase");
    std::string api_base = live_api.empty() ? "https://inrealm2-api.onrender.com" : live_api;
    while (!api_base.empty() && api_base.back() == '/') api_base.pop_back();

    LLCoros::instance().launch("InRealmRezPrivateOverlayCoro", [bridge, api_base, scene_id, callback]() {
        LLCore::HttpOptions::ptr_t options = std::make_shared<LLCore::HttpOptions>();
        options->setFollowRedirects(false);
        options->setRetries(0);
        options->setTimeout(30);
        LLCore::HttpHeaders::ptr_t headers = std::make_shared<LLCore::HttpHeaders>();
        headers->append("Accept", "application/json");
        appendInRealmSlIdentityHeaders(headers);

        LLCoreHttpUtil::HttpCoroutineAdapter::ptr_t adapter =
            std::make_shared<LLCoreHttpUtil::HttpCoroutineAdapter>("InRealmRezPrivateOverlay", LLCore::HttpRequest::DEFAULT_POLICY_ID);
        LLCore::HttpRequest::ptr_t req = std::make_shared<LLCore::HttpRequest>();

        LLSD res = adapter->getRawAndSuspend(req, api_base + "/api/v1/inrealm/scenes/" + scene_id + "/private-load", options, headers);
        LLCore::HttpStatus st = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(
            res[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS]);
        if (!st || !res.has(LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_RAW))
        {
            const std::string detail = extractErrorDetailFromLLSD(res, st);
            LL_WARNS("InRealm") << "rezPrivateCloudSceneOverlayAsync failed: " << detail << " (" << st.toString() << ")" << LL_ENDL;
            if (callback) callback(false, detail);
            return;
        }

        const LLSD::Binary& raw = res[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_RAW].asBinary();
        try
        {
            const auto jv = boost::json::parse(std::string(reinterpret_cast<const char*>(raw.data()), raw.size()));
            if (!jv.is_object())
            {
                if (callback) callback(false, "Invalid private-load JSON");
                return;
            }
            const auto& root = jv.as_object();
            const std::string title = json_get_string(root, "title", scene_id);
            const auto* manifest_val = root.if_contains("manifest");
            if (!manifest_val || !manifest_val->is_object())
            {
                if (callback) callback(false, "Missing manifest in private scene");
                return;
            }
            const auto& manifest = manifest_val->as_object();

            std::unordered_map<std::string, SignedAssetGrant> grants_by_path;
            if (const auto* assets_val = root.if_contains("assets"); assets_val && assets_val->is_array())
            {
                for (const auto& av : assets_val->as_array())
                {
                    if (!av.is_object()) continue;
                    const auto& ao = av.as_object();
                    SignedAssetGrant g;
                    g.path = json_get_string(ao, "path");
                    g.sha256 = json_get_string(ao, "sha256");
                    g.url = json_get_string(ao, "url");
                    g.media_type = json_get_string(ao, "media_type", "model/gltf-binary");
                    if (!g.path.empty() && !g.url.empty())
                    {
                        grants_by_path[g.path] = std::move(g);
                    }
                }
            }

            auto& builder = bridge->sceneBuilder();
            // Clear ONLY existing private plantpack:* overlay models — NEVER touch Official Scene / terrain / water!
            clearInRealmPlantPackModels(builder);

            // Reuse existing Official/Basic parcel anchor if active; otherwise initialize anchor at parcel center
            auto anchor = builder.anchorPosition();
            const bool anchor_empty =
                (std::fabs(anchor[0]) < 0.1f && std::fabs(anchor[1]) < 0.1f && std::fabs(anchor[2]) < 0.1f);
            if (anchor_empty)
            {
                const LLVector3 av = gAgent.getPositionAgent();
                float ax = av.mV[VX], ay = av.mV[VY], az = std::max(av.mV[VZ] - 0.85f, 0.0f);
                if (LLViewerRegion* reg = gAgent.getRegion())
                {
                    if (LLParcel* par = LLViewerParcelMgr::getInstance()->getAgentParcel())
                    {
                        const LLVector3 pmin = par->getAABBMin();
                        const LLVector3 pmax = par->getAABBMax();
                        if (pmax.mV[VX] > pmin.mV[VX] + 0.5f && pmax.mV[VY] > pmin.mV[VY] + 0.5f)
                        {
                            const LLVector3 pc_agent = reg->getPosAgentFromRegion(
                                LLVector3(0.5f * (pmin.mV[VX] + pmax.mV[VX]), 0.5f * (pmin.mV[VY] + pmax.mV[VY]), az));
                            ax = pc_agent.mV[VX];
                            ay = pc_agent.mV[VY];
                        }
                    }
                }
                builder.setAnchorPosition({ax, ay, az});
                g_active_scene_cap_season = true;
            }

            int loaded_count = 0;
            if (const auto* content_val = manifest.if_contains("content"); content_val && content_val->is_object())
            {
                if (const auto* models_val = content_val->as_object().if_contains("models"); models_val && models_val->is_array())
                {
                    std::unordered_set<std::string> fetched_assets;
                    int seq = 0;
                    for (const auto& m_val : models_val->as_array())
                    {
                        if (!m_val.is_object()) continue;
                        const auto& m = m_val.as_object();
                        std::string m_id = json_get_string(m, "id", "priv_" + std::to_string(++seq));
                        const std::string m_name = json_get_string(m, "name", m_id);
                        const std::string m_asset = json_get_string(m, "asset");
                        // Never let a legacy Private Scene inject Official terrain.glb on top of the active Official Scene
                        if (m_asset.find("terrain.glb") != std::string::npos) continue;
                        auto git = grants_by_path.find(m_asset);
                        if (git == grants_by_path.end()) continue;

                        if (m_id.rfind("plantpack:", 0) != 0)
                        {
                            m_id = "plantpack:" + m_id;
                        }
                        std::vector<uint8_t> glb_bytes;
                        std::string dl_err;
                        if (fetched_assets.find(m_asset) == fetched_assets.end())
                        {
                            if (!InRealmAssetLoader::downloadAndVerifyGrant(git->second, glb_bytes, dl_err))
                            {
                                LL_WARNS("InRealm") << "Private overlay GLB download failed: " << m_asset << " err=" << dl_err << LL_ENDL;
                                continue;
                            }
                            fetched_assets.insert(m_asset);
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
                        std::string load_err;
                        if (builder.loadCloudModel(m_id, m_name, m_asset, glb_bytes, pos, quat, scl, load_err))
                        {
                            ++loaded_count;
                        }
                    }
                }
            }

            bridge->enableInRealmModeManually();
            LL_INFOS("InRealm") << "Loaded Private Scene overlay '" << title << "' (" << scene_id
                                << "): " << loaded_count << " models (Official Scene untouched)" << LL_ENDL;
            if (callback)
            {
                callback(true, "Private Scene \"" + title + "\" (" + std::to_string(loaded_count) + " items, Official Scene kept)");
            }
        }
        catch (const std::exception& ex)
        {
            if (callback) callback(false, ex.what());
        }
    });
}

void InRealmSlHostBridge::fetchAccountSummaryAsync(
    std::function<void(bool, int, const std::vector<AccountLicenseSummary>&, const std::string&)> callback)
{
    const std::string live_api = gSavedSettings.getString("InRealmCloudApiBase");
    std::string api_base = live_api.empty() ? "https://inrealm2-api.onrender.com" : live_api;
    while (!api_base.empty() && api_base.back() == '/') api_base.pop_back();

    LLCoros::instance().launch("InRealmFetchAccountSummaryCoro", [api_base, callback]() {
        LLCore::HttpOptions::ptr_t options = std::make_shared<LLCore::HttpOptions>();
        options->setFollowRedirects(false);
        options->setRetries(0);
        LLCore::HttpHeaders::ptr_t headers = std::make_shared<LLCore::HttpHeaders>();
        headers->append("Accept", "application/json");
        appendInRealmSlIdentityHeaders(headers);

        LLCoreHttpUtil::HttpCoroutineAdapter::ptr_t adapter =
            std::make_shared<LLCoreHttpUtil::HttpCoroutineAdapter>("InRealmFetchAccountSummary", LLCore::HttpRequest::DEFAULT_POLICY_ID);
        LLCore::HttpRequest::ptr_t req = std::make_shared<LLCore::HttpRequest>();

        LLSD res = adapter->getRawAndSuspend(req, api_base + "/api/v1/inrealm/account/summary", options, headers);
        LLCore::HttpStatus st = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(
            res[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS]);
        if (!st)
        {
            const std::string detail = extractErrorDetailFromLLSD(res, st);
            if (callback) callback(false, 0, {}, detail);
            return;
        }
        const LLSD::Binary& raw_bin = res[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_RAW].asBinary();
        const std::string body(reinterpret_cast<const char*>(raw_bin.data()), raw_bin.size());
        std::vector<AccountLicenseSummary> out_lics;
        int balance = 0;
        try {
            auto v = boost::json::parse(body);
            if (v.is_object())
            {
                const auto& o = v.as_object();
                if (const auto* b = o.if_contains("paid_balance_linden"); b && b->is_number())
                    balance = static_cast<int>(b->is_int64() ? b->as_int64() : b->as_double());
                if (const auto* arr = o.if_contains("licenses"); arr && arr->is_array())
                {
                    for (const auto& lv : arr->as_array())
                    {
                        if (!lv.is_object()) continue;
                        const auto& lo = lv.as_object();
                        AccountLicenseSummary s;
                        s.id = json_get_string(lo, "id");
                        s.region_name = json_get_string(lo, "region_name");
                        s.parcel_id = json_get_string(lo, "parcel_id");
                        s.plan_tier = json_get_string(lo, "plan_tier", "full");
                        if (const auto* zv = lo.if_contains("base_anchor_z"); zv && zv->is_number())
                        {
                            s.has_base_z = true;
                            s.base_anchor_z = static_cast<float>(zv->is_double() ? zv->as_double() : static_cast<double>(zv->as_int64()));
                        }
                        if (!s.id.empty()) out_lics.push_back(std::move(s));
                    }
                }
            }
        } catch (...) {
            if (callback) callback(false, 0, {}, "JSON parse error");
            return;
        }
        if (callback) callback(true, balance, out_lics, "");
    });
}

void InRealmSlHostBridge::switchParcelLicenseTierAsync(
    const std::string& license_id,
    const std::string& plan_tier,
    std::function<void(bool, const std::string&)> callback)
{
    const std::string live_api = gSavedSettings.getString("InRealmCloudApiBase");
    std::string api_base = live_api.empty() ? "https://inrealm2-api.onrender.com" : live_api;
    while (!api_base.empty() && api_base.back() == '/') api_base.pop_back();

    LLCoros::instance().launch("InRealmSwitchParcelTierCoro", [api_base, license_id, plan_tier, callback]() {
        boost::json::object payload;
        payload["license_id"] = license_id;
        payload["plan_tier"] = plan_tier;
        const std::string body_str = boost::json::serialize(payload);
        LLCore::BufferArray::ptr_t raw_body(new LLCore::BufferArray());
        raw_body->append(body_str.data(), body_str.size());

        LLCore::HttpOptions::ptr_t options = std::make_shared<LLCore::HttpOptions>();
        options->setFollowRedirects(false);
        options->setRetries(0);
        LLCore::HttpHeaders::ptr_t headers = std::make_shared<LLCore::HttpHeaders>();
        headers->append("Content-Type", "application/json");
        headers->append("Accept", "application/json");
        appendInRealmSlIdentityHeaders(headers);

        LLCoreHttpUtil::HttpCoroutineAdapter::ptr_t adapter =
            std::make_shared<LLCoreHttpUtil::HttpCoroutineAdapter>("InRealmSwitchParcelTier", LLCore::HttpRequest::DEFAULT_POLICY_ID);
        LLCore::HttpRequest::ptr_t req = std::make_shared<LLCore::HttpRequest>();

        LLSD res = adapter->postRawAndSuspend(req, api_base + "/api/v1/inrealm/parcel-license/plan-tier", raw_body, options, headers);
        LLCore::HttpStatus st = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(
            res[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS]);
        if (!st)
        {
            if (callback) callback(false, extractErrorDetailFromLLSD(res, st));
            return;
        }
        std::string msg = "Switched successfully";
        try {
            const LLSD::Binary& raw_bin = res[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_RAW].asBinary();
            auto v = boost::json::parse(std::string(reinterpret_cast<const char*>(raw_bin.data()), raw_bin.size()));
            if (v.is_object()) msg = json_get_string(v.as_object(), "message", msg);
        } catch (...) {}
        if (callback) callback(true, msg);
    });
}

void InRealmSlHostBridge::revokeParcelLicenseAsync(
    const std::string& license_id,
    std::function<void(bool, const std::string&)> callback)
{
    const std::string live_api = gSavedSettings.getString("InRealmCloudApiBase");
    std::string api_base = live_api.empty() ? "https://inrealm2-api.onrender.com" : live_api;
    while (!api_base.empty() && api_base.back() == '/') api_base.pop_back();

    LLCoros::instance().launch("InRealmRevokeParcelLicenseCoro", [api_base, license_id, callback]() {
        boost::json::object payload;
        payload["license_id"] = license_id;
        const std::string body_str = boost::json::serialize(payload);
        LLCore::BufferArray::ptr_t raw_body(new LLCore::BufferArray());
        raw_body->append(body_str.data(), body_str.size());

        LLCore::HttpOptions::ptr_t options = std::make_shared<LLCore::HttpOptions>();
        options->setFollowRedirects(false);
        options->setRetries(0);
        LLCore::HttpHeaders::ptr_t headers = std::make_shared<LLCore::HttpHeaders>();
        headers->append("Content-Type", "application/json");
        headers->append("Accept", "application/json");
        appendInRealmSlIdentityHeaders(headers);

        LLCoreHttpUtil::HttpCoroutineAdapter::ptr_t adapter =
            std::make_shared<LLCoreHttpUtil::HttpCoroutineAdapter>("InRealmRevokeParcelLicense", LLCore::HttpRequest::DEFAULT_POLICY_ID);
        LLCore::HttpRequest::ptr_t req = std::make_shared<LLCore::HttpRequest>();

        LLSD res = adapter->postRawAndSuspend(req, api_base + "/api/v1/inrealm/parcel-license/revoke", raw_body, options, headers);
        LLCore::HttpStatus st = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(
            res[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS]);
        if (!st)
        {
            if (callback) callback(false, extractErrorDetailFromLLSD(res, st));
            return;
        }
        std::string msg = "Parcel license removed";
        try {
            const LLSD::Binary& raw_bin = res[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_RAW].asBinary();
            auto v = boost::json::parse(std::string(reinterpret_cast<const char*>(raw_bin.data()), raw_bin.size()));
            if (v.is_object()) msg = json_get_string(v.as_object(), "message", msg);
        } catch (...) {}
        if (callback) callback(true, msg);
    });
}

void InRealmSlHostBridge::deletePrivateSceneAsync(
    const std::string& scene_id,
    std::function<void(bool, const std::string&)> callback)
{
    const std::string live_api = gSavedSettings.getString("InRealmCloudApiBase");
    std::string api_base = live_api.empty() ? "https://inrealm2-api.onrender.com" : live_api;
    while (!api_base.empty() && api_base.back() == '/') api_base.pop_back();

    LLCoros::instance().launch("InRealmDeletePrivateSceneCoro", [this, api_base, scene_id, callback]() {
        const std::string body_str = "{}";
        LLCore::BufferArray::ptr_t raw_body(new LLCore::BufferArray());
        raw_body->append(body_str.data(), body_str.size());

        LLCore::HttpOptions::ptr_t options = std::make_shared<LLCore::HttpOptions>();
        options->setFollowRedirects(false);
        options->setRetries(0);
        LLCore::HttpHeaders::ptr_t headers = std::make_shared<LLCore::HttpHeaders>();
        headers->append("Content-Type", "application/json");
        headers->append("Accept", "application/json");
        appendInRealmSlIdentityHeaders(headers);

        LLCoreHttpUtil::HttpCoroutineAdapter::ptr_t adapter =
            std::make_shared<LLCoreHttpUtil::HttpCoroutineAdapter>("InRealmDeletePrivateScene", LLCore::HttpRequest::DEFAULT_POLICY_ID);
        LLCore::HttpRequest::ptr_t req = std::make_shared<LLCore::HttpRequest>();

        LLSD res = adapter->postRawAndSuspend(req, api_base + "/api/v1/inrealm/scenes/" + scene_id + "/delete", raw_body, options, headers);
        LLCore::HttpStatus st = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(
            res[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS]);
        if (!st)
        {
            const std::string detail = extractErrorDetailFromLLSD(res, st);
            LL_WARNS("InRealm") << "deletePrivateSceneAsync failed: " << detail << " (" << st.toString() << ")" << LL_ENDL;
            if (callback) callback(false, "Delete failed: " + detail);
            return;
        }
        onAgentParcelChanged();
        if (callback) callback(true, "Deleted private scene.");
    });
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
    g_bridge_shutting_down.store(false);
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
    if (isViewerWindowMinimized())
    {
        return;
    }
    const int mode = liveEnvState().world_filter_mode;
    if (mode < 0)
    {
        WorldFilterGlState& st = worldFilterGl();
        if (st.tex && (st.tex_w > 0 || st.tex_h > 0))
        {
            glDeleteTextures(1, &st.tex);
            st.tex = 0;
            st.tex_w = 0;
            st.tex_h = 0;
        }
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
    if (!st.tex)
    {
        glGenTextures(1, &st.tex);
    }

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
