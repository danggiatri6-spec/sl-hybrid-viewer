#include "hybridworld_sync_client.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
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
#endif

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

std::vector<uint8_t> encodeClientWsTextFrame(const std::string& text)
{
    std::vector<uint8_t> frame;
    const size_t len = text.size();
    frame.reserve(14 + len);
    frame.push_back(0x81); // FIN + Text

    // Client-to-server frames MUST be masked per RFC 6455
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
        frame.push_back(static_cast<uint8_t>(text[i]) ^ mask[i % 4]);
    }
    return frame;
}

} // namespace

HybridWorldSyncClient::~HybridWorldSyncClient()
{
    disconnect();
}

bool HybridWorldSyncClient::connectAsync(const std::string& host, uint16_t port)
{
    disconnect();
#ifdef _WIN32
    ensureWsaInitialized();
#endif
    mHost = host;
    mPort = port;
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
        mRunning = false;
        return;
    }

    SOCKET s = ::socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (s == INVALID_SOCKET || ::connect(s, res->ai_addr, static_cast<int>(res->ai_addrlen)) != 0)
    {
        if (s != INVALID_SOCKET) ::closesocket(s);
        ::freeaddrinfo(res);
        std::lock_guard<std::mutex> lock(mMutex);
        mLastError = "TCP connect failed";
        mRunning = false;
        return;
    }
    ::freeaddrinfo(res);
    mSocket = static_cast<uintptr_t>(s);

    // WebSocket Upgrade handshake
    std::string req =
        "GET / HTTP/1.1\r\n"
        "Host: " + mHost + ":" + port_str + "\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
        "Sec-WebSocket-Version: 13\r\n\r\n";

    if (!sendAll(mSocket, reinterpret_cast<const uint8_t*>(req.data()), req.size()))
    {
        closeSocket();
        std::lock_guard<std::mutex> lock(mMutex);
        mLastError = "WebSocket handshake send failed";
        mRunning = false;
        return;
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
        closeSocket();
        std::lock_guard<std::mutex> lock(mMutex);
        mLastError = "WebSocket upgrade rejected";
        mRunning = false;
        return;
    }

    mConnected = true;

    while (mRunning.load())
    {
        // Flush outgoing queue
        std::deque<std::string> to_send;
        {
            std::lock_guard<std::mutex> lock(mMutex);
            to_send.swap(mOutgoing);
        }
        for (const auto& msg : to_send)
        {
            auto frame = encodeClientWsTextFrame(msg);
            if (!sendAll(mSocket, frame.data(), frame.size()))
            {
                mRunning = false;
                break;
            }
        }
        if (!mRunning.load()) break;

        // Non-blocking check for incoming data (10ms select timeout)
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
                break;
            }
            uint8_t opcode = h2[0] & 0x0F;
            bool masked = (h2[1] & 0x80) != 0;
            uint64_t plen = h2[1] & 0x7F;
            if (plen == 126)
            {
                uint8_t ext[2]{};
                if (!recvExact(mSocket, ext, 2)) break;
                plen = (static_cast<uint64_t>(ext[0]) << 8) | ext[1];
            }
            else if (plen == 127)
            {
                uint8_t ext[8]{};
                if (!recvExact(mSocket, ext, 8)) break;
                plen = 0;
                for (int i = 0; i < 8; ++i) plen = (plen << 8) | ext[i];
            }
            uint8_t mask[4]{};
            if (masked && !recvExact(mSocket, mask, 4)) break;
            if (plen > 1024 * 1024) break;

            std::string payload(static_cast<size_t>(plen), '\0');
            if (plen > 0 && !recvExact(mSocket, reinterpret_cast<uint8_t*>(payload.data()), static_cast<size_t>(plen)))
            {
                break;
            }
            if (masked)
            {
                for (size_t i = 0; i < payload.size(); ++i) payload[i] ^= mask[i % 4];
            }

            if (opcode == 0x8) // Close
            {
                break;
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

    mConnected = false;
    closeSocket();
#endif
}

} // namespace hybridworld
