#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <limits>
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

    // Validate API-relative paths and the small, explicit query-parameter
    // vocabulary used by Runtime endpoints. No arbitrary URL parameters,
    // fragments, encoded delimiters, duplicate keys, or unbounded integers.
    static bool isValidApiPath(const std::string& path)
    {
        const std::size_t query = path.find('?');
        const std::string route = path.substr(0, query);
        if (route.compare(0, 8, "/api/v1/") != 0 ||
            route.find("..") != std::string::npos ||
            route.find("//") != std::string::npos ||
            route.find_first_of("%?#\\\\ \\t\\r\\n") != std::string::npos)
        {
            return false;
        }
        if (query == std::string::npos)
        {
            return true;
        }
        if (query + 1 >= path.size())
        {
            return false;
        }

        bool seen_base_revision = false;
        bool seen_after_sequence = false;
        bool seen_limit = false;
        std::size_t cursor = query + 1;
        while (cursor < path.size())
        {
            const std::size_t end = path.find('&', cursor);
            const std::size_t pair_end = end == std::string::npos ? path.size() : end;
            const std::size_t equals = path.find('=', cursor);
            if (equals == std::string::npos || equals >= pair_end ||
                equals == cursor || equals + 1 >= pair_end ||
                path.find('=', equals + 1) < pair_end)
            {
                return false;
            }

            const std::string key = path.substr(cursor, equals - cursor);
            std::uint64_t value = 0;
            for (std::size_t i = equals + 1; i < pair_end; ++i)
            {
                const unsigned char ch = static_cast<unsigned char>(path[i]);
                if (ch < '0' || ch > '9')
                {
                    return false;
                }
                const std::uint64_t digit = static_cast<std::uint64_t>(ch - '0');
                if (value > (static_cast<std::uint64_t>(\n                        std::numeric_limits<std::int64_t>::max()) - digit) / 10)
                {
                    return false;
                }
                value = value * 10 + digit;
            }

            if (key == "base_revision")
            {
                if (seen_base_revision) return false;
                seen_base_revision = true;
            }
            else if (key == "after_sequence")
            {
                if (seen_after_sequence) return false;
                seen_after_sequence = true;
            }
            else if (key == "limit")
            {
                if (seen_limit || value < 1 || value > 500) return false;
                seen_limit = true;
            }
            else
            {
                return false;
            }

            if (end == std::string::npos)
            {
                cursor = path.size();
            }
            else
            {
                cursor = end + 1;
                if (cursor >= path.size()) return false;
            }
        }
        return true;
    }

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
