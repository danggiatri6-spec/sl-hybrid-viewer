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

#include "hybridworld_runtime_api.h"

#include "bufferarray.h"
#include "httpheaders.h"
#include "httphandler.h"
#include "httpoptions.h"
#include "httprequest.h"
#include "httpresponse.h"

#include <algorithm>
#include <chrono>
#include <memory>
#include <regex>
#include <utility>

namespace hybridworld
{

namespace
{

class RuntimeHttpResponseHandler final : public LLCore::HttpHandler
{
public:
    void onCompleted(LLCore::HttpHandle, LLCore::HttpResponse* response) override
    {
        if (response)
        {
            const LLCore::HttpStatus status = response->getStatus();
            mResult.http_status = status.isHttpStatus() ? static_cast<int>(status.getType()) : 0;
            if (!status.isHttpStatus() && !status)
            {
                mResult.transport_error = status.toString();
            }

            LLCore::BufferArray* body = response->getBody();
            if (body && body->size() > 0)
            {
                mResult.body.resize(body->size());
                body->read(0, &mResult.body[0], mResult.body.size());
            }
        }
        else
        {
            mResult.transport_error = "HTTP request completed without a response";
        }
        mDone.store(true, std::memory_order_release);
    }

    bool isDone() const
    {
        return mDone.load(std::memory_order_acquire);
    }

    HybridWorldRuntimeApi::Result takeResult()
    {
        return std::move(mResult);
    }

private:
    std::atomic<bool> mDone{false};
    HybridWorldRuntimeApi::Result mResult;
};

} // namespace

HybridWorldRuntimeApi::HybridWorldRuntimeApi(std::string https_origin)
    : mHttpsOrigin(std::move(https_origin))
{
    while (!mHttpsOrigin.empty() && mHttpsOrigin.back() == '/')
    {
        mHttpsOrigin.pop_back();
    }
}

HybridWorldRuntimeApi::~HybridWorldRuntimeApi()
{
    stop();
}

bool HybridWorldRuntimeApi::isValidHttpsOrigin(const std::string& origin)
{
    if (origin.compare(0, 8, "https://") != 0 || origin.size() <= 8)
    {
        return false;
    }

    const std::string authority = origin.substr(8);
    return authority.find_first_of("/?#@\\\\ \t\r\n") == std::string::npos;
}

bool HybridWorldRuntimeApi::isValidApiPath(const std::string& path)
{
    const std::size_t query = path.find('?');
    const std::string route = path.substr(0, query);
    if (route.compare(0, 8, "/api/v1/") != 0 ||
        route.find("..") != std::string::npos ||
        route.find("//") != std::string::npos ||
        route.find_first_of("?#\\\\ \t\r\n") != std::string::npos)
    {
        return false;
    }
    if (query == std::string::npos)
    {
        return true;
    }
    const std::string parameter = path.substr(query);
    const std::string prefix = "?base_revision=";
    if (parameter.compare(0, prefix.size(), prefix) == 0 &&
        parameter.size() > prefix.size() &&
        std::all_of(parameter.begin() + prefix.size(), parameter.end(),
                    [](unsigned char ch) { return ch >= '0' && ch <= '9'; }))
    {
        return true;
    }

    // Skybox resolve is the only additional query-bearing endpoint. Keep its
    // parameter names, order, and value alphabets strict so arbitrary query
    // strings cannot bypass the API-path allowlist.
    static const std::regex skybox_resolve_query(
        R"(^\\?grid_id=[a-z0-9][a-z0-9._-]{0,31}&region_id=[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}&region_handle=[0-9]+&x=-?[0-9]+(\\.[0-9]+)?([eE][+-]?[0-9]+)?&y=-?[0-9]+(\\.[0-9]+)?([eE][+-]?[0-9]+)?&z=-?[0-9]+(\\.[0-9]+)?([eE][+-]?[0-9]+)?$)");
    return route == "/api/v1/skyboxes/resolve" &&
           std::regex_match(parameter, skybox_resolve_query);
}

bool HybridWorldRuntimeApi::isConfigured() const
{
    return isValidHttpsOrigin(mHttpsOrigin);
}

bool HybridWorldRuntimeApi::start()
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
    mWorker = std::thread(&HybridWorldRuntimeApi::workerLoop, this);
    return true;
}

void HybridWorldRuntimeApi::stop()
{
    mRunning.store(false);
    std::deque<Request> cancelled;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        cancelled.swap(mRequests);
        for (const auto& request : cancelled)
        {
            Result result;
            result.request_id = request.id;
            result.transport_error = "request cancelled during Runtime API shutdown";
            if (mResults.size() >= 128)
            {
                mResults.pop_front();
            }
            mResults.push_back(std::move(result));
        }
    }
    mWake.notify_all();
    if (mWorker.joinable())
    {
        mWorker.join();
    }
}

std::uint64_t HybridWorldRuntimeApi::getJson(const std::string& api_path,
                                              const std::string& bearer_token)
{
    Request request;
    request.path = api_path;
    request.bearer_token = bearer_token;
    request.content_type = ContentType::Json;
    request.method = HttpMethod::Get;
    return enqueue(std::move(request));
}

