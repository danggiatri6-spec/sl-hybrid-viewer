#pragma once

#include <atomic>
#include <cstdint>
#include <deque>
#include <mutex>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace hybridworld
{

class HybridWorldRuntimeWebSocketClient
{
public:
    HybridWorldRuntimeWebSocketClient();
    ~HybridWorldRuntimeWebSocketClient();

    HybridWorldRuntimeWebSocketClient(const HybridWorldRuntimeWebSocketClient&) = delete;
    HybridWorldRuntimeWebSocketClient& operator=(const HybridWorldRuntimeWebSocketClient&) = delete;

    // The ticket is sent only as an Authorization header during the TLS
    // WebSocket handshake. It is never appended to the URL or logged.
    bool connectAsync(const std::string& wss_url, const std::string& one_use_ticket);
    void disconnect();

    bool isConnected() const { return mConnected.load(); }
    bool isRunning() const { return mRunning.load(); }
    bool sendText(const std::string& payload);
    std::vector<std::string> pollIncoming();
    std::string getLastError() const;

    static std::string buildWssUrl(const std::string& https_origin,
                                   const std::string& realtime_path);

private:
    void workerLoop();
    void setLastError(const std::string& error);

    struct Impl;
    std::unique_ptr<Impl> mImpl;
    std::atomic<bool> mRunning{false};
    std::atomic<bool> mConnected{false};
    mutable std::mutex mMutex;
    std::deque<std::string> mIncoming;
    std::string mLastError;
    std::thread mWorker;
};

} // namespace hybridworld
