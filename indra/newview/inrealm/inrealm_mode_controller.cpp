/**
 * @file inrealm_mode_controller.cpp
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
 * @file inrealm_mode_controller.cpp
 * @brief Minimal reversible InRealm presentation-mode state machine.
 */
#include "inrealm_mode_controller.h"

namespace inrealm
{
bool ModeController::beginEnter() noexcept
{
    if (m_state != ModeState::SL)
        return false;
    m_state = ModeState::ENTERING_INREALM;
    return true;
}

bool ModeController::completeEnter() noexcept
{
    if (m_state != ModeState::ENTERING_INREALM)
        return false;
    m_state = ModeState::INREALM;
    return true;
}

bool ModeController::beginExit() noexcept
{
    if (m_state != ModeState::INREALM && m_state != ModeState::FAILED)
        return false;
    m_state = ModeState::EXITING_INREALM;
    return true;
}

bool ModeController::completeExit() noexcept
{
    if (m_state != ModeState::EXITING_INREALM)
        return false;
    m_state = ModeState::SL;
    return true;
}

void ModeController::fail() noexcept
{
    if (m_state != ModeState::SL)
        m_state = ModeState::FAILED;
}

bool ModeController::resetFailure() noexcept
{
    if (m_state != ModeState::FAILED)
        return false;
    m_state = ModeState::SL;
    return true;
}
} // namespace inrealm
