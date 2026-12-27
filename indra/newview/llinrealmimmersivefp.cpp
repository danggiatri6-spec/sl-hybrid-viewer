#include "llviewerprecompiledheaders.h"
#include "llinrealmimmersivefp.h"

#include "llagent.h"
#include "llagentcamera.h"
#include "llframetimer.h"
#include "llviewercontrol.h"
#include "llviewercamera.h"
#include "llvoavatar.h"
#include "llvoavatarself.h"
#include "pipeline.h"

#include <cmath>

using namespace hybridworld::inrealm;

namespace
{
bool isSpecialRenderPass()
{
    return LLPipeline::sShadowRender ||
           LLPipeline::sReflectionRender ||
           LLPipeline::sImpostorRender ||
           gPipeline.mHeroProbeManager.isMirrorPass();
}

ImmersiveFPSettings readImmersiveFPSettings()
{
    ImmersiveFPSettings settings;
    settings.enabled = gSavedSettings.getBOOL("InRealmImmersiveFP");
    settings.motion_strength = (float)gSavedSettings.getS32("InRealmImmersiveMotionStrength") / 100.f;
    settings.motion_strength = std::max(0.f, std::min(1.f, settings.motion_strength));
    settings.head_forward_m = (float)gSavedSettings.getS32("InRealmImmersiveHeadOffsetCm") / 100.f;
    settings.head_forward_m = std::max(0.f, std::min(0.10f, settings.head_forward_m));
    settings.dynamic_fov = gSavedSettings.getBOOL("InRealmImmersiveDynamicFov");
    settings.footsteps = gSavedSettings.getBOOL("InRealmImmersiveFootsteps");
    settings.collapse_mesh_head = gSavedSettings.getBOOL("InRealmImmersiveCollapseMeshHead");
    return settings;
}
} // namespace

LLInRealmImmersiveFP& LLInRealmImmersiveFP::instance()
{
    static LLInRealmImmersiveFP sInstance;
    return sInstance;
}

bool LLInRealmImmersiveFP::isEnabled() const
{
    return gSavedSettings.getBOOL("InRealmImmersiveFP");
}

bool LLInRealmImmersiveFP::isActiveMouselook() const
{
    if (!isEnabled())
    {
        return false;
    }
    if (!isAgentAvatarValid())
    {
        return false;
    }
    if (!gAgentCamera.cameraMouselook() || gAgentCamera.getCameraAnimating())
    {
        return false;
    }
    return true;
}

bool LLInRealmImmersiveFP::isMainPassActive() const
{
    return isActiveMouselook() && !isSpecialRenderPass();
}

bool LLInRealmImmersiveFP::shouldUseCoreFootsteps() const
{
    return isActiveMouselook() && gSavedSettings.getBOOL("InRealmImmersiveFootsteps");
}

bool LLInRealmImmersiveFP::shouldCollapseHeadBoneInMainPass() const
{
    return isMainPassActive() && gSavedSettings.getBOOL("InRealmImmersiveCollapseMeshHead");
}

void LLInRealmImmersiveFP::reset()
{
    if (mFovKickApplied)
    {
        LLViewerCamera::getInstance()->setViewNoBroadcast(mLastBaseFov);
        mFovKickApplied = false;
    }
    mCore.reset();
}

void LLInRealmImmersiveFP::onSettingsChanged()
{
    // Restore neutral camera state immediately when the master switch or
    // any tuning control changes. The next updateCamera() re-reads settings.
    reset();
    if (isAgentAvatarValid())
    {
        gAgentAvatarp->updateAttachmentVisibility(gAgentCamera.getCameraMode());
    }
}

void LLInRealmImmersiveFP::applyCameraFov(float base_fov_rad)
{
    LLViewerCamera* camera = LLViewerCamera::getInstance();

    // If the previous frame ended with a dynamic FOV kick, the camera's
    // internal mView currently holds base + kick. Restore the previous base
    // silently first, then use the normal setView() path so AgentFOV is only
    // broadcast when the *base* FOV actually changes (zoom/default changed).
    if (mFovKickApplied)
    {
        camera->setViewNoBroadcast(mLastBaseFov);
        mFovKickApplied = false;
    }

    camera->setView(base_fov_rad);
    mLastBaseFov = base_fov_rad;
}

void LLInRealmImmersiveFP::applyCameraMotion(float dt, float base_fov_rad)
{
    LLViewerCamera* camera = LLViewerCamera::getInstance();
    ImmersiveFPSettings settings = readImmersiveFPSettings();

    ImmersiveFPInput input;
    input.dt = dt;
    input.time_seconds = (float)LLFrameTimer::getElapsedSeconds();
    input.active = isActiveMouselook();
    input.flying = gAgent.getFlying();
    input.sitting = isAgentAvatarValid() && gAgentAvatarp->isSitting();
    input.on_ground = !input.flying && isAgentAvatarValid() && !gAgentAvatarp->mInAir;

    const LLVector3 velocity = gAgent.getVelocity();
    input.velocity_agent.x = velocity.mV[VX];
    input.velocity_agent.y = velocity.mV[VY];
    input.velocity_agent.z = velocity.mV[VZ];

    const LLVector3 at = camera->getAtAxis();
    const LLVector3 up = camera->getUpAxis();
    input.forward.x = at.mV[VX];
    input.forward.y = at.mV[VY];
    input.forward.z = at.mV[VZ];
    input.up.x = up.mV[VX];
    input.up.y = up.mV[VY];
    input.up.z = up.mV[VZ];
    input.base_fov_rad = base_fov_rad;

    const ImmersiveFPOutput out = mCore.update(input, settings);
    if (!out.active)
    {
        if (mFovKickApplied)
        {
            camera->setViewNoBroadcast(mLastBaseFov);
            mFovKickApplied = false;
        }
        return;
    }

    // 1. Procedural position offset (head nudge + breathing + walk bob).
    LLVector3 origin = camera->getOrigin();
    origin.mV[VX] += out.position_offset.x;
    origin.mV[VY] += out.position_offset.y;
    origin.mV[VZ] += out.position_offset.z;
    camera->setOrigin(origin);

    // 2. Strafe roll around the look axis. The camera frame uses
    //    (at, left, up) = (mXAxis, mYAxis, mZAxis); rotate both lateral axes.
    if (std::fabs(out.roll_rad) > 1e-6f)
    {
        LLQuaternion roll_quat(out.roll_rad, at);
        LLVector3 left = camera->getLeftAxis() * roll_quat;
        LLVector3 rolled_up = camera->getUpAxis() * roll_quat;
        if (left.normalize() && rolled_up.normalize())
        {
            camera->mYAxis = left;
            camera->mZAxis = rolled_up;
        }
    }

    // 3. Dynamic FOV without AgentFOV spam; restored silently next frame.
    if (out.fov_kick_rad > 1e-5f)
    {
        camera->setViewNoBroadcast(out.fov_rad);
        mFovKickApplied = true;
    }
    else if (mFovKickApplied)
    {
        camera->setViewNoBroadcast(mLastBaseFov);
        mFovKickApplied = false;
    }

    // 4. Local footstep driven by the procedural walk phase.
    if (out.footstep && isAgentAvatarValid())
    {
        gAgentAvatarp->triggerInRealmFootstep(out.footstep_left);
    }
}