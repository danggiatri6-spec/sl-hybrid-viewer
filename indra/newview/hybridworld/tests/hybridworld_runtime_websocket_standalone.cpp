#include "../hybridworld_runtime_websocket.h"

namespace hybridworld
{

struct HybridWorldRuntimeWebSocketClient::Impl
{
};

HybridWorldRuntimeWebSocketClient::HybridWorldRuntimeWebSocketClient() = default;
HybridWorldRuntimeWebSocketClient::~HybridWorldRuntimeWebSocketClient() = default;

bool HybridWorldRuntimeWebSocketClient::connectAsync(const std::string&, const std::string&)
{
    return false;
}

void HybridWorldRuntimeWebSocketClient::disconnect()
{
}

bool HybridWorldRuntimeWebSocketClient::sendText(const std::string&)
{
    return false;
}

std::vector<std::string> HybridWorldRuntimeWebSocketClient::pollIncoming()
{
    return {};
}

std::string HybridWorldRuntimeWebSocketClient::getLastError() const
{
    return "Runtime WebSocket is disabled in standalone tests";
}

std::string HybridWorldRuntimeWebSocketClient::buildWssUrl(
    const std::string&, const std::string&)
{
    return {};
}

} // namespace hybridworld
