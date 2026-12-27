#ifndef LL_LLINREALMIMMERSIVEFP_H
#define LL_LLINREALMIMMERSIVEFP_H

#include "inrealm_immersive_fp.h"

// Viewer-side bridge for the pure InRealmImmersiveFP core.
// Keeps the camera/render-pipeline glue in one place so the master switch
// (InRealmImmersiveFP) can restore native Mouselook with no residual state.
class LLInRealmImmersiveFP
{
public:
    static LLInRealmImmersiveFP& instance();

    bool isEnabled() const;
    bool isActiveMouselook() const;
    bool isMainPassActive() const;
    bool shouldUseCoreFootsteps() const;
    bool shouldCollapseHeadBoneInMainPass() const;

    // Called from LLAgentCamera::updateCamera() where the viewer used to call
    // LLViewerCamera::setView(base_fov). Handles silently restoring the
    // internal FOV after a dynamic kick so AgentFOV is not broadcast every frame.
    void applyCameraFov(float base_fov_rad);

    // Called at the end of LLAgentCamera::updateCamera(), after the regular
    // camera axes/roll have been committed. Adds procedural motion, dynamic
    // FOV kick and local footstep triggers when active.
    void applyCameraMotion(float dt, float base_fov_rad);

    // Master switch / tuning changed: clears phase/roll/FOV and refreshes
    // avatar attachment visibility immediately.
    void onSettingsChanged();
    void reset();

private:
    LLInRealmImmersiveFP() = default;

    hybridworld::inrealm::InRealmImmersiveFP mCore;
    float mLastBaseFov = 1.13f;
    bool mFovKickApplied = false;
};

#endif // LL_LLINREALMIMMERSIVEFP_H