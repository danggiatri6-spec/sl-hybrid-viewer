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
