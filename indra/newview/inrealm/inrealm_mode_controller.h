#pragma once

#include <cstdint>

namespace inrealm
{

// Presentation/data mode only. This state deliberately owns no Avatar,
// camera, input, locomotion, physics, scene graph, or runtime-session state.
enum class ModeState : std::uint8_t
{
    SL = 0,
    InRealm
};

class ModeController
{
public:
    ModeState state() const noexcept { return m_state; }
    bool isInRealm() const noexcept { return m_state == ModeState::InRealm; }

    // Reversible mode switch. The caller remains responsible for applying or
    // restoring Terrain/Water presentation through native Viewer adapters.
    void enterInRealm() noexcept { m_state = ModeState::InRealm; }
    void returnToSL() noexcept { m_state = ModeState::SL; }
    void setMode(ModeState state) noexcept { m_state = state; }

private:
    ModeState m_state = ModeState::SL;
};

} // namespace inrealm
