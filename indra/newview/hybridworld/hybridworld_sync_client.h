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
