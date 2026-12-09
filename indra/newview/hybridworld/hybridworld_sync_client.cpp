/**
 * @file
 * @brief InRealm HybridWorld source code
 *
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm HybridWorld Source Code
 * Copyright (C) 2026 InRealm contributors.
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
 * $/LicenseInfo$
 */

#ifndef HYBRIDWORLD_STANDALONE
#include "../llviewerprecompiledheaders.h"
#endif
#include "hybridworld_sync_client.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef _WINSOCK2API_
#include <winsock2.h>
#endif
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
#endif

#include <chrono>
#include <cstring>
#include <vector>

namespace hybridworld
{

namespace
{

#ifdef _WIN32
// Winsock initialization and raw socket helpers are Windows-only.
struct WsaGuard
{
    WsaGuard()
    {
        WSADATA wsa{};
        WSAStartup(MAKEWORD(2, 2), &wsa);
    }
    ~WsaGuard() { WSACleanup(); }
};

void ensureWsaInitialized()
{
    static WsaGuard sGuard;
}

bool sendAll(uintptr_t sock, const uint8_t* data, size_t len)
{
    size_t sent = 0;
    while (sent < len)
    {
        int n = ::send(static_cast<SOCKET>(sock), reinterpret_cast<const char*>(data + sent), static_cast<int>(len - sent), 0);
        if (n <= 0)
        {
            return false;
        }
        sent += static_cast<size_t>(n);
    }
    return true;
}

bool recvExact(uintptr_t sock, uint8_t* out, size_t len)
{
    size_t got = 0;
    while (got < len)
    {
        int n = ::recv(static_cast<SOCKET>(sock), reinterpret_cast<char*>(out + got), static_cast<int>(len - got), 0);
        if (n <= 0)
        {
            return false;
        }
        got += static_cast<size_t>(n);
    }
    return true;
}

std::vector<uint8_t> encodeClientWsFrame(const std::string& payload, uint8_t opcode = 0x1)
{
    std::vector<uint8_t> frame;
    const size_t len = payload.size();
    frame.reserve(14 + len);
    frame.push_back(static_cast<uint8_t>(0x80 | (opcode & 0x0F)));

    if (len < 126)
    {
        frame.push_back(static_cast<uint8_t>(0x80 | len));
    }
    else if (len < 65536)
    {
        frame.push_back(0x80 | 126);
        frame.push_back(static_cast<uint8_t>((len >> 8) & 0xFF));
        frame.push_back(static_cast<uint8_t>(len & 0xFF));
    }
    else
    {
        frame.push_back(0x80 | 127);
        for (int shift = 56; shift >= 0; shift -= 8)
        {
            frame.push_back(static_cast<uint8_t>((static_cast<uint64_t>(len) >> shift) & 0xFF));
        }
    }

    const uint8_t mask[4] = {0x37, 0x9A, 0x5C, 0xE1};
    frame.insert(frame.end(), mask, mask + 4);
    for (size_t i = 0; i < len; ++i)
    {
        frame.push_back(static_cast<uint8_t>(payload[i]) ^ mask[i % 4]);
    }
    return frame;
}
#endif // _WIN32

} // namespace

HybridWorldSyncClient::~HybridWorldSyncClient()
{
    disconnect();
}

void HybridWorldSyncClient::setAutoReconnect(bool enabled, uint32_t backoff_ms)
{
    mAutoReconnect = enabled;
    mReconnectBackoffMs = backoff_ms;
}

bool HybridWorldSyncClient::connectAsync(const std::string& host, uint16_t port)
{
    disconnect();
#ifdef _WIN32
    ensureWsaInitialized();
#endif
    mHost = host;
    mPort = port;
    mReconnectCount = 0;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        mLastError.clear();
        mOutgoing.clear();
        mIncoming.clear();
    }
    mRunning = true;
    mWorker = std::thread(&HybridWorldSyncClient::workerLoop, this);
    return true;
}

void HybridWorldSyncClient::closeSocket()
{
#ifdef _WIN32
    if (mSocket != static_cast<uintptr_t>(INVALID_SOCKET))
    {
        ::shutdown(static_cast<SOCKET>(mSocket), SD_BOTH);
        ::closesocket(static_cast<SOCKET>(mSocket));
        mSocket = static_cast<uintptr_t>(INVALID_SOCKET);
    }
#endif
}

