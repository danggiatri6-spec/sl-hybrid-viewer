#ifndef LL_LLFLOATERINREALMIMMERSIVEFP_H
#define LL_LLFLOATERINREALMIMMERSIVEFP_H

#include "llfloater.h"

// Side panel for InRealm immersive first person:
// master switch, anti-motion-sickness sliders and local effect toggles.
class LLFloaterInRealmImmersiveFP : public LLFloater
{
public:
    LLFloaterInRealmImmersiveFP(const LLSD& key);
    bool postBuild() override;

private:
    void onClickReset();

    // Optional persistent dock/right-side placement is handled by the XUI
    // positioning="specified" attributes; the floater remains draggable.
};

#endif // LL_LLFLOATERINREALMIMMERSIVEFP_H