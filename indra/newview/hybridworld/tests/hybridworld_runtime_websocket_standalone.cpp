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
