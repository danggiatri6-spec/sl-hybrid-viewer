/**
 * @file inrealm_mode_controller_test.cpp
 * @brief TUT coverage for the InRealm mode state machine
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
 * @file inrealm_mode_controller_test.cpp
 * @brief TUT coverage for the minimal InRealm mode state machine.
 */
#include "linden_common.h"
#include "../test/lltut.h"
#include "../inrealm/inrealm_mode_controller.h"

namespace tut
{
struct inrealm_mode_controller_data {};
typedef test_group<inrealm_mode_controller_data> inrealm_mode_controller_test_group;
typedef inrealm_mode_controller_test_group::object inrealm_mode_controller_object;
tut::inrealm_mode_controller_test_group inrealm_mode_controller_test("InRealmModeController");

template<> template<>
void inrealm_mode_controller_object::test<1>()
{
    inrealm::ModeController mode;
    ensure("starts in SL mode", mode.state() == inrealm::ModeState::SL);
    ensure("SL mode is not InRealm", !mode.isInRealm());
}

template<> template<>
void inrealm_mode_controller_object::test<2>()
{
    inrealm::ModeController mode;
    ensure("begin enter succeeds", mode.beginEnter());
    ensure("entering is not yet active", !mode.isInRealm());
    ensure("complete enter succeeds", mode.completeEnter());
    ensure("active state is InRealm", mode.isInRealm());
}

template<> template<>
void inrealm_mode_controller_object::test<3>()
{
    inrealm::ModeController mode;
    ensure("cannot complete enter before begin", !mode.completeEnter());
    ensure("cannot exit while in SL", !mode.beginExit());
    ensure("cannot complete exit while in SL", !mode.completeExit());
}

template<> template<>
void inrealm_mode_controller_object::test<4>()
{
    inrealm::ModeController mode;
    ensure("enter begins", mode.beginEnter());
    ensure("enter completes", mode.completeEnter());
    ensure("exit begins", mode.beginExit());
    ensure("exiting is not active", !mode.isInRealm());
    ensure("exit completes", mode.completeExit());
    ensure("returns to SL", mode.state() == inrealm::ModeState::SL);
}

template<> template<>
void inrealm_mode_controller_object::test<5>()
{
    inrealm::ModeController mode;
    ensure("enter begins", mode.beginEnter());
    mode.fail();
    ensure("failure is explicit", mode.state() == inrealm::ModeState::FAILED);
    ensure("failure is not active", !mode.isInRealm());
    ensure("failure can reset", mode.resetFailure());
    ensure("reset restores SL", mode.state() == inrealm::ModeState::SL);
}
}
