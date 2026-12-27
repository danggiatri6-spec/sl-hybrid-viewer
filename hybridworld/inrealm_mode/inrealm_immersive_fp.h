#ifndef INREALM_IMMERSIVE_FP_H
#define INREALM_IMMERSIVE_FP_H

// InRealm immersive first-person camera core.
//
// Pure C++ (no LL/viewer dependencies) so the procedural motion, dynamic FOV
// and footstep timing can be unit tested independently from the Firestorm/
// sl-hybrid-viewer rendering pipeline.
//
// The module is disabled by default. When disabled (or when the input is not
// active), every exported value returns to the native neutral state with no
// residual phase/roll/FOV offset.

namespace hybridworld
{
namespace inrealm
{

struct ImmersiveFPVec3
{
    float x = 0.f;
    float y = 0.f;
    float z = 0.f;

    ImmersiveFPVec3() = default;
    ImmersiveFPVec3(float x_, float y_, float z_) : x(x_), y(y_), z(z_) {}
};

struct ImmersiveFPSettings
{
    // Persisted "InRealmImmersiveFP" master switch. Off => zero residual state.
    bool enabled = false;

    // 0..1; UI slider is 0..100 (%). Default 50%.
    float motion_strength = 0.5f;

    // 0..0.10 m; UI slider is 0..10 (cm). Default 5 cm.
    float head_forward_m = 0.05f;

    // Dynamic vertical FOV kick: ~65 deg -> ~70 deg at running speed.
    bool dynamic_fov = true;
    float fov_kick_rad = 0.09f;

    // Local (client-side) footsteps driven by the procedural walk phase.
    bool footsteps = true;

    // Collapse the avatar's head joint in the main pass for combined mesh
    // bodies (Ruth/Roth, AK) whose head cannot be culled as an attachment.
    bool collapse_mesh_head = true;
};

struct ImmersiveFPInput
{
    float dt = 0.f;
    float time_seconds = 0.f;

    // True only when the module is enabled and the viewer is in Mouselook
    // (and the agent avatar is valid).
    bool active = false;
    bool on_ground = true;
    bool flying = false;
    bool sitting = false;

    // Agent-space velocity in m/s (SL agent space uses Z up).
    ImmersiveFPVec3 velocity_agent;

    // Camera basis in the same space as velocity_agent.
    ImmersiveFPVec3 forward;
    ImmersiveFPVec3 up;

    // Base vertical FOV already computed by the viewer (zoom/default).
    float base_fov_rad = 1.13f;
};

struct ImmersiveFPOutput
{
    bool active = false;

    // Offset to add to the camera origin (agent space).
    ImmersiveFPVec3 position_offset;

    // Roll around the view/forward axis, radians.
    float roll_rad = 0.f;

    // Effective vertical FOV (base + kick). Always equals base when inactive.
    float fov_rad = 1.13f;
    float fov_kick_rad = 0.f;

    float walk_phase = 0.f;

    // True on the exact update where a local footstep should fire.
    bool footstep = false;
    bool footstep_left = false;

    // Viewer may temporarily scale the self avatar head joint in the main
    // render pass for combined mesh bodies.
    bool collapse_head_bone = false;
};

class InRealmImmersiveFP
{
public:
    ImmersiveFPOutput update(const ImmersiveFPInput& input,
                             const ImmersiveFPSettings& settings);

    // Immediately clears phase, roll, FOV offset and footstep state.
    void reset();

    float walkPhase() const { return mWalkPhase; }
    float currentRoll() const { return mCurrentRoll; }
    float currentFovOffset() const { return mCurrentFovOffset; }
    bool hadFootstep() const { return mLastFootstep; }

private:
    float mWalkPhase = 0.f;
    float mCurrentRoll = 0.f;
    float mCurrentFovOffset = 0.f;
    bool mLastFootstep = false;
    bool mLastFootstepLeft = false;
    unsigned int mFootstepIndex = 0;
};

// Standard Second Life attachment point IDs located on the head/neck region
// (character/avatar_lad.xml). Skull=2, Mouth=11, Chin=12, L/R Ear=13/14,
// L/R Eyeball=15/16, Nose=17, Neck=39, Jaw=47, alt ears/eyes=48..51, Tongue=52.
// HUD attachments (>= 31..38, etc.) and chest/shoulders/hands/pelvis are NOT
// included: torso and arms stay visible in immersive first person.
bool isHeadAttachmentPoint(int attachment_point_id);

} // namespace inrealm
} // namespace hybridworld

#endif // INREALM_IMMERSIVE_FP_H