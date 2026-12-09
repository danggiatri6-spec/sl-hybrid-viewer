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

#include "../hybridworld_runtime_api.h"

#include <utility>

namespace hybridworld
{

HybridWorldRuntimeApi::HybridWorldRuntimeApi(std::string https_origin)
    : mHttpsOrigin(std::move(https_origin))
{
}

HybridWorldRuntimeApi::~HybridWorldRuntimeApi() = default;

bool HybridWorldRuntimeApi::isConfigured() const
{
    return false;
}

bool HybridWorldRuntimeApi::start()
{
    return false;
}

void HybridWorldRuntimeApi::stop()
{
}

std::uint64_t HybridWorldRuntimeApi::postJson(
    const std::string&, const std::string&, const std::string&)
{
    return 0;
}

std::uint64_t HybridWorldRuntimeApi::postForm(const std::string&, const std::string&)
{
    return 0;
}

std::vector<HybridWorldRuntimeApi::Result> HybridWorldRuntimeApi::pollResults()
{
    return {};
}

} // namespace hybridworld
