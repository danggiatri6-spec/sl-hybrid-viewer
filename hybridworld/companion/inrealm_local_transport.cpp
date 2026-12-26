/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

#include "../../indra/newview/llviewerprecompiledheaders.h"
#include "inrealm_local_transport.h"
#include "inrealm_companion_control_policy.h"
#include "llcoros.h"
#include "lleventcoro.h"
#include "llcorehttputil.h"
#include "llbuffer.h"
#include <boost/json.hpp>
#include <atomic>
#include <deque>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace hybridworld::companion
{
namespace
{
constexpr std::size_t kOutboxMax = 128;
constexpr std::size_t kPollBatchMax = 32;

std::shared_ptr<LLCore::HttpOptions> makeLoopbackOptions(unsigned int timeout_seconds)
{
    auto options = LLCore::HttpOptions::ptr_t(new LLCore::HttpOptions());
    options->setFollowRedirects(false);
    options->setTimeout(timeout_seconds);
    options->setTransferTimeout(timeout_seconds);
    options->setRetries(1);
    return options;
}

std::shared_ptr<LLCore::HttpHeaders> makeAuthHeaders(const std::string& token, bool json_body)
{
    auto headers = LLCore::HttpHeaders::ptr_t(new LLCore::HttpHeaders());
    headers->append("X-InRealm-Companion-Token", token);
    headers->append("Accept", "application/json");
    if (json_body)
    {
        headers->append("Content-Type", "application/json");
    }
    return headers;
}

bool statusIs200(const LLSD& result)
{
    const LLSD http_results = result[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS];
    const LLCore::HttpStatus status =
        LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(http_results);
    return static_cast<bool>(status) && status.toULong() == 200;
}

LLCore::HttpStatus getHttpStatus(const LLSD& result)
{
    return LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(
        result[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS]);
}

std::string extractRawBody(const LLSD& result)
{
    const LLSD raw_sd = result[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_RAW];
    if (!raw_sd.isBinary()) return {};
    const LLSD::Binary& raw = raw_sd.asBinary();
    return std::string(reinterpret_cast<const char*>(raw.data()), raw.size());
}
} // namespace

struct InRealmLocalLoopbackTransport::SharedState
{
    explicit SharedState(std::string t) : token(std::move(t)) {}

    std::atomic<bool> running{false};
    std::atomic<bool> connected{false};
    std::atomic<uint16_t> port{0};
    std::string token;
    mutable std::mutex mutex;
    CommandHandler handler;
    std::deque<std::string> outbox;

    CommandHandler getHandler() const
    {
        std::lock_guard<std::mutex> lock(mutex);
        return handler;
    }
};

InRealmLocalLoopbackTransport::InRealmLocalLoopbackTransport(std::string token)
    : state_(std::make_shared<SharedState>(std::move(token)))
{
}

InRealmLocalLoopbackTransport::~InRealmLocalLoopbackTransport()
{
    stop();
}

bool InRealmLocalLoopbackTransport::start(uint16_t port)
{
    if (port == 0 || !policy::isValidLoopbackToken(state_->token))
    {
        return false;
    }
    if (state_->running.exchange(true))
    {
        // Already running on this port (or another); require explicit stop first.
        if (state_->port.load() == port) return true;
        return false;
    }
    state_->port.store(port);
    state_->connected.store(false);
    auto state = state_;
    const std::string base = "http://127.0.0.1:" + std::to_string(port);

    // Long-poll consumer coroutine: runs on main thread when resumed by LLCoros.
    LLCoros::instance().launch("InRealmCompanionLoopbackPoll_" + std::to_string(port), [state, base]() {
        auto adapter = std::make_shared<LLCoreHttpUtil::HttpCoroutineAdapter>(
            "InRealmCompanionLoopback", LLCore::HttpRequest::DEFAULT_POLICY_ID);
        try
        {
            while (state->running.load())
            {
                const std::string url = base + "/poll?wait=2&max=32";
                auto request = LLCore::HttpRequest::ptr_t(new LLCore::HttpRequest());
                LLSD result;
                try
                {
                    result = adapter->getRawAndSuspend(
                        request, url, makeLoopbackOptions(6), makeAuthHeaders(state->token, false));
                }
                catch (const std::exception&)
                {
                    state->connected.store(false);
                    llcoro::suspendUntilTimeout(2.0f);
                    continue;
                }
                if (!state->running.load()) break;

                const LLCore::HttpStatus http_status = getHttpStatus(result);
                if (!http_status || http_status.toULong() != 200)
                {
                    state->connected.store(false);
                    if (http_status && http_status.toULong() == 401)
                    {
                        // Token mismatch cannot be fixed by retrying: stop cleanly.
                        LL_WARNS("InRealmCompanion") << "Loopback companion auth rejected (401); stopping transport." << LL_ENDL;
                        state->running.store(false);
                        break;
                    }
                    llcoro::suspendUntilTimeout(2.0f);
                    continue;
                }

                state->connected.store(true);
                std::vector<std::pair<std::string, boost::json::value>> parsed_commands;
                try
                {
                    const std::string body = extractRawBody(result);
                    const auto doc = boost::json::parse(body);
                    if (doc.is_object())
                    {
                        if (const auto* arr = doc.as_object().if_contains("commands"))
                        {
                            if (arr->is_array())
                            {
                                for (const auto& item : arr->as_array())
                                {
                                    if (parsed_commands.size() >= kPollBatchMax) break;
                                    if (!item.is_object()) continue;
                                    const auto* raw = item.as_object().if_contains("raw");
                                    if (!raw || !raw->is_string()) continue;
                                    const auto& raw_str = raw->as_string();
                                    const std::string raw_wire(raw_str.c_str(), raw_str.size());
                                    std::string type;
                                    boost::json::value payload;
                                    if (InRealmCompanionBridge::parseMessage(raw_wire, type, payload))
                                    {
                                        parsed_commands.emplace_back(std::move(type), std::move(payload));
                                    }
                                }
                            }
                        }
                    }
                }
                catch (const std::exception&)
                {
                    // Malformed batch from local bridge: ignore batch, keep polling.
                    continue;
                }

                // Never dispatch if stop() was called or mobile mode already exited.
                for (const auto& entry : parsed_commands)
                {
                    if (!state->running.load()) break;
                    CommandHandler handler = state->getHandler();
                    if (handler)
                    {
                        handler(entry.first, entry.second);
                    }
                }
            }
        }
        catch (const std::exception& e)
        {
            LL_WARNS("InRealmCompanion") << "Loopback poll coroutine exited: " << e.what() << LL_ENDL;
        }
        state->connected.store(false);
    });

    // Outbox flush coroutine: POSTs bridge events (pick_result, chat, etc.) promptly
    // without blocking behind the long-poll request.
    LLCoros::instance().launch("InRealmCompanionLoopbackEvents_" + std::to_string(port), [state, base]() {
        auto adapter = std::make_shared<LLCoreHttpUtil::HttpCoroutineAdapter>(
            "InRealmCompanionLoopbackEvents", LLCore::HttpRequest::DEFAULT_POLICY_ID);
        const std::string url = base + "/events";
        try
        {
            while (state->running.load())
            {
                std::vector<std::string> batch;
                {
                    std::lock_guard<std::mutex> lock(state->mutex);
                    while (!state->outbox.empty() && batch.size() < 8)
                    {
                        batch.push_back(std::move(state->outbox.front()));
                        state->outbox.pop_front();
                    }
                }
                if (batch.empty())
                {
                    llcoro::suspendUntilTimeout(0.2f);
                    continue;
                }
                for (const std::string& wire : batch)
                {
                    if (!state->running.load()) break;
                    auto body = LLCore::BufferArray::ptr_t(new LLCore::BufferArray());
                    body->append(wire.data(), wire.size());
                    auto request = LLCore::HttpRequest::ptr_t(new LLCore::HttpRequest());
                    try
                    {
                        LLSD result = adapter->postRawAndSuspend(
                            request, url, body, makeLoopbackOptions(6), makeAuthHeaders(state->token, true));
                        (void)result; // best-effort: do not retry-storm gateway_unavailable responses
                    }
                    catch (const std::exception&)
                    {
                        // Best-effort event drop on transport error.
                    }
                }
            }
        }
        catch (const std::exception& e)
        {
            LL_WARNS("InRealmCompanion") << "Loopback event coroutine exited: " << e.what() << LL_ENDL;
        }
    });

    return true;
}

void InRealmLocalLoopbackTransport::stop()
{
    state_->running.store(false);
    state_->connected.store(false);
    std::lock_guard<std::mutex> lock(state_->mutex);
    state_->handler = nullptr;
    state_->outbox.clear();
}

bool InRealmLocalLoopbackTransport::isConnected() const
{
    return state_->running.load() && state_->connected.load();
}

void InRealmLocalLoopbackTransport::sendJson(std::string_view json)
{
    if (!state_->running.load()) return;
    if (json.empty() || json.size() > policy::kMaxChatBytes * 16) return;
    // Validate envelope shape before queueing onto the local HTTP channel.
    try
    {
        const auto doc = boost::json::parse(std::string(json.data(), json.size()));
        if (!doc.is_object()) return;
        const auto& obj = doc.as_object();
        const auto* v = obj.if_contains("v");
        const auto* type = obj.if_contains("type");
        const auto* payload = obj.if_contains("payload");
        if (!v || !v->is_int64() || v->as_int64() != 1) return;
        if (!type || !type->is_string() || !payload || !payload->is_object()) return;
        if (type->as_string().size() > 32) return;
        std::lock_guard<std::mutex> lock(state_->mutex);
        if (state_->outbox.size() >= kOutboxMax)
        {
            state_->outbox.pop_front();
        }
        state_->outbox.emplace_back(json.data(), json.size());
    }
    catch (const std::exception&)
    {
    }
}

void InRealmLocalLoopbackTransport::setCommandHandler(CommandHandler handler)
{
    std::lock_guard<std::mutex> lock(state_->mutex);
    state_->handler = std::move(handler);
}
} // namespace hybridworld::companion
