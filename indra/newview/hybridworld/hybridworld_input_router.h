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
