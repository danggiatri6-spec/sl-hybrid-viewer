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

#include "../hybridworld_sync_client.h"

#include <cassert>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <thread>

using namespace hybridworld;

static bool waitUntil(auto pred, int timeout_ms = 3000)
{
    auto start = std::chrono::steady_clock::now();
    while (std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count() < timeout_ms)
    {
        if (pred()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    return false;
}

int main(int argc, char** argv)
{
    uint16_t port = (argc > 1) ? static_cast<uint16_t>(std::atoi(argv[1])) : 8765;

    HybridWorldSyncClient clientA;
    HybridWorldSyncClient clientB;

    assert(clientA.connectAsync("127.0.0.1", port));
    assert(clientB.connectAsync("127.0.0.1", port));

    assert(waitUntil([&]() { return clientA.isConnected() && clientB.isConnected(); }));

    SyncStatePacket joinA{1, "join", "otherlife_hub_001", "sess_a", "cpp_user_a", "av_a", 1, 1796569200000ULL, {0.f, 0.f, 0.f}, {0.f, 0.f, 0.f, 1.f}, MotionState::Idle, true};
    SyncStatePacket joinB{1, "join", "otherlife_hub_001", "sess_b", "cpp_user_b", "av_b", 1, 1796569200001ULL, {5.f, 5.f, 0.f}, {0.f, 0.f, 0.f, 1.f}, MotionState::Idle, true};

    clientA.sendState(joinA);
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    clientB.sendState(joinB);

    bool a_saw_b_join = false;
    assert(waitUntil([&]() {
        for (const auto& p : clientA.pollIncoming())
        {
            if (p.otherlife_user_id == "cpp_user_b") a_saw_b_join = true;
        }
        return a_saw_b_join;
    }));

    // Client A moves -> Client B receives
    SyncStatePacket moveA = joinA;
    moveA.type = "state_update";
    moveA.sequence = 2;
    moveA.position = {42.5f, -12.0f, 3.0f};
    moveA.motion_state = MotionState::Run;
    clientA.sendState(moveA);

    bool b_saw_a_move = false;
    assert(waitUntil([&]() {
        for (const auto& p : clientB.pollIncoming())
        {
            if (p.otherlife_user_id == "cpp_user_a" && p.motion_state == MotionState::Run)
            {
                b_saw_a_move = true;
            }
        }
        return b_saw_a_move;
    }));

    // Client B disconnects -> Client A receives peer_remove
    clientB.disconnect();
    bool a_saw_b_remove = false;
    assert(waitUntil([&]() {
        for (const auto& p : clientA.pollIncoming())
        {
            if (p.type == "peer_remove" && p.otherlife_user_id == "cpp_user_b")
            {
                a_saw_b_remove = true;
            }
        }
        return a_saw_b_remove;
    }));

    clientA.disconnect();

    // Verify repeated connect/disconnect thread cleanup & auto-reconnect toggle
    for (int i = 0; i < 5; ++i)
    {
        HybridWorldSyncClient tmp;
        tmp.setAutoReconnect(true, 100);
        assert(tmp.connectAsync("127.0.0.1", port));
        assert(waitUntil([&]() { return tmp.isConnected(); }));
        tmp.disconnect();
        assert(!tmp.isConnected());
    }

    // Verify non-blocking connect cancellation on closed port does not hang
    {
        HybridWorldSyncClient closed_client;
        closed_client.setAutoReconnect(true, 100);
        auto t0 = std::chrono::steady_clock::now();
        closed_client.connectAsync("127.0.0.1", 1);
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        closed_client.disconnect();
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        assert(ms < 1500);
    }

    std::cout << "CPP TWO-CLIENT WEBSOCKET SYNC TEST PASSED" << std::endl;
    return 0;
}
