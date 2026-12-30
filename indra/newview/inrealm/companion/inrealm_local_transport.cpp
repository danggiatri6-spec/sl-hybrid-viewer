/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

#include "../../llviewerprecompiledheaders.h"
#include "inrealm_local_transport.h"
#include "inrealm_companion_control_policy.h"
#include "llerror.h"
#include <boost/json.hpp>
#include <atomic>
#include <chrono>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winhttp.h>
#pragma comment(lib, "winhttp.lib")
#endif

namespace inrealm::companion
{
namespace
{
constexpr std::size_t kOutboxMax = 128;
constexpr std::size_t kPollBatchMax = 32;
constexpr std::size_t kPendingMainMax = 256;

std::mutex g_pending_mutex;
std::deque<std::string> g_pending_raw_commands;

void enqueueForMainThread(std::string raw_wire)
{
    std::lock_guard<std::mutex> lock(g_pending_mutex);
    while (g_pending_raw_commands.size() >= kPendingMainMax)
    {
        g_pending_raw_commands.pop_front();
    }
    g_pending_raw_commands.push_back(std::move(raw_wire));
}

#ifdef _WIN32
std::wstring widenAscii(const std::string& s)
{
    return std::wstring(s.begin(), s.end());
}

// Direct WinHTTP loopback request with WINHTTP_ACCESS_TYPE_NO_PROXY:
// completely immune to system proxy (e.g. 127.0.0.1:7890) and LLCore coroutine quirks.
bool winhttpRequest(
    uint16_t port,
    const wchar_t* method,
    const wchar_t* path,
    const std::string& token,
    const std::string* body_opt,
    DWORD& out_status,
    std::string& out_body)
{
    out_status = 0;
    out_body.clear();

    HINTERNET hSession = WinHttpOpen(
        L"InRealmViewerCompanion/1.0",
        WINHTTP_ACCESS_TYPE_NO_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        0);
    if (!hSession) return false;

    WinHttpSetTimeouts(hSession, 2000, 2000, 3000, 5000);

    HINTERNET hConnect = WinHttpConnect(hSession, L"127.0.0.1", port, 0);
    if (!hConnect)
    {
        WinHttpCloseHandle(hSession);
        return false;
    }

    HINTERNET hRequest = WinHttpOpenRequest(
        hConnect,
        method,
        path,
        nullptr,
        WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES,
        0);
    if (!hRequest)
    {
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        return false;
    }

    std::wstring headers = L"X-InRealm-Companion-Token: " + widenAscii(token) + L"\r\nAccept: application/json\r\n";
    if (body_opt)
    {
        headers += L"Content-Type: application/json\r\n";
    }

    const LPVOID payload = body_opt ? const_cast<char*>(body_opt->data()) : WINHTTP_NO_REQUEST_DATA;
    const DWORD payload_len = body_opt ? static_cast<DWORD>(body_opt->size()) : 0;

    BOOL ok = WinHttpSendRequest(
        hRequest,
        headers.c_str(),
        static_cast<DWORD>(headers.size()),
        payload,
        payload_len,
        payload_len,
        0);

    if (ok) ok = WinHttpReceiveResponse(hRequest, nullptr);
    if (ok)
    {
        DWORD status_code = 0;
        DWORD status_size = sizeof(status_code);
        if (WinHttpQueryHeaders(
                hRequest,
                WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                WINHTTP_HEADER_NAME_BY_INDEX,
                &status_code,
                &status_size,
                WINHTTP_NO_HEADER_INDEX))
        {
            out_status = status_code;
        }

        DWORD avail = 0;
        while (WinHttpQueryDataAvailable(hRequest, &avail) && avail > 0)
        {
            if (out_body.size() + avail > 262144) break;
            std::string chunk(avail, '\0');
            DWORD read_bytes = 0;
            if (!WinHttpReadData(hRequest, chunk.data(), avail, &read_bytes) || read_bytes == 0)
            {
                break;
            }
            out_body.append(chunk.data(), read_bytes);
        }
    }

    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    return ok == TRUE;
}
#endif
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
    std::thread poll_thread;
    std::thread send_thread;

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

void InRealmLocalLoopbackTransport::setCommandHandler(CommandHandler handler)
{
    std::lock_guard<std::mutex> lock(state_->mutex);
    state_->handler = std::move(handler);
}

bool InRealmLocalLoopbackTransport::isConnected() const
{
    return state_->connected.load();
}

bool InRealmLocalLoopbackTransport::start(uint16_t port)
{
    if (port == 0 || !policy::isValidLoopbackToken(state_->token))
    {
        return false;
    }
    if (state_->running.exchange(true))
    {
        return state_->port.load() == port;
    }
    state_->port.store(port);
    state_->connected.store(false);

#ifdef _WIN32
    auto state = state_;
    state_->poll_thread = std::thread([state, port]() {
        LL_INFOS("InRealmCompanion") << "Direct WinHTTP loopback poller started on 127.0.0.1:" << port << LL_ENDL;
        while (state->running.load())
        {
            DWORD status = 0;
            std::string body;
            const bool ok = winhttpRequest(port, L"GET", L"/poll?wait=2&max=32", state->token, nullptr, status, body);
            if (!state->running.load()) break;

            if (!ok || status != 200)
            {
                state->connected.store(false);
                if (status == 401)
                {
                    LL_WARNS("InRealmCompanion") << "Loopback auth rejected (401); stopping poller." << LL_ENDL;
                    state->running.store(false);
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
                continue;
            }

            state->connected.store(true);
            try
            {
                const auto doc = boost::json::parse(body);
                if (doc.is_object())
                {
                    if (const auto* arr = doc.as_object().if_contains("commands"))
                    {
                        if (arr->is_array() && !arr->as_array().empty())
                        {
                            std::size_t count = 0;
                            for (const auto& item : arr->as_array())
                            {
                                if (count >= kPollBatchMax) break;
                                if (!item.is_object()) continue;
                                const auto* raw = item.as_object().if_contains("raw");
                                if (!raw || !raw->is_string()) continue;
                                const auto& s = raw->as_string();
                                enqueueForMainThread(std::string(s.c_str(), s.size()));
                                ++count;
                            }
                            if (count > 0)
                            {
                                LL_INFOS("InRealmCompanion") << "Polled " << count << " mobile command(s) from Sidecar." << LL_ENDL;
                            }
                        }
                    }
                }
            }
            catch (const std::exception& e)
            {
                LL_WARNS("InRealmCompanion") << "Failed to parse Sidecar /poll JSON: " << e.what() << LL_ENDL;
            }
        }
        state->connected.store(false);
    });

    state_->send_thread = std::thread([state, port]() {
        while (state->running.load())
        {
            std::vector<std::string> batch;
            {
                std::lock_guard<std::mutex> lock(state->mutex);
                while (!state->outbox.empty() && batch.size() < 16)
                {
                    batch.push_back(std::move(state->outbox.front()));
                    state->outbox.pop_front();
                }
            }
            if (batch.empty())
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(150));
                continue;
            }
            for (const std::string& wire : batch)
            {
                if (!state->running.load()) break;
                DWORD status = 0;
                std::string resp;
                (void)winhttpRequest(port, L"POST", L"/events", state->token, &wire, status, resp);
            }
        }
    });
    return true;
#else
    return false;
#endif
}

void InRealmLocalLoopbackTransport::stop()
{
    state_->running.store(false);
    state_->connected.store(false);
    if (state_->poll_thread.joinable())
    {
        if (state_->poll_thread.get_id() != std::this_thread::get_id())
        {
            state_->poll_thread.detach();
        }
    }
    if (state_->send_thread.joinable())
    {
        if (state_->send_thread.get_id() != std::this_thread::get_id())
        {
            state_->send_thread.detach();
        }
    }
    std::lock_guard<std::mutex> lock(state_->mutex);
    state_->outbox.clear();
}

void InRealmLocalLoopbackTransport::sendJson(std::string_view json)
{
    if (!state_->running.load() || json.empty() || json.size() > 16384)
    {
        return;
    }
    std::lock_guard<std::mutex> lock(state_->mutex);
    if (state_->outbox.size() >= kOutboxMax)
    {
        state_->outbox.pop_front();
    }
    state_->outbox.emplace_back(json.data(), json.size());
}

void InRealmLocalLoopbackTransport::drainMainThreadCommands()
{
    std::vector<std::string> batch;
    {
        std::lock_guard<std::mutex> lock(g_pending_mutex);
        while (!g_pending_raw_commands.empty() && batch.size() < kPollBatchMax)
        {
            batch.push_back(std::move(g_pending_raw_commands.front()));
            g_pending_raw_commands.pop_front();
        }
    }
    if (batch.empty()) return;

    auto& bridge = InRealmCompanionBridge::getInstance();
    for (const auto& wire : batch)
    {
        bridge.handleIncomingJson(wire);
    }
}
} // namespace inrealm::companion
