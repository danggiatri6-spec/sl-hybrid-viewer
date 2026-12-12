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
