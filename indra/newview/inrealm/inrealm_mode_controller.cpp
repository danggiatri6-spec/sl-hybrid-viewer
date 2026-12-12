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
