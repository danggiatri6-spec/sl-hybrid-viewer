#include "../inrealm/inrealm_mode_controller.h"

#include <cassert>

int main()
{
    inrealm::ModeController mode;
    assert(mode.state() == inrealm::ModeState::SL);
    assert(!mode.isInRealm());

    mode.enterInRealm();
    assert(mode.state() == inrealm::ModeState::InRealm);
    assert(mode.isInRealm());

    mode.returnToSL();
    assert(mode.state() == inrealm::ModeState::SL);
    assert(!mode.isInRealm());

    mode.setMode(inrealm::ModeState::InRealm);
    assert(mode.isInRealm());
    mode.setMode(inrealm::ModeState::SL);
    assert(!mode.isInRealm());
    return 0;
}
