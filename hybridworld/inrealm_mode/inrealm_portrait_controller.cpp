#include "inrealm_portrait_controller.h"
#include <cmath>
#include <algorithm>

float InRealmPortraitController::modeToVfov(InRealmLensMode mode) {
    switch (mode) {
        case InRealmLensMode::MM50:  return 0.4712f; // 27.0 deg
        case InRealmLensMode::MM85:  return 0.2810f; // 16.1 deg
        case InRealmLensMode::MM135: return 0.1780f; // 10.2 deg
        case InRealmLensMode::Default:
        default:                     return 1.0472f; // 60.0 deg
    }
}

float InRealmPortraitController::dot(const InRealmVec3& a, const InRealmVec3& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

float InRealmPortraitController::length(const InRealmVec3& v) {
    return std::sqrt(std::max(dot(v, v), 1e-6f));
}

InRealmVec3 InRealmPortraitController::normalize(const InRealmVec3& v) {
    float l = length(v);
    return {v.x / l, v.y / l, v.z / l};
}

InRealmVec4 InRealmPortraitController::lerp4(const InRealmVec4& a, const InRealmVec4& b, float t) {
    return {
        a.x + (b.x - a.x) * t,
        a.y + (b.y - a.y) * t,
        a.z + (b.z - a.z) * t,
        a.w + (b.w - a.w) * t
    };
}

InRealmVec3 InRealmPortraitController::transformDirToViewSpace(const InRealmVec3& d, const float* mv) {
    if (!mv) return normalize(d);
    // OpenGL column-major 4x4 matrix upper 3x3 rotation
    InRealmVec3 out;
    out.x = mv[0] * d.x + mv[4] * d.y + mv[8]  * d.z;
    out.y = mv[1] * d.x + mv[5] * d.y + mv[9]  * d.z;
    out.z = mv[2] * d.x + mv[6] * d.y + mv[10] * d.z;
    return normalize(out);
}

void InRealmPortraitController::update(float dt,
                                       const InRealmVec3& head_pos,
                                       const InRealmVec3& face_fwd,
                                       const InRealmVec3& face_left,
                                       const InRealmVec3& face_up,
                                       const InRealmVec3& cam_pos,
                                       const InRealmVec3& sun_dir,
                                       const float* modelview_col_major,
                                       float base_vfov_rad,
                                       bool is_mouselook)
{
    dt = std::clamp(dt, 0.001f, 0.1f);
    const float ema = 1.0f - std::exp(-dt * 4.5f);

    // =========================================================================
    // 1. Portrait Lens & Dolly Zoom (Anti-Distortion)
    // =========================================================================
    // Use un-dollied base distance so dolly_distance_scale never creates a ping-pong feedback loop
    const float prev_dolly = std::max(mOutput.dolly_distance_scale, 1.0f);
    const float dist_to_face = length(cam_pos - head_pos) / prev_dolly;
    float target_vfov = base_vfov_rad;
    bool active_lens = false;

    if (!is_mouselook) {
        if (mConfig.lens_mode != InRealmLensMode::Default) {
            target_vfov = modeToVfov(mConfig.lens_mode);
            active_lens = true;
        } else if (mConfig.auto_closeup_lens && dist_to_face < 2.4f) {
            // Gentle smoothstep transition toward ~50mm between 2.4m and 1.0m (no jarring Vertigo jump)
            float t = std::clamp((2.4f - dist_to_face) / 1.4f, 0.0f, 1.0f);
            float smooth_t = t * t * (3.0f - 2.0f * t);
            target_vfov = base_vfov_rad + (0.55f - base_vfov_rad) * smooth_t;
            active_lens = (smooth_t > 0.01f);
        }
    }

    mSmoothedVfov += (target_vfov - mSmoothedVfov) * ema;
    mOutput.override_fov = active_lens || (std::fabs(mSmoothedVfov - base_vfov_rad) > 0.002f);
    mOutput.current_vfov_rad = mSmoothedVfov;

    if (mOutput.override_fov) {
        float denom = std::max(std::tan(mSmoothedVfov * 0.5f), 0.05f);
        float scale = std::tan(base_vfov_rad * 0.5f) / denom;
        mOutput.dolly_distance_scale = std::clamp(scale, 1.0f, 3.2f);
    } else {
        mOutput.dolly_distance_scale = 1.0f;
    }

    // =========================================================================
    // 2. 3-Point Cinema Face Auto-Lighting (Avatar-Only)
    // =========================================================================
    if (mConfig.light_mode == InRealmFaceLightMode::Off) {
        mSmoothedMaster += (0.0f - mSmoothedMaster) * ema;
        mOutput.light_tint.w = mSmoothedMaster;
        return;
    }

    mSmoothedMaster += (1.0f - mSmoothedMaster) * ema;

    const InRealmVec3 fwd  = normalize(face_fwd);
    const InRealmVec3 left = normalize(face_left);
    const InRealmVec3 up   = normalize(face_up);
    const InRealmVec3 sun  = normalize(sun_dir);

    const float sun_dot = dot(fwd, sun); // < 0: backlight, > 0: frontlight
    const bool is_noon  = (sun.z > 0.72f);
    const bool is_night = (sun.z < 0.05f);

    float key_w = 0.55f, fill_w = 0.35f, rim_w = 0.45f;
    switch (mConfig.light_mode) {
        case InRealmFaceLightMode::Natural:
            key_w = 0.40f; fill_w = 0.30f; rim_w = 0.25f;
            break;
        case InRealmFaceLightMode::Studio:
            key_w = 0.65f; fill_w = 0.32f; rim_w = 0.55f;
            break;
        case InRealmFaceLightMode::Cinema:
            key_w = 0.72f; fill_w = 0.22f; rim_w = 0.85f;
            break;
        default:
            break;
    }

    // Backlight & night compensation
    if (sun_dot < 0.0f) {
        key_w  *= (1.0f + (-sun_dot) * 0.35f);
        fill_w *= (1.0f + (-sun_dot) * 0.45f);
    }
    if (is_night) {
        fill_w *= 1.25f;
    }

    // World space directions (SL bone: +X forward, +Y left, +Z up)
    InRealmVec3 key_dir  = normalize(fwd * 0.76f + left * 0.42f + up * 0.48f);
    // Noon top-light -> drop Fill light below chin as a Bounce Reflector
    InRealmVec3 fill_dir = normalize(fwd * 0.80f - left * 0.52f + up * (is_noon ? -0.38f : 0.12f));
    InRealmVec3 rim_dir  = normalize(fwd * -0.72f - left * 0.45f + up * 0.52f);

    // Skin color temperature protection (warm bias at night to prevent blue/purple cast)
    float temp = std::clamp(mConfig.color_temp + (is_night ? 0.22f : 0.0f), -1.0f, 1.0f);
    InRealmVec3 tint = {
        1.0f + std::max(temp, 0.0f) * 0.12f,
        1.0f - std::fabs(temp) * 0.03f,
        1.0f + std::max(-temp, 0.0f) * 0.14f
    };

    // EMA smooth World Space outputs
    mOutput.key_light_world  = lerp4(mOutput.key_light_world,  {key_dir.x,  key_dir.y,  key_dir.z,  key_w  * mConfig.light_intensity}, ema);
    mOutput.fill_light_world = lerp4(mOutput.fill_light_world, {fill_dir.x, fill_dir.y, fill_dir.z, fill_w * mConfig.light_intensity}, ema);
    mOutput.rim_light_world  = lerp4(mOutput.rim_light_world,  {rim_dir.x,  rim_dir.y,  rim_dir.z,  rim_w  * mConfig.rim_intensity},   ema);
    mOutput.light_tint       = lerp4(mOutput.light_tint,       {tint.x,     tint.y,     tint.z,     mSmoothedMaster},                  ema);

    // Transform smoothed World Space directions to View Space for deferred/avatarF.glsl
    InRealmVec3 key_v  = transformDirToViewSpace({mOutput.key_light_world.x,  mOutput.key_light_world.y,  mOutput.key_light_world.z},  modelview_col_major);
    InRealmVec3 fill_v = transformDirToViewSpace({mOutput.fill_light_world.x, mOutput.fill_light_world.y, mOutput.fill_light_world.z}, modelview_col_major);
    InRealmVec3 rim_v  = transformDirToViewSpace({mOutput.rim_light_world.x,  mOutput.rim_light_world.y,  mOutput.rim_light_world.z},  modelview_col_major);

    mOutput.key_light_view  = {key_v.x,  key_v.y,  key_v.z,  mOutput.key_light_world.w};
    mOutput.fill_light_view = {fill_v.x, fill_v.y, fill_v.z, mOutput.fill_light_world.w};
    mOutput.rim_light_view  = {rim_v.x,  rim_v.y,  rim_v.z,  mOutput.rim_light_world.w};
}
