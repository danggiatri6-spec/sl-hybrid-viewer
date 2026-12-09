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

#include <atomic>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace hybridworld
{

// Private Scene Origin transport. This client accepts only a deployment-trusted
// HTTPS origin and a short-lived scene-download grant; it never receives the
// user's InRealm access token.
class HybridWorldSceneDeliveryClient
{
public:
    struct Result
    {
        std::uint64_t request_id = 0;
        int http_status = 0;
        std::string transport_error;
        std::vector<std::uint8_t> body;

        bool succeeded() const
        {
            return http_status >= 200 && http_status < 300 && transport_error.empty();
        }
    };

    explicit HybridWorldSceneDeliveryClient(std::string trusted_https_origin);
    ~HybridWorldSceneDeliveryClient();

    HybridWorldSceneDeliveryClient(const HybridWorldSceneDeliveryClient&) = delete;
    HybridWorldSceneDeliveryClient& operator=(const HybridWorldSceneDeliveryClient&) = delete;

    bool isConfigured() const;
    bool start();
    void stop();

    // path must be one of the private Scene Origin's documented /v1 routes.
    // grant is the short-lived scene-package:read capability, never an InRealm
    // session token. max_bytes is capped again by the client.
    std::uint64_t get(const std::string& path,
                      const std::string& grant,
                      std::size_t max_bytes);

    // Drain completions on the Viewer thread. Grant values are never returned.
    std::vector<Result> pollResults();

private:
    struct Request
    {
        std::uint64_t id = 0;
        std::string path;
        std::string grant;
        std::size_t max_bytes = 0;
    };

    static bool isValidOrigin(const std::string& origin);
    static bool isValidDeliveryPath(const std::string& path);

    std::uint64_t enqueue(Request request);
    void workerLoop();
    void execute(Request request);

    std::string mHttpsOrigin;
    std::atomic<bool> mRunning{false};
    std::atomic<std::uint64_t> mNextRequestId{1};
    std::thread mWorker;
    std::mutex mMutex;
    std::deque<Request> mRequests;
    std::deque<Result> mResults;
};

} // namespace hybridworld
