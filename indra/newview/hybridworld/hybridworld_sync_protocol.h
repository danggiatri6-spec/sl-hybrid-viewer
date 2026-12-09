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

#pragma once

#include "hybridworld_types.h"
#include <cstdint>
#include <string>

namespace hybridworld
{

struct SyncStatePacket
{
    uint32_t protocol_version = 1;
    std::string type = "state_update"; // join, state_update, leave, peer_remove
    std::string world_id;
    std::string session_id;
    std::string otherlife_user_id;
    std::string avatar_instance_id;
    uint64_t sequence = 0;
    uint64_t timestamp_ms = 0;
    HWVec3 position;
    HWQuat rotation;
    MotionState motion_state = MotionState::Idle;
    bool grounded = true;
};

class HybridWorldSyncProtocol
{
public:
    static std::string serialize(const SyncStatePacket& pkt);
    static bool deserialize(const std::string& json_text, SyncStatePacket& out_pkt, std::string& out_error);
    static bool validatePacket(const SyncStatePacket& pkt, uint64_t last_seq, std::string& out_error);
};

} // namespace hybridworld