std::uint64_t HybridWorldRuntimeApi::postJson(const std::string& api_path,
                                               const std::string& json_body,
                                               const std::string& bearer_token)
{
    Request request;
    request.path = api_path;
    request.body = json_body;
    request.bearer_token = bearer_token;
    request.content_type = ContentType::Json;
    request.method = HttpMethod::Post;
    return enqueue(std::move(request));
}

std::uint64_t HybridWorldRuntimeApi::postForm(const std::string& api_path,
                                               const std::string& form_body)
{
    Request request;
    request.path = api_path;
    request.body = form_body;
    request.content_type = ContentType::Form;
    request.method = HttpMethod::Post;
    return enqueue(std::move(request));
}

std::uint64_t HybridWorldRuntimeApi::patchJson(const std::string& api_path,
                                                const std::string& json_body,
                                                const std::string& bearer_token)
{
    Request request;
    request.path = api_path;
    request.body = json_body;
    request.bearer_token = bearer_token;
    request.content_type = ContentType::Json;
    request.method = HttpMethod::Patch;
    return enqueue(std::move(request));
}

std::uint64_t HybridWorldRuntimeApi::deleteResource(const std::string& api_path,
                                                     const std::string& bearer_token)
{
    Request request;
    request.path = api_path;
    request.bearer_token = bearer_token;
    request.content_type = ContentType::Json;
    request.method = HttpMethod::Delete;
    return enqueue(std::move(request));
}

std::uint64_t HybridWorldRuntimeApi::enqueue(Request request)
{
    if (!mRunning.load() || !isValidApiPath(request.path))
    {
        return 0;
    }

    request.id = mNextRequestId.fetch_add(1);
    const std::uint64_t id = request.id;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        mRequests.push_back(std::move(request));
    }
    mWake.notify_one();
    return id;
}

std::vector<HybridWorldRuntimeApi::Result> HybridWorldRuntimeApi::pollResults()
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

void HybridWorldRuntimeApi::workerLoop()
{
    for (;;)
    {
        Request request;
        {
            std::unique_lock<std::mutex> lock(mMutex);
            mWake.wait(lock, [this] { return !mRunning.load() || !mRequests.empty(); });
            if (mRequests.empty() && !mRunning.load())
            {
                break;
            }
            request = std::move(mRequests.front());
            mRequests.pop_front();
        }
        execute(std::move(request));
    }
}

void HybridWorldRuntimeApi::execute(Request request)
{
    Result immediate;
    immediate.request_id = request.id;

    auto http_request = std::make_shared<LLCore::HttpRequest>();
    auto handler = std::make_shared<RuntimeHttpResponseHandler>();
    auto options = std::make_shared<LLCore::HttpOptions>();
    auto headers = std::make_shared<LLCore::HttpHeaders>();

    options->setTimeout(20);
    options->setTransferTimeout(20);
    options->setRetries(0);
    options->setFollowRedirects(false);
    options->setSSLVerifyPeer(true);
    options->setSSLVerifyHost(true);

    headers->append("Accept", "application/json");
    headers->append("Cache-Control", "no-store");
    headers->append("Content-Type",
                    request.content_type == ContentType::Json
                        ? "application/json"
                        : "application/x-www-form-urlencoded");
    if (!request.bearer_token.empty())
    {
        headers->append("Authorization", "Bearer " + request.bearer_token);
    }

    LLCore::BufferArray* body = nullptr;
    LLCore::HttpHandle handle(LLCORE_HTTP_HANDLE_INVALID);
    const std::string url = mHttpsOrigin + request.path;
    if (request.method == HttpMethod::Get)
    {
        handle = http_request->requestGet(
            LLCore::HttpRequest::DEFAULT_POLICY_ID, url, options, headers, handler);
    }
    else if (request.method == HttpMethod::Delete)
    {
        handle = http_request->requestDelete(
            LLCore::HttpRequest::DEFAULT_POLICY_ID, url, options, headers, handler);
    }
    else
    {
        body = new LLCore::BufferArray();
        if (!request.body.empty())
        {
            body->append(request.body.data(), request.body.size());
        }
        if (request.method == HttpMethod::Patch)
        {
            handle = http_request->requestPatch(
                LLCore::HttpRequest::DEFAULT_POLICY_ID, url, body, options, headers, handler);
        }
        else
        {
            handle = http_request->requestPost(
                LLCore::HttpRequest::DEFAULT_POLICY_ID, url, body, options, headers, handler);
        }
        body->release();
    }

    if (handle == LLCore::HttpHandle(LLCORE_HTTP_HANDLE_INVALID))
    {
        immediate.transport_error = http_request->getStatus().toString();
    }
    else
    {
        // HttpRequest delivers completion callbacks only when update() is pumped.
        // This worker owns the HttpRequest instance, so no Viewer/render thread is blocked.
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(25);
        while (!handler->isDone() && std::chrono::steady_clock::now() < deadline)
        {
            http_request->update(100000);
        }
        if (handler->isDone())
        {
            immediate = handler->takeResult();
            immediate.request_id = request.id;
        }
        else
        {
            immediate.transport_error = "HTTP request did not complete before the client timeout";
        }
    }

    {
        std::lock_guard<std::mutex> lock(mMutex);
        if (mResults.size() >= 128)
        {
            mResults.pop_front();
        }
        mResults.push_back(std::move(immediate));
    }
}

} // namespace hybridworld
