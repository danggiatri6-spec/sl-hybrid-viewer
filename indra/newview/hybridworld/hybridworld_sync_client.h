#pragma once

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

class HybridWorldSyncClient
{
public:
    HybridWorldSyncClient() = default;
    ~HybridWorldSyncClient();

    HybridWorldSyncClient(const HybridWorldSyncClient&) = delete;
    HybridWorldSyncClient& operator=(const HybridWorldSyncClient&) = delete;

    // Starts background worker thread and connects to host:port (non-blocking for caller/render thread)
    bool connectAsync(const std::string& host, uint16_t port);
    void disconnect();

    bool isConnected() const { return mConnected.load(); }

    // Thread-safe non-blocking enqueue
    void sendState(const SyncStatePacket& pkt);

    // Thread-safe non-blocking drain of received peer packets
    std::vector<SyncStatePacket> pollIncoming();

    std::string getLastError() const;

private:
    void workerLoop();
    void closeSocket();

    std::string mHost;
    uint16_t mPort = 8765;
    std::atomic<bool> mRunning{false};
    std::atomic<bool> mConnected{false};

#ifdef _WIN32
    uintptr_t mSocket = ~uintptr_t(0);
#else
    int mSocket = -1;
#endif

    std::thread mWorker;
    mutable std::mutex mMutex;
    std::deque<std::string> mOutgoing;
    std::deque<SyncStatePacket> mIncoming;
    std::string mLastError;
};

} // namespace hybridworld
