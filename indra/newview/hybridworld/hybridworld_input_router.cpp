#include "hybridworld_input_router.h"
#include "llkeyboard.h"
#include <cctype>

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

    char normalized = static_cast<char>(std::toupper(static_cast<unsigned char>(key_upper)));
    switch (normalized)
    {
        case 'W': mInput.forward = is_down; return InputRouteResult::HandledByHybridWorld;
        case 'S': mInput.backward = is_down; return InputRouteResult::HandledByHybridWorld;
        case 'A': mInput.left = is_down; return InputRouteResult::HandledByHybridWorld;
        case 'D': mInput.right = is_down; return InputRouteResult::HandledByHybridWorld;
        case ' ': mInput.jump = is_down; return InputRouteResult::HandledByHybridWorld;
        case '\x10': // Shift
            mInput.run = is_down;
            return InputRouteResult::HandledByHybridWorld;
        default:
            return InputRouteResult::PassToSL;
    }
}

} // namespace hybridworld