void HybridWorldSyncClient::disconnect()
{
    mRunning = false;
    mConnected = false;
    closeSocket();
    if (mWorker.joinable())
    {
        mWorker.join();
    }
}

void HybridWorldSyncClient::sendState(const SyncStatePacket& pkt)
{
    std::string json = HybridWorldSyncProtocol::serialize(pkt);
    std::lock_guard<std::mutex> lock(mMutex);
    if (mOutgoing.size() > 256)
    {
        mOutgoing.pop_front();
    }
    mOutgoing.push_back(std::move(json));
}

std::vector<SyncStatePacket> HybridWorldSyncClient::pollIncoming()
{
    std::vector<SyncStatePacket> out;
    std::lock_guard<std::mutex> lock(mMutex);
    out.reserve(mIncoming.size());
    while (!mIncoming.empty())
    {
        out.push_back(std::move(mIncoming.front()));
        mIncoming.pop_front();
    }
    return out;
}

std::string HybridWorldSyncClient::getLastError() const
{
    std::lock_guard<std::mutex> lock(mMutex);
    return mLastError;
}

void HybridWorldSyncClient::workerLoop()
{
    bool first_attempt = true;
    while (mRunning.load())
    {
        if (!first_attempt)
        {
            if (!mAutoReconnect.load())
            {
                break;
            }
            mReconnectCount.fetch_add(1);
            uint32_t waited = 0;
            const uint32_t target = mReconnectBackoffMs.load();
            while (mRunning.load() && waited < target)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
                waited += 25;
            }
            if (!mRunning.load())
            {
                break;
            }
        }
        first_attempt = false;

        runSingleSession();
        mConnected = false;
        closeSocket();

        if (!mAutoReconnect.load())
        {
            break;
        }
    }
    mRunning = false;
}

