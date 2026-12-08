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

#include "../llviewerprecompiledheaders.h"

#include "hybridworld_scene_delivery.h"

#include "bufferarray.h"
#include "httpheaders.h"
#include "httphandler.h"
#include "httpoptions.h"
#include "httprequest.h"
#include "httpresponse.h"

#include <algorithm>
#include <chrono>
#include <memory>
#include <utility>

namespace hybridworld
{

namespace
{

constexpr std::size_t MAX_SCENE_MANIFEST_BYTES = 64u * 1024u;
constexpr std::size_t MAX_SCENE_GLB_BYTES = 512u * 1024u * 1024u;

class SceneDeliveryResponseHandler final : public LLCore::HttpHandler
{
public:
    explicit SceneDeliveryResponseHandler(std::size_t max_bytes)
        : mMaxBytes(max_bytes)
    {
    }

    void onCompleted(LLCore::HttpHandle, LLCore::HttpResponse* response) override
    {
        if (!response)
        {
            mResult.transport_error = "Scene Origin completed without an HTTP response";
            mDone.store(true, std::memory_order_release);
            return;
        }

        const LLCore::HttpStatus status = response->getStatus();
        mResult.http_status = status.isHttpStatus() ? static_cast<int>(status.getType()) : 0;
        if (!status.isHttpStatus() && !status)
        {
            mResult.transport_error = status.toString();
        }

        LLCore::BufferArray* body = response->getBody();
        if (body && body->size() > 0)
        {
            if (body->size() > mMaxBytes)
            {
                mResult.transport_error = "Scene Origin response exceeded its configured size limit";
            }
            else
            {
                mResult.body.resize(body->size());
                body->read(0, mResult.body.data(), mResult.body.size());
            }
        }
        mDone.store(true, std::memory_order_release);
    }

    bool isDone() const
    {
        return mDone.load(std::memory_order_acquire);
    }

    HybridWorldSceneDeliveryClient::Result takeResult()
    {
        return std::move(mResult);
    }

private:
    const std::size_t mMaxBytes;
    std::atomic<bool> mDone{false};
    HybridWorldSceneDeliveryClient::Result mResult;
};

} // namespace

HybridWorldSceneDeliveryClient::HybridWorldSceneDeliveryClient(std::string trusted_https_origin)
    : mHttpsOrigin(std::move(trusted_https_origin))
{
    while (!mHttpsOrigin.empty() && mHttpsOrigin.back() == '/')
    {
        mHttpsOrigin.pop_back();
    }
}

HybridWorldSceneDeliveryClient::~HybridWorldSceneDeliveryClient()
{
    stop();
}

bool HybridWorldSceneDeliveryClient::isValidOrigin(const std::string& origin)
{
    if (origin.compare(0, 8, "https://") != 0 || origin.size() <= 8)
    {
        return false;
    }

    const std::string authority = origin.substr(8);
    return authority.find_first_of("/?#@\\\\ \t\r\n") == std::string::npos;
}

bool HybridWorldSceneDeliveryClient::isValidDeliveryPath(const std::string& path)
{
    if (path.empty() || path.front() != '/' ||
        path.find_first_of("?#%\\\\ \\t\\r\\n") != std::string::npos ||
        path.find('\\0') != std::string::npos)
    {
        return false;
    }

    std::vector<std::string> segments;
    std::size_t begin = 1;
    while (begin <= path.size())
    {
        const std::size_t end = path.find('/', begin);
        const std::string segment = path.substr(
            begin, end == std::string::npos ? std::string::npos : end - begin);
        if (segment.empty() || segment == "." || segment == "..")
        {
            return false;
        }
        segments.push_back(segment);
        if (end == std::string::npos)
        {
            break;
        }
        begin = end + 1;
    }

    if (segments.size() < 6 || segments[0] != "v1" ||
        segments[1] != "worlds" || segments[3] != "packages")
    {
        return false;
    }

    const auto is_uuid = [](const std::string& value) {
        if (value.size() != 36) return false;
        for (std::size_t i = 0; i < value.size(); ++i)
        {
            if (i == 8 || i == 13 || i == 18 || i == 23)
            {
                if (value[i] != '-') return false;
            }
            else if (!((value[i] >= '0' && value[i] <= '9') ||
                       (value[i] >= 'a' && value[i] <= 'f') ||
                       (value[i] >= 'A' && value[i] <= 'F')))
            {
                return false;
            }
        }
        return true;
    };

    if (!is_uuid(segments[2]) || !is_uuid(segments[4]) ||
        segments[5].empty() || segments[5].size() > 64)
    {
        return false;
    }
    for (unsigned char ch : segments[5])
    {
        if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
              (ch >= '0' && ch <= '9') || ch == '.' || ch == '_' ||
              ch == '+' || ch == '-'))
        {
            return false;
        }
    }

    if (segments.size() == 7 && segments[6] == "manifest")
    {
        return true;
    }
    if (segments.size() < 8 || segments[6] != "assets")
    {
        return false;
    }

    // The asset suffix is a normalized package-relative path. Encoded
    // separators and dot segments are rejected above rather than decoded.
    for (std::size_t i = 7; i < segments.size(); ++i)
    {
        for (unsigned char ch : segments[i])
        {
            if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                  (ch >= '0' && ch <= '9') || ch == '.' || ch == '_' ||
                  ch == '+' || ch == '-'))
            {
                return false;
            }
        }
    }
    return true;
}

