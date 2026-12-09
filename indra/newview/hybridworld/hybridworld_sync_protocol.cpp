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

#include "hybridworld_sync_protocol.h"

#include <cmath>
#include <sstream>

namespace hybridworld
{

namespace
{
bool extractStringField(const std::string& json, const std::string& key, std::string& out_val)
{
    std::string pattern = "\"" + key + "\"";
    auto kpos = json.find(pattern);
    if (kpos == std::string::npos) return false;
    auto colon = json.find(':', kpos + pattern.size());
    if (colon == std::string::npos) return false;
    auto q1 = json.find('"', colon + 1);
    if (q1 == std::string::npos) return false;
    auto q2 = json.find('"', q1 + 1);
    if (q2 == std::string::npos) return false;
    out_val = json.substr(q1 + 1, q2 - q1 - 1);
    return true;
}

bool extractUIntField(const std::string& json, const std::string& key, uint64_t& out_val)
{
    std::string pattern = "\"" + key + "\"";
    auto kpos = json.find(pattern);
    if (kpos == std::string::npos) return false;
    auto colon = json.find(':', kpos + pattern.size());
    if (colon == std::string::npos) return false;
    auto start = json.find_first_of("0123456789", colon + 1);
    if (start == std::string::npos) return false;
    out_val = std::strtoull(json.c_str() + start, nullptr, 10);
    return true;
}

bool extractBoolField(const std::string& json, const std::string& key, bool& out_val)
{
    std::string pattern = "\"" + key + "\"";
    auto kpos = json.find(pattern);
    if (kpos == std::string::npos) return false;
    auto colon = json.find(':', kpos + pattern.size());
    if (colon == std::string::npos) return false;
    auto end = json.find_first_of(",}", colon + 1);
    if (end == std::string::npos) end = json.size();
    auto tpos = json.find("true", colon + 1);
    if (tpos != std::string::npos && tpos < end) { out_val = true; return true; }
    auto fpos = json.find("false", colon + 1);
    if (fpos != std::string::npos && fpos < end) { out_val = false; return true; }
    return false;
}

bool extractFloatArray(const std::string& json, const std::string& key, float* out_arr, int count)
{
    std::string pattern = "\"" + key + "\"";
    auto kpos = json.find(pattern);
    if (kpos == std::string::npos) return false;
    auto lb = json.find('[', kpos + pattern.size());
    auto rb = json.find(']', lb);
    if (lb == std::string::npos || rb == std::string::npos) return false;
    std::stringstream ss(json.substr(lb + 1, rb - lb - 1));
    std::string item;
    for (int i = 0; i < count; ++i)
    {
        if (!std::getline(ss, item, ',')) return false;
        out_arr[i] = std::strtof(item.c_str(), nullptr);
    }
    return true;
}
} // namespace

std::string HybridWorldSyncProtocol::serialize(const SyncStatePacket& pkt)
{
    std::ostringstream oss;
    oss << "{"
        << "\"protocol_version\":" << pkt.protocol_version << ","
        << "\"type\":\"" << pkt.type << "\","
        << "\"world_id\":\"" << pkt.world_id << "\","
        << "\"session_id\":\"" << pkt.session_id << "\","
        << "\"otherlife_user_id\":\"" << pkt.otherlife_user_id << "\","
        << "\"avatar_instance_id\":\"" << pkt.avatar_instance_id << "\","
        << "\"sequence\":" << pkt.sequence << ","
        << "\"timestamp_ms\":" << pkt.timestamp_ms << ","
        << "\"position\":[" << pkt.position.x << "," << pkt.position.y << "," << pkt.position.z << "],"
        << "\"rotation\":[" << pkt.rotation.x << "," << pkt.rotation.y << "," << pkt.rotation.z << "," << pkt.rotation.w << "],"
        << "\"motion_state\":\"" << motionStateToString(pkt.motion_state) << "\","
        << "\"grounded\":" << (pkt.grounded ? "true" : "false")
        << "}";
    return oss.str();
}

bool HybridWorldSyncProtocol::deserialize(const std::string& json_text, SyncStatePacket& out_pkt, std::string& out_error)
{
    // Guard against forbidden SL asset payload fields
    if (json_text.find("asset_uuid") != std::string::npos ||
        json_text.find("mesh_data") != std::string::npos ||
        json_text.find("texture_data") != std::string::npos)
    {
        out_error = "Forbidden SL asset payload field detected in sync packet";
        return false;
    }

    uint64_t ver = 0;
    if (!extractUIntField(json_text, "protocol_version", ver) || ver != 1)
    {
        out_error = "Unsupported or missing protocol_version";
        return false;
    }
    out_pkt.protocol_version = static_cast<uint32_t>(ver);

    extractStringField(json_text, "type", out_pkt.type);
    if (!extractStringField(json_text, "world_id", out_pkt.world_id) ||
        !extractStringField(json_text, "session_id", out_pkt.session_id) ||
        !extractStringField(json_text, "otherlife_user_id", out_pkt.otherlife_user_id) ||
        !extractStringField(json_text, "avatar_instance_id", out_pkt.avatar_instance_id))
    {
        out_error = "Missing required identity/session fields";
        return false;
    }

    if (!extractUIntField(json_text, "sequence", out_pkt.sequence) ||
        !extractUIntField(json_text, "timestamp_ms", out_pkt.timestamp_ms))
    {
        out_error = "Missing sequence or timestamp_ms";
        return false;
    }

    float pos[3] = {0};
    float rot[4] = {0, 0, 0, 1};
    const bool requires_pose = (out_pkt.type == "state_update" || out_pkt.type == "join");
    if (extractFloatArray(json_text, "position", pos, 3))
    {
        out_pkt.position = {pos[0], pos[1], pos[2]};
    }
    else if (requires_pose)
    {
        out_error = "Invalid position array";
        return false;
    }

    if (extractFloatArray(json_text, "rotation", rot, 4))
    {
        out_pkt.rotation = {rot[0], rot[1], rot[2], rot[3]};
    }
    else if (requires_pose)
    {
        out_error = "Invalid rotation array";
        return false;
    }

    std::string motion_str;
    if (extractStringField(json_text, "motion_state", motion_str))
    {
        out_pkt.motion_state = motionStateFromString(motion_str);
    }
    extractBoolField(json_text, "grounded", out_pkt.grounded);
    return true;
}

bool HybridWorldSyncProtocol::validatePacket(const SyncStatePacket& pkt, uint64_t last_seq, std::string& out_error)
{
    if (pkt.protocol_version != 1)
    {
        out_error = "Invalid protocol version";
        return false;
    }
    if (pkt.world_id.empty() || pkt.session_id.empty() || pkt.otherlife_user_id.empty())
    {
        out_error = "Empty world/session/user identifier";
        return false;
    }
    if (pkt.sequence <= last_seq)
    {
        out_error = "Out-of-order or duplicate sequence";
        return false;
    }
    if (!std::isfinite(pkt.position.x) || !std::isfinite(pkt.position.y) || !std::isfinite(pkt.position.z) ||
        std::abs(pkt.position.x) > 4096.0f || std::abs(pkt.position.y) > 4096.0f || std::abs(pkt.position.z) > 4096.0f)
    {
        out_error = "Position out of world bounds";
        return false;
    }
    return true;
}

} // namespace hybridworld