bool HybridWorldSyncClient::runSingleSession()
{
#ifdef _WIN32
    struct addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    struct addrinfo* res = nullptr;
    std::string port_str = std::to_string(mPort);
    if (::getaddrinfo(mHost.c_str(), port_str.c_str(), &hints, &res) != 0 || !res)
    {
        std::lock_guard<std::mutex> lock(mMutex);
        mLastError = "getaddrinfo failed";
        return false;
    }

    SOCKET s = ::socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (s == INVALID_SOCKET)
    {
        ::freeaddrinfo(res);
        std::lock_guard<std::mutex> lock(mMutex);
        mLastError = "socket() failed";
        return false;
    }
    mSocket = static_cast<uintptr_t>(s);

    // Non-blocking connect so disconnect() can cancel immediately without waiting for TCP timeout
    u_long nonblock = 1;
    ::ioctlsocket(s, FIONBIO, &nonblock);
    int conn_rc = ::connect(s, res->ai_addr, static_cast<int>(res->ai_addrlen));
    ::freeaddrinfo(res);
    if (conn_rc != 0)
    {
        int wsa_err = ::WSAGetLastError();
        if (wsa_err != WSAEWOULDBLOCK)
        {
            std::lock_guard<std::mutex> lock(mMutex);
            mLastError = "TCP connect failed";
            return false;
        }
        bool connected_ok = false;
        for (int wait_ms = 0; wait_ms < 2000 && mRunning.load(); wait_ms += 25)
        {
            fd_set wfds, efds;
            FD_ZERO(&wfds);
            FD_ZERO(&efds);
            FD_SET(s, &wfds);
            FD_SET(s, &efds);
            timeval tv{0, 25000};
            int sel = ::select(0, nullptr, &wfds, &efds, &tv);
            if (sel > 0)
            {
                if (FD_ISSET(s, &efds)) break;
                if (FD_ISSET(s, &wfds))
                {
                    int so_err = 0;
                    int slen = sizeof(so_err);
                    ::getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&so_err), &slen);
                    connected_ok = (so_err == 0);
                    break;
                }
            }
        }
        if (!connected_ok)
        {
            std::lock_guard<std::mutex> lock(mMutex);
            mLastError = "TCP connect timed out or cancelled";
            return false;
        }
    }
    nonblock = 0;
    ::ioctlsocket(s, FIONBIO, &nonblock);

    std::string req =
        "GET / HTTP/1.1\r\n"
        "Host: " + mHost + ":" + port_str + "\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
        "Sec-WebSocket-Version: 13\r\n\r\n";

    if (!sendAll(mSocket, reinterpret_cast<const uint8_t*>(req.data()), req.size()))
    {
        std::lock_guard<std::mutex> lock(mMutex);
        mLastError = "WebSocket handshake send failed";
        return false;
    }

    std::string hdr;
    char ch = 0;
    while (hdr.size() < 4096)
    {
        int n = ::recv(s, &ch, 1, 0);
        if (n <= 0) break;
        hdr.push_back(ch);
        if (hdr.size() >= 4 && hdr.compare(hdr.size() - 4, 4, "\r\n\r\n") == 0)
        {
            break;
        }
    }

    if (hdr.find("101 Switching Protocols") == std::string::npos)
    {
        std::lock_guard<std::mutex> lock(mMutex);
        mLastError = "WebSocket upgrade rejected";
        return false;
    }

    mConnected = true;
    auto last_ping = std::chrono::steady_clock::now();

    while (mRunning.load())
    {
        std::deque<std::string> to_send;
        {
            std::lock_guard<std::mutex> lock(mMutex);
            to_send.swap(mOutgoing);
        }
        for (const auto& msg : to_send)
        {
            auto frame = encodeClientWsFrame(msg, 0x1);
            if (!sendAll(mSocket, frame.data(), frame.size()))
            {
                return false;
            }
        }

        // Periodic WebSocket Ping keepalive every 5 seconds
        auto now = std::chrono::steady_clock::now();
        if (std::chrono::duration_cast<std::chrono::seconds>(now - last_ping).count() >= 5)
        {
            auto ping = encodeClientWsFrame("hb", 0x9);
            if (!sendAll(mSocket, ping.data(), ping.size()))
            {
                return false;
            }
            last_ping = now;
        }

        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(s, &rfds);
        timeval tv{0, 10000};
        int sel = ::select(0, &rfds, nullptr, nullptr, &tv);
        if (sel > 0 && FD_ISSET(s, &rfds))
        {
            uint8_t h2[2]{};
            if (!recvExact(mSocket, h2, 2))
            {
                return false;
            }
            uint8_t opcode = h2[0] & 0x0F;
            bool masked = (h2[1] & 0x80) != 0;
            uint64_t plen = h2[1] & 0x7F;
            if (plen == 126)
            {
                uint8_t ext[2]{};
                if (!recvExact(mSocket, ext, 2)) return false;
                plen = (static_cast<uint64_t>(ext[0]) << 8) | ext[1];
            }
            else if (plen == 127)
            {
                uint8_t ext[8]{};
                if (!recvExact(mSocket, ext, 8)) return false;
                plen = 0;
                for (int i = 0; i < 8; ++i) plen = (plen << 8) | ext[i];
            }
            uint8_t mask[4]{};
            if (masked && !recvExact(mSocket, mask, 4)) return false;
            if (plen > 1024 * 1024) return false;

            std::string payload(static_cast<size_t>(plen), '\0');
            if (plen > 0 && !recvExact(mSocket, reinterpret_cast<uint8_t*>(payload.data()), static_cast<size_t>(plen)))
            {
                return false;
            }
            if (masked)
            {
                for (size_t i = 0; i < payload.size(); ++i) payload[i] ^= mask[i % 4];
            }

            if (opcode == 0x8) // Close
            {
                return false;
            }
            if (opcode == 0x9) // Ping -> Pong
            {
                auto pong = encodeClientWsFrame(payload, 0xA);
                if (!sendAll(mSocket, pong.data(), pong.size())) return false;
                continue;
            }
            if (opcode == 0x1) // Text
            {
                SyncStatePacket pkt;
                std::string err;
                if (HybridWorldSyncProtocol::deserialize(payload, pkt, err))
                {
                    std::lock_guard<std::mutex> lock(mMutex);
                    mIncoming.push_back(std::move(pkt));
                }
            }
        }
    }
    return true;
#else
    return false;
#endif
}

} // namespace hybridworld
