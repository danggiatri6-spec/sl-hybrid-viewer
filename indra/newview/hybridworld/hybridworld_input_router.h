#pragma once

#include "llkeyboard.h"

namespace hybridworld
{

struct MovementInputState
{
    bool forward = false;
    bool backward = false;
    bool strafe_left = false;
    bool strafe_right = false;
    bool turn_left = false;
    bool turn_right = false;
    bool jump = false;
    bool run = false;
    bool vertical_up = false;
    bool vertical_down = false;
    bool toggle_fly = false;
};

enum class InputRouteResult
{
    PassToSL = 0,
    HandledByHybridWorld
};

class HybridWorldInputRouter
{
public:
    void setHybridModeActive(bool active);
    void setUIFocusActive(bool has_ui_focus);
    void onWindowFocusLost();
    void clearAllKeys();

    InputRouteResult handleMovementKey(KEY key, bool is_down);
    const MovementInputState& getMovementInput() const { return mInput; }
    bool isHybridModeActive() const { return mHybridActive; }
    bool isUIFocusActive() const { return mUIFocusActive; }

private:
    bool mHybridActive = false;
    bool mUIFocusActive = false;
    MovementInputState mInput;
};

} // namespace hybridworld
