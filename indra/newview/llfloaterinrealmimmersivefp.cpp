#include "llviewerprecompiledheaders.h"
#include "llfloaterinrealmimmersivefp.h"

#include "llviewercontrol.h"

LLFloaterInRealmImmersiveFP::LLFloaterInRealmImmersiveFP(const LLSD& key)
    : LLFloater(key)
{
}

bool LLFloaterInRealmImmersiveFP::postBuild()
{
    childSetAction("reset_btn", boost::bind(&LLFloaterInRealmImmersiveFP::onClickReset, this));
    return true;
}

void LLFloaterInRealmImmersiveFP::onClickReset()
{
    gSavedSettings.setBOOL("InRealmImmersiveFP", true);
    gSavedSettings.setS32("InRealmImmersiveMotionStrength", 50);
    gSavedSettings.setS32("InRealmImmersiveHeadOffsetCm", 5);
    gSavedSettings.setBOOL("InRealmImmersiveDynamicFov", true);
    gSavedSettings.setBOOL("InRealmImmersiveFootsteps", true);
    gSavedSettings.setBOOL("InRealmImmersiveCollapseMeshHead", true);

    childSetValue("enable_check", true);
    childSetValue("motion_slider", 50);
    childSetValue("head_offset_slider", 5);
    childSetValue("dynamic_fov_check", true);
    childSetValue("footsteps_check", true);
    childSetValue("collapse_head_check", true);
}