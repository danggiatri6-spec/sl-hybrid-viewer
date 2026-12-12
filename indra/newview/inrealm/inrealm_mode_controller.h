/**
 * @file inrealm_mode_controller.h
 * @brief Minimal reversible InRealm presentation-mode state machine
 *
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer integration for the Second Life Viewer.
 * Copyright (C) 2026, InRealm contributors.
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
/**
 * @file inrealm_mode_controller.h
 * @brief Minimal reversible InRealm presentation-mode state machine.
 *
 * This controller owns no Agent, Avatar, Camera, Input, locomotion, physics,
 * scene graph, renderer, or network-session state.
 */
#pragma once

#include <cstdint>

namespace inrealm
{
enum class ModeState : std::uint8_t
{
    SL = 0,
    ENTERING_INREALM,
    INREALM,
    EXITING_INREALM,
    FAILED
};

class ModeController
{
public:
    ModeState state() const noexcept { return m_state; }
    bool isInRealm() const noexcept { return m_state == ModeState::INREALM; }

    bool beginEnter() noexcept;
    bool completeEnter() noexcept;
    bool beginExit() noexcept;
    bool completeExit() noexcept;
    void fail() noexcept;
    bool resetFailure() noexcept;

private:
    ModeState m_state = ModeState::SL;
};
} // namespace inrealm