bool HybridWorldSceneDeliveryClient::isConfigured() const
{
    return isValidOrigin(mHttpsOrigin);
}

bool HybridWorldSceneDeliveryClient::start()
{
    if (!isConfigured())
    {
        return false;
    }

    bool expected = false;
    if (!mRunning.compare_exchange_strong(expected, true))
    {
        return true;
    }

    if (mWorker.joinable())
    {
        mWorker.join();
    }
    mWorker = std::thread(&HybridWorldSceneDeliveryClient::workerLoop, this);
    return true;
}

void HybridWorldSceneDeliveryClient::stop()
{
    mRunning.store(false);
    {
        std::lock_guard<std::mutex> lock(mMutex);
        for (const auto& request : mRequests)
        {
            Result result;
            result.request_id = request.id;
            result.transport_error = "Scene Origin request cancelled during shutdown";
            if (mResults.size() >= 128)
            {
                mResults.pop_front();
            }
            mResults.push_back(std::move(result));
        }
        mRequests.clear();
    }

    if (mWorker.joinable())
    {
        mWorker.join();
    }
}

std::uint64_t HybridWorldSceneDeliveryClient::get(
    const std::string& path,
    const std::string& grant,
    std::size_t max_bytes)
{
    Request request;
    request.path = path;
    request.grant = grant;
    request.max_bytes = max_bytes;
    return enqueue(std::move(request));
}

std::uint64_t HybridWorldSceneDeliveryClient::enqueue(Request request)
{
    if (!mRunning.load() || !isValidDeliveryPath(request.path) ||
        request.grant.empty() || request.grant.size() > 4096 ||
        request.max_bytes == 0)
    {
        return 0;
    }

    request.max_bytes = std::min(request.max_bytes, MAX_SCENE_GLB_BYTES);
    if (request.path.size() >= 9 &&
        request.path.compare(request.path.size() - 9, 9, "/manifest") == 0)
    {
        request.max_bytes = std::min(request.max_bytes, MAX_SCENE_MANIFEST_BYTES);
    }

    request.id = mNextRequestId.fetch_add(1);
    const std::uint64_t id = request.id;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        if (mRequests.size() >= 64)
        {
            return 0;
        }
        mRequests.push_back(std::move(request));
    }
    return id;
}

std::vector<HybridWorldSceneDeliveryClient::Result>
HybridWorldSceneDeliveryClient::pollResults()
{
    std::vector<Result> results;
    std::lock_guard<std::mutex> lock(mMutex);
    results.reserve(mResults.size());
    while (!mResults.empty())
    {
        results.push_back(std::move(mResults.front()));
        mResults.pop_front();
    }
    return results;
}

void HybridWorldSceneDeliveryClient::workerLoop()
{
    for (;;)
    {
        Request request;
        {
            std::lock_guard<std::mutex> lock(mMutex);
            if (mRequests.empty())
            {
                if (!mRunning.load())
                {
                    break;
                }
            }
            else
            {
                request = std::move(mRequests.front());
                mRequests.pop_front();
            }
        }

        if (request.id == 0)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }
        execute(std::move(request));
    }
}

void HybridWorldSceneDeliveryClient::execute(Request request)
{
    Result result;
    result.request_id = request.id;

    auto http_request = std::make_shared<LLCore::HttpRequest>();
    auto handler = std::make_shared<SceneDeliveryResponseHandler>(request.max_bytes);
    auto options = std::make_shared<LLCore::HttpOptions>();
    auto headers = std::make_shared<LLCore::HttpHeaders>();

    options->setTimeout(30);
    options->setTransferTimeout(60);
    options->setRetries(0);
    options->setFollowRedirects(false);
    options->setSSLVerifyPeer(true);
    options->setSSLVerifyHost(true);

    headers->append("Accept", "application/octet-stream, application/json");
    headers->append("Cache-Control", "no-store");
    headers->append("Authorization", "Bearer " + request.grant);

    const std::string url = mHttpsOrigin + request.path;
    const LLCore::HttpHandle handle = http_request->requestGet(
        LLCore::HttpRequest::DEFAULT_POLICY_ID, url, options, headers, handler);

    if (handle == LLCore::HttpHandle(LLCORE_HTTP_HANDLE_INVALID))
    {
        result.transport_error = http_request->getStatus().toString();
    }
    else
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(65);
        while (!handler->isDone() && std::chrono::steady_clock::now() < deadline)
        {
            http_request->update(100000);
        }

        if (handler->isDone())
        {
            result = handler->takeResult();
            result.request_id = request.id;
        }
        else
        {
            result.transport_error = "Scene Origin request exceeded the client timeout";
        }
    }

    // Do not retain the one-use grant in the completion queue or diagnostics.
    request.grant.clear();
    {
        std::lock_guard<std::mutex> lock(mMutex);
        if (mResults.size() >= 128)
        {
            mResults.pop_front();
        }
        mResults.push_back(std::move(result));
    }
}

} // namespace hybridworld
