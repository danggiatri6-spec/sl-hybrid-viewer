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

#include "hybridworld_runtime_websocket.h"
#include "lldir.h"

#include <boost/asio/post.hpp>
#include <boost/asio/ssl.hpp>
#include <boost/asio/ssl/host_name_verification.hpp>
#include <openssl/ssl.h>
#ifndef _WEBSOCKETPP_CPP11_RANDOM_DEVICE_
#define _WEBSOCKETPP_CPP11_RANDOM_DEVICE_
#endif
#include <websocketpp/client.hpp>
#include <websocketpp/config/asio_client.hpp>

#include <algorithm>
#include <stdexcept>
#include <cctype>
#include <utility>

namespace hybridworld
{

namespace
{

using RuntimeWsClient = websocketpp::client<websocketpp::config::asio_tls_client>;
using RuntimeWsContext = websocketpp::lib::shared_ptr<boost::asio::ssl::context>;

bool parseWssHost(const std::string& url, std::string& host)
{
    if (url.compare(0, 6, "wss://") != 0)
    {
        return false;
    }

    const std::size_t authority_begin = 6;
    const std::size_t authority_end = url.find('/', authority_begin);
    const std::string authority = url.substr(
        authority_begin,
        authority_end == std::string::npos ? std::string::npos : authority_end - authority_begin);
    if (authority.empty() || authority.find('@') != std::string::npos ||
        authority.find_first_of("?#\\\\ \t\r\n") != std::string::npos ||
        authority_end == std::string::npos ||
        url.find_first_of("?#\\\\ \t\r\n", authority_end) != std::string::npos)
    {
        return false;
    }
    const std::string path = url.substr(authority_end);
    if (path.compare(0, 18, "/api/v1/instances/") != 0 ||
        path.size() < 9 || path.compare(path.size() - 9, 9, "/realtime") != 0 ||
        path.find("..") != std::string::npos || path.find("//") != std::string::npos)
    {
        return false;
    }

    if (authority.front() == '[')
    {
        const std::size_t close = authority.find(']');
        if (close == std::string::npos || close == 1)
        {
            return false;
        }
        host = authority.substr(1, close - 1);
        return true;
    }

    const std::size_t port = authority.find(':');
    host = authority.substr(0, port);
    return !host.empty();
}

} // namespace

struct HybridWorldRuntimeWebSocketClient::Impl
{
    RuntimeWsClient client;
    websocketpp::connection_hdl handle;
    std::string url;
    std::string ticket;
    std::string host;
};

HybridWorldRuntimeWebSocketClient::HybridWorldRuntimeWebSocketClient() = default;

HybridWorldRuntimeWebSocketClient::~HybridWorldRuntimeWebSocketClient()
{
    disconnect();
}

bool HybridWorldRuntimeWebSocketClient::connectAsync(
    const std::string& wss_url,
    const std::string& one_use_ticket)
{
    std::string host;
    if (one_use_ticket.empty() || !parseWssHost(wss_url, host))
    {
        setLastError("invalid WSS URL or missing one-use ticket");
        return false;
    }

    disconnect();
    {
        std::lock_guard<std::mutex> lock(mMutex);
        mIncoming.clear();
        mLastError.clear();
        mImpl = std::make_unique<Impl>();
        mImpl->url = wss_url;
        mImpl->ticket = one_use_ticket;
        mImpl->host = std::move(host);
    }

    mRunning.store(true);
    mWorker = std::thread(&HybridWorldRuntimeWebSocketClient::workerLoop, this);
    return true;
}

void HybridWorldRuntimeWebSocketClient::disconnect()
{
    mRunning.store(false);
    mConnected.store(false);

    {
        std::lock_guard<std::mutex> lock(mMutex);
        if (mImpl)
        {
            try
            {
                mImpl->client.stop();
            }
            catch (...)
            {
            }
        }
    }

    if (mWorker.joinable() && mWorker.get_id() != std::this_thread::get_id())
    {
        mWorker.join();
    }
}

bool HybridWorldRuntimeWebSocketClient::sendText(const std::string& payload)
{
    std::lock_guard<std::mutex> lock(mMutex);
    if (!mRunning.load() || !mConnected.load() || !mImpl)
    {
        return false;
    }

    const websocketpp::connection_hdl handle = mImpl->handle;
    boost::asio::post(mImpl->client.get_io_service(), [this, handle, payload] {
        websocketpp::lib::error_code error;
        mImpl->client.send(handle, payload, websocketpp::frame::opcode::text, error);
        if (error)
        {
            setLastError(error.message());
        }
    });
    return true;
}

std::vector<std::string> HybridWorldRuntimeWebSocketClient::pollIncoming()
{
    std::vector<std::string> messages;
    std::lock_guard<std::mutex> lock(mMutex);
    messages.reserve(mIncoming.size());
    while (!mIncoming.empty())
    {
        messages.push_back(std::move(mIncoming.front()));
        mIncoming.pop_front();
    }
    return messages;
}

std::string HybridWorldRuntimeWebSocketClient::getLastError() const
{
    std::lock_guard<std::mutex> lock(mMutex);
    return mLastError;
}

std::string HybridWorldRuntimeWebSocketClient::buildWssUrl(
    const std::string& https_origin,
    const std::string& realtime_path)
{
    if (https_origin.compare(0, 8, "https://") != 0 ||
        https_origin.find_first_of("?#@\\\\ \t\r\n") != std::string::npos ||
        realtime_path.compare(0, 18, "/api/v1/instances/") != 0 ||
        realtime_path.size() < 9 ||
        realtime_path.compare(realtime_path.size() - 9, 9, "/realtime") != 0 ||
        realtime_path.find_first_of("?#\\\\ \t\r\n") != std::string::npos ||
        realtime_path.find("..") != std::string::npos ||
        realtime_path.find("//") != std::string::npos)
    {
        return {};
    }

    std::string origin = https_origin;
    while (!origin.empty() && origin.back() == '/')
    {
        origin.pop_back();
    }
    if (origin.size() <= 8 || origin.find('/', 8) != std::string::npos)
    {
        return {};
    }

    return "wss://" + origin.substr(8) + realtime_path;
}

void HybridWorldRuntimeWebSocketClient::workerLoop()
{
    try
    {
        auto& client = mImpl->client;
        const std::string host = mImpl->host;

        client.clear_access_channels(websocketpp::log::alevel::all);
        client.clear_error_channels(websocketpp::log::elevel::all);
        client.init_asio();
        if (!mRunning.load())
        {
            return;
        }

        client.set_tls_init_handler([this, host](websocketpp::connection_hdl handle) {
            RuntimeWsContext context =
                websocketpp::lib::make_shared<boost::asio::ssl::context>(
                    boost::asio::ssl::context::tls_client);
            context->set_options(
                boost::asio::ssl::context::default_workarounds |
                boost::asio::ssl::context::no_sslv2 |
                boost::asio::ssl::context::no_sslv3 |
                boost::asio::ssl::context::single_dh_use);
            const std::string ca_file = gDirUtilp ? gDirUtilp->getCAFile() : std::string();
            if (ca_file.empty() ||
                SSL_CTX_load_verify_locations(context->native_handle(), ca_file.c_str(), nullptr) != 1)
            {
                throw std::runtime_error("failed to load the Viewer CA certificate bundle");
            }
            context->set_verify_mode(boost::asio::ssl::verify_peer);
            if (SSL_CTX_set_min_proto_version(context->native_handle(), TLS1_2_VERSION) != 1)
            {
                throw std::runtime_error("failed to require TLS 1.2 or newer");
            }
            context->set_verify_callback(boost::asio::ssl::host_name_verification(host));

            auto connection = mImpl->client.get_con_from_hdl(handle);
            if (SSL_set_tlsext_host_name(
                    connection->get_socket().native_handle(), host.c_str()) != 1)
            {
                throw std::runtime_error("failed to configure TLS SNI");
            }
            return context;
        });

        client.set_open_handler([this](websocketpp::connection_hdl handle) {
            {
                std::lock_guard<std::mutex> lock(mMutex);
                mImpl->handle = handle;
            }
            mConnected.store(true);
        });

        client.set_fail_handler([this](websocketpp::connection_hdl handle) {
            auto connection = mImpl->client.get_con_from_hdl(handle);
            setLastError(connection->get_ec().message());
            mConnected.store(false);
        });

        client.set_close_handler([this](websocketpp::connection_hdl) {
            mConnected.store(false);
            mRunning.store(false);
        });

        client.set_message_handler(
            [this](websocketpp::connection_hdl, RuntimeWsClient::message_ptr message) {
                std::lock_guard<std::mutex> lock(mMutex);
                if (mIncoming.size() >= 1024)
                {
                    mIncoming.pop_front();
                }
                mIncoming.push_back(message->get_payload());
            });

        websocketpp::lib::error_code error;
        RuntimeWsClient::connection_ptr connection = client.get_connection(mImpl->url, error);
        if (error)
        {
            setLastError(error.message());
            mRunning.store(false);
            return;
        }

        if (!mRunning.load())
        {
            return;
        }

        // The one-use ticket is sent only in the TLS-protected handshake header.
        connection->append_header("Authorization", "Bearer " + mImpl->ticket);
        mImpl->ticket.clear();
        client.connect(connection);
        client.run();
    }
    catch (const std::exception& error)
    {
        setLastError(error.what());
    }
    catch (...)
    {
        setLastError("unknown WebSocket client failure");
    }

    mConnected.store(false);
    mRunning.store(false);
}

void HybridWorldRuntimeWebSocketClient::setLastError(const std::string& error)
{
    std::lock_guard<std::mutex> lock(mMutex);
    mLastError = error;
}

} // namespace hybridworld
