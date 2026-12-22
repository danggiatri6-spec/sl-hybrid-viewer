/**
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * Second Life Viewer Source Code
 * Copyright (C) 2026, SL Hybrid Viewer contributors.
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
 *
 * $/LicenseInfo$
 */

#pragma once

#include "hybridworld_interfaces.h"
#include "hybridworld_sync_protocol.h"
#include <atomic>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace hybridworld
{

class HybridWorldSyncClient : public ISyncProvider
{
public:
    HybridWorldSyncClient() = default;
    ~HybridWorldSyncClient() override;

    HybridWorldSyncClient(const HybridWorldSyncClient&) = delete;
    HybridWorldSyncClient& operator=(const HybridWorldSyncClient&) = delete;

    void setAutoReconnect(bool enabled, uint32_t backoff_ms = 500);

    // Starts background worker thread and connects to host:port (non-blocking for caller/render thread)
    bool connectAsync(const std::string& host, uint16_t port) override;
    void disconnect() override;

    bool isConnected() const override { return mConnected.load(); }
    uint32_t getReconnectCount() const { return mReconnectCount.load(); }

    // Thread-safe non-blocking enqueue
    void sendState(const SyncStatePacket& pkt) override;

    // Thread-safe non-blocking drain of received peer packets
    std::vector<SyncStatePacket> pollIncoming() override;

    std::string getLastError() const;

private:
    void workerLoop();
    bool runSingleSession();
    void closeSocket();

    std::string mHost;
    uint16_t mPort = 8765;
    std::atomic<bool> mRunning{false};
    std::atomic<bool> mConnected{false};
    std::atomic<bool> mAutoReconnect{false};
    std::atomic<uint32_t> mReconnectBackoffMs{500};
    std::atomic<uint32_t> mReconnectCount{0};

#ifdef _WIN32
    // The current socket transport is implemented only on Windows.
    // Do not declare an unused POSIX member on macOS/Linux (-Werror).
    uintptr_t mSocket = ~uintptr_t(0);
#endif

    std::thread mWorker;
    mutable std::mutex mMutex;
    std::deque<std::string> mOutgoing;
    std::deque<SyncStatePacket> mIncoming;
    std::string mLastError;
};

} // namespace hybridworld
