/**
 * @file
 * @brief InRealm HybridWorld source code
 *
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm HybridWorld Source Code
 * Copyright (C) 2026 InRealm contributors.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation;
 * version 2.1 of the License only.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 * $/LicenseInfo$
 */

#include "hybridworld_input_router.h"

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

InputRouteResult HybridWorldInputRouter::handleMovementKey(KEY key, bool is_down)
{
    if (!mHybridActive)
    {
        return InputRouteResult::PassToSL;
    }

    // UI gets the first chance to process the key in LLViewerInput::handleKey().
    // If it was not consumed there, still keep movement keys out of SL's
    // native bindings while a text field or another UI control has focus.
    // Do not update locomotion state while UI focus is active.
    if (mUIFocusActive)
    {
        switch (key)
        {
            case 'W': case 'w': case KEY_UP:
            case 'S': case 's': case KEY_DOWN:
            case 'A': case 'a':
            case 'D': case 'd':
            case KEY_LEFT: case KEY_RIGHT:
            case 'E': case 'e': case KEY_PAGE_UP:
            case 'C': case 'c':
            case 'F': case 'f':
            case ' ':
            case KEY_SHIFT:
                clearAllKeys();
                // Consume movement keys while a text/UI control owns focus:
                // they must never fall through to SL Agent movement bindings.
                return InputRouteResult::HandledByHybridWorld;
            default:
                return InputRouteResult::PassToSL;
        }
    }

    switch (key)
    {
        case 'W': case 'w': case KEY_UP:
            mInput.forward = is_down; return InputRouteResult::HandledByHybridWorld;
        case 'S': case 's': case KEY_DOWN:
            mInput.backward = is_down; return InputRouteResult::HandledByHybridWorld;
        // A/D strafe; arrow keys turn. Separating these controls allows
        // lateral movement without changing the character's heading.
        case 'A': case 'a':
            mInput.strafe_left = is_down; return InputRouteResult::HandledByHybridWorld;
        case 'D': case 'd':
            mInput.strafe_right = is_down; return InputRouteResult::HandledByHybridWorld;
        case KEY_LEFT:
            mInput.turn_left = is_down; return InputRouteResult::HandledByHybridWorld;
        case KEY_RIGHT:
            mInput.turn_right = is_down; return InputRouteResult::HandledByHybridWorld;
        case 'E': case 'e': case KEY_PAGE_UP:
            mInput.vertical_up = is_down; return InputRouteResult::HandledByHybridWorld;
        case 'C': case 'c':
            mInput.vertical_down = is_down; return InputRouteResult::HandledByHybridWorld;
        case 'F': case 'f':
            mInput.toggle_fly = is_down; return InputRouteResult::HandledByHybridWorld;
        case ' ':
            mInput.jump = is_down; return InputRouteResult::HandledByHybridWorld;
        case KEY_SHIFT: // Shift
            mInput.run = is_down;
            return InputRouteResult::HandledByHybridWorld;
        default:
            return InputRouteResult::PassToSL;
    }
}

} // namespace hybridworld
