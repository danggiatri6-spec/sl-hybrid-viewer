#include "hybridworld_input_router.h"
#include "llkeyboard.h"

namespace hybridworld
{

void HybridWorldInputRouter::setHybridModeActive(bool active)
{
    if (mHybridActive != active)
    {
        mHybridActive = active;
        clearAllKeys();
    }
}

void HybridWorldInputRouter::setUIFocusActive(bool has_ui_focus)
{
    mUIFocusActive = has_ui_focus;
    if (mUIFocusActive)
    {
        clearAllKeys();
    }
}

void HybridWorldInputRouter::onWindowFocusLost()
{
    clearAllKeys();
}

void HybridWorldInputRouter::clearAllKeys()
{
    mInput = MovementInputState{};
}

InputRouteResult HybridWorldInputRouter::handleMovementKey(S32 key, bool is_down)
{
    if (!mHybridActive || mUIFocusActive)
    {
        return InputRouteResult::PassToSL;
    }

    switch (key)
    {
        case 'W': case 'w': case KEY_UP:
            mInput.forward = is_down; return InputRouteResult::HandledByHybridWorld;
        case 'S': case 's': case KEY_DOWN:
            mInput.backward = is_down; return InputRouteResult::HandledByHybridWorld;
        case 'A': case 'a': case KEY_LEFT:
            mInput.left = is_down; return InputRouteResult::HandledByHybridWorld;
        case 'D': case 'd': case KEY_RIGHT:
            mInput.right = is_down; return InputRouteResult::HandledByHybridWorld;
        case 'E': case 'e': case KEY_PAGE_UP: case ' ':
            mInput.jump = is_down; return InputRouteResult::HandledByHybridWorld;
        case KEY_SHIFT: // Shift
            mInput.run = is_down;
            return InputRouteResult::HandledByHybridWorld;
        default:
            return InputRouteResult::PassToSL;
    }
}

} // namespace hybridworld
