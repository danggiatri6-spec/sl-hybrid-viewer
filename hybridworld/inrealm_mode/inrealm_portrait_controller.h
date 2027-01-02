#pragma once

#include <string>

struct InRealmVec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;

    InRealmVec3 operator+(const InRealmVec3& o) const { return {x + o.x, y + o.y, z + o.z}; }
    InRealmVec3 operator-(const InRealmVec3& o) const { return {x - o.x, y - o.y, z - o.z}; }
    InRealmVec3 operator*(float s) const { return {x * s, y * s, z * s}; }
};

struct InRealmVec4 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float w = 0.0f;
};

enum class InRealmLensMode : int {
    Default = 0, // 60.0 deg (1.0472 rad)
    MM50    = 1, // 27.0 deg (0.4712 rad)
    MM85    = 2, // 16.1 deg (0.2810 rad)
    MM135   = 3  // 10.2 deg (0.1780 rad)
};

enum class InRealmFaceLightMode : int {
    Off     = 0,
    Natural = 1,
    Studio  = 2,
    Cinema  = 3
};

struct InRealmPortraitConfig {
    InRealmLensMode lens_mode = InRealmLensMode::Default;
    bool auto_closeup_lens = false;

    InRealmFaceLightMode light_mode = InRealmFaceLightMode::Off;
    float light_intensity = 0.65f; // 0.0 .. 1.0
    float color_temp      = 0.0f;  // -1.0 (cool) .. +1.0 (warm)
    float rim_intensity   = 0.55f; // 0.0 .. 1.0

    // Empty string means track self (gAgentAvatarp)
    std::string target_avatar_uuid;
};

struct InRealmPortraitOutput {
    // Camera / Optics
    bool  override_fov = false;
    float current_vfov_rad = 1.0472f;
    float dolly_distance_scale = 1.0f;

    // World Space lights (xyz: dir, w: intensity)
    InRealmVec4 key_light_world;
    InRealmVec4 fill_light_world;
    InRealmVec4 rim_light_world;

    // View Space lights (xyz: dir in OpenGL camera space, w: intensity)
    // Directly consumed by deferred/avatarF.glsl where vary_normal is in View Space
    InRealmVec4 key_light_view;
    InRealmVec4 fill_light_view;
    InRealmVec4 rim_light_view;

    // rgb: color temp tint, a: smoothed master enable (0..1)
    InRealmVec4 light_tint;
};

class InRealmPortraitController {
public:
    InRealmPortraitController() = default;

    InRealmPortraitConfig& config() { return mConfig; }
    const InRealmPortraitConfig& config() const { return mConfig; }
    const InRealmPortraitOutput& output() const { return mOutput; }

    void setTargetAvatarUUID(const std::string& uuid) { mConfig.target_avatar_uuid = uuid; }
    void resetTargetToSelf() { mConfig.target_avatar_uuid.clear(); }

    // modelview_col_major: 16 floats from LLViewerCamera::getModelview() (column-major OpenGL matrix)
    void update(float dt,
                const InRealmVec3& head_pos,
                const InRealmVec3& face_fwd,
                const InRealmVec3& face_left,
                const InRealmVec3& face_up,
                const InRealmVec3& cam_pos,
                const InRealmVec3& sun_dir,
                const float* modelview_col_major,
                float base_vfov_rad,
                bool is_mouselook);

private:
    static float modeToVfov(InRealmLensMode mode);
    static float dot(const InRealmVec3& a, const InRealmVec3& b);
    static float length(const InRealmVec3& v);
    static InRealmVec3 normalize(const InRealmVec3& v);
    static InRealmVec4 lerp4(const InRealmVec4& a, const InRealmVec4& b, float t);
    static InRealmVec3 transformDirToViewSpace(const InRealmVec3& world_dir, const float* mv);

    InRealmPortraitConfig mConfig;
    InRealmPortraitOutput mOutput;

    float mSmoothedVfov   = 1.0472f;
    float mSmoothedMaster = 0.0f;
};
