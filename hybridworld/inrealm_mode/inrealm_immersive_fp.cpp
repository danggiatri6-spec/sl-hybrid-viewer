#include "inrealm_immersive_fp.h"

#include <algorithm>
#include <cmath>

namespace hybridworld
{
namespace inrealm
{
namespace
{
constexpr float kPi = 3.14159265358979323846f;
constexpr float kPaceSpeed = 3.2f;          // SL standard walk speed (m/s)
constexpr float kWalkEpsilon = 0.2f;
constexpr float kVerticalBob = 0.022f;
constexpr float kHorizontalBob = 0.014f;
constexpr float kBreathAmplitude = 0.005f;
constexpr float kBreathRate = 1.6f;
constexpr float kStrafeRollScale = 0.008f;
constexpr float kMaxStrafeRoll = 0.026f;    // ~1.5 degrees
constexpr float kRollSmoothRate = 8.0f;
constexpr float kFovSmoothRate = 6.0f;
constexpr float kFovKickStartSpeed = 0.2f;
constexpr float kFovKickFullSpeed = 4.2f;
constexpr float kMaxDt = 0.1f;              // clamp long hitches / pause/resume
constexpr float kMaxHeadForward = 0.10f;
constexpr float kTroughOffset = kPi * 0.75f;

float clampf(float v, float lo, float hi)
{
    return std::max(lo, std::min(hi, v));
}

float lerpf(float a, float b, float t)
{
    return a + (b - a) * t;
}

ImmersiveFPVec3 add(const ImmersiveFPVec3& a, const ImmersiveFPVec3& b)
{
    return ImmersiveFPVec3(a.x + b.x, a.y + b.y, a.z + b.z);
}

ImmersiveFPVec3 scale(const ImmersiveFPVec3& a, float s)
{
    return ImmersiveFPVec3(a.x * s, a.y * s, a.z * s);
}

float dot(const ImmersiveFPVec3& a, const ImmersiveFPVec3& b)
{
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

ImmersiveFPVec3 cross(const ImmersiveFPVec3& a, const ImmersiveFPVec3& b)
{
    return ImmersiveFPVec3(a.y * b.z - a.z * b.y,
                           a.z * b.x - a.x * b.z,
                           a.x * b.y - a.y * b.x);
}

float length(const ImmersiveFPVec3& a)
{
    return std::sqrt(dot(a, a));
}

bool normalize(ImmersiveFPVec3& a)
{
    const float len = length(a);
    if (!(len > 1e-6f) || !std::isfinite(len))
    {
        return false;
    }
    const float inv = 1.f / len;
    a.x *= inv;
    a.y *= inv;
    a.z *= inv;
    return true;
}
} // namespace

void InRealmImmersiveFP::reset()
{
    mWalkPhase = 0.f;
    mCurrentRoll = 0.f;
    mCurrentFovOffset = 0.f;
    mLastFootstep = false;
    mLastFootstepLeft = false;
    mFootstepIndex = 0;
}

ImmersiveFPOutput InRealmImmersiveFP::update(const ImmersiveFPInput& input,
                                             const ImmersiveFPSettings& settings)
{
    ImmersiveFPOutput out;
    out.fov_rad = input.base_fov_rad;

    if (!settings.enabled || !input.active)
    {
        // Master switch off or not in Mouselook: restore native state exactly,
        // leaving no residual bob/roll/FOV kick.
        reset();
        return out;
    }

    ImmersiveFPVec3 forward = input.forward;
    ImmersiveFPVec3 left = cross(input.up, forward);
    if (!normalize(forward) || !normalize(left))
    {
        reset();
        return out;
    }
    ImmersiveFPVec3 up = cross(forward, left);
    if (!normalize(up))
    {
        reset();
        return out;
    }

    const float dt = clampf(input.dt, 0.f, kMaxDt);
    const float strength = clampf(settings.motion_strength, 0.f, 1.f);
    const float head_forward = clampf(settings.head_forward_m, 0.f, kMaxHeadForward);

    const float horiz_speed = std::sqrt(input.velocity_agent.x * input.velocity_agent.x +
                                        input.velocity_agent.y * input.velocity_agent.y);
    const bool grounded_walking = input.on_ground && !input.flying && !input.sitting;

    // 1. Walk phase + local footstep trigger (sin(phase * 2) troughs).
    bool footstep = false;
    bool footstep_left = false;
    float bob_vertical = 0.f;
    float bob_horizontal = 0.f;

    if (grounded_walking && horiz_speed > kWalkEpsilon)
    {
        const float speed_factor = clampf(horiz_speed / kPaceSpeed, 0.f, 1.8f);
        const float prev_phase = mWalkPhase;
        mWalkPhase += dt * (6.5f + speed_factor * 3.5f);

        if (settings.footsteps && dt > 0.f)
        {
            const int prev_cross = static_cast<int>(std::floor((prev_phase - kTroughOffset) / kPi));
            const int cur_cross = static_cast<int>(std::floor((mWalkPhase - kTroughOffset) / kPi));
            if (cur_cross > prev_cross)
            {
                footstep = true;
                footstep_left = (mFootstepIndex % 2u) == 0u;
                ++mFootstepIndex;
            }
        }

        bob_vertical = std::sin(mWalkPhase * 2.f) * kVerticalBob * speed_factor * strength;
        bob_horizontal = std::cos(mWalkPhase) * kHorizontalBob * speed_factor * strength;
    }
    else
    {
        mWalkPhase = 0.f;
        mFootstepIndex = 0;
    }

    // 2. Restrained idle breathing along the camera up axis.
    const float breath = std::sin(input.time_seconds * kBreathRate) * kBreathAmplitude * strength;

    // 3. Subtle strafe roll with smoothing.
    const float strafe_speed = dot(input.velocity_agent, left);
    const float target_roll = clampf(strafe_speed * kStrafeRollScale, -kMaxStrafeRoll, kMaxStrafeRoll) * strength;
    const float roll_alpha = clampf(dt * kRollSmoothRate, 0.f, 1.f);
    mCurrentRoll = lerpf(mCurrentRoll, target_roll, roll_alpha);

    // 4. Dynamic FOV kick (grounded movement only; smoothly returns to base).
    float target_fov_kick = 0.f;
    if (settings.dynamic_fov && grounded_walking)
    {
        const float speed_factor = clampf((horiz_speed - kFovKickStartSpeed) /
                                              (kFovKickFullSpeed - kFovKickStartSpeed),
                                          0.f, 1.f);
        target_fov_kick = clampf(settings.fov_kick_rad, 0.f, 0.35f) * speed_factor;
    }
    const float fov_alpha = clampf(dt * kFovSmoothRate, 0.f, 1.f);
    mCurrentFovOffset = clampf(lerpf(mCurrentFovOffset, target_fov_kick, fov_alpha), 0.f, 0.35f);

    // Compose offsets. Forward head nudge is independent from motion strength.
    ImmersiveFPOutput& o = out;
    o.active = true;
    o.position_offset = add(add(scale(forward, head_forward),
                                scale(up, breath + bob_vertical)),
                            scale(left, bob_horizontal));
    o.roll_rad = mCurrentRoll;
    o.fov_rad = clampf(input.base_fov_rad + mCurrentFovOffset, 0.1f, 3.0f);
    o.fov_kick_rad = mCurrentFovOffset;
    o.walk_phase = mWalkPhase;
    o.footstep = footstep;
    o.footstep_left = footstep_left;
    o.collapse_head_bone = settings.collapse_mesh_head;

    mLastFootstep = footstep;
    mLastFootstepLeft = footstep_left;
    return out;
}

bool isHeadAttachmentPoint(int attachment_point_id)
{
    switch (attachment_point_id)
    {
        case 2:   // Skull (ATTACH_HEAD)
        case 11:  // Mouth
        case 12:  // Chin
        case 13:  // Left Ear
        case 14:  // Right Ear
        case 15:  // Left Eyeball
        case 16:  // Right Eyeball
        case 17:  // Nose
        case 39:  // Neck
        case 47:  // Jaw
        case 48:  // Alt Left Ear
        case 49:  // Alt Right Ear
        case 50:  // Alt Left Eye
        case 51:  // Alt Right Eye
        case 52:  // Tongue
            return true;
        default:
            return false;
    }
}

} // namespace inrealm
} // namespace hybridworld