#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace hybridworld
{

class HybridWorldRuntimeApi
{
public:
    struct Result
    {
        std::uint64_t request_id = 0;
        int http_status = 0;
        std::string transport_error;
        std::string body;

        bool succeeded() const { return http_status >= 200 && http_status < 300 && transport_error.empty(); }
    };

    explicit HybridWorldRuntimeApi(std::string https_origin);
    ~HybridWorldRuntimeApi();

    HybridWorldRuntimeApi(const HybridWorldRuntimeApi&) = delete;
    HybridWorldRuntimeApi& operator=(const HybridWorldRuntimeApi&) = delete;

    bool isConfigured() const;
    bool start();
    void stop();

    // All requests use the authenticated HTTPS Runtime origin.
    std::uint64_t getJson(const std::string& api_path,
                          const std::string& bearer_token);
    std::uint64_t postJson(const std::string& api_path,
                           const std::string& json_body,
                           const std::string& bearer_token = {});
    std::uint64_t postForm(const std::string& api_path,
                           const std::string& form_body);
    std::uint64_t patchJson(const std::string& api_path,
                            const std::string& json_body,
                            const std::string& bearer_token);
    std::uint64_t deleteResource(const std::string& api_path,
                                 const std::string& bearer_token);

    // Called from the Viewer thread; completion callbacks are drained here.
    std::vector<Result> pollResults();

private:
    enum class ContentType
    {
        Json,
        Form
    };

    enum class HttpMethod
    {
        Get,
        Post,
        Patch,
        Delete
    };

    struct Request
    {
        std::uint64_t id = 0;
        std::string path;
        std::string body;
        std::string bearer_token;
        ContentType content_type = ContentType::Json;
        HttpMethod method = HttpMethod::Post;
    };

    static bool isValidHttpsOrigin(const std::string& origin);
    static bool isValidApiPath(const std::string& path);

    std::uint64_t enqueue(Request request);
    void workerLoop();
    void execute(Request request);

    std::string mHttpsOrigin;
    std::atomic<bool> mRunning{false};
    std::atomic<std::uint64_t> mNextRequestId{1};
    std::thread mWorker;
    std::mutex mMutex;
    std::condition_variable mWake;
    std::deque<Request> mRequests;
    std::deque<Result> mResults;
};

} // namespace hybridworld
