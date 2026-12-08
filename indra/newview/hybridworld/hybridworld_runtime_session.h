#pragma once

#include "hybridworld_types.h"

#include <chrono>
#include <cstdint>
#include <string>

namespace hybridworld
{

struct HybridWorldAuthTokens
{
    std::string access_token;
    std::string refresh_token;
    std::chrono::system_clock::time_point access_expires_at{};
    std::chrono::system_clock::time_point refresh_expires_at{};

    bool hasAccessToken(
        std::chrono::system_clock::time_point now = std::chrono::system_clock::now(),
        std::chrono::seconds clock_skew = std::chrono::seconds(30)) const
    {
        return !access_token.empty() && access_expires_at > now + clock_skew;
    }

    bool hasRefreshToken(
        std::chrono::system_clock::time_point now = std::chrono::system_clock::now()) const
    {
        return !refresh_token.empty() && refresh_expires_at > now;
    }

    void clear()
    {
        access_token.clear();
        refresh_token.clear();
        access_expires_at = {};
        refresh_expires_at = {};
    }
};

enum class HybridWorldDeviceAuthorizationStatus
{
    Idle,
    Pending,
    Authorized,
    Denied,
    Expired,
    Failed
};

struct HybridWorldDeviceAuthorization
{
    std::string device_code;
    std::string user_code;
    std::string verification_uri;
    std::chrono::system_clock::time_point expires_at{};
    std::chrono::system_clock::time_point next_poll_at{};
    int poll_interval_seconds = 5;
    HybridWorldDeviceAuthorizationStatus status = HybridWorldDeviceAuthorizationStatus::Idle;
    std::string error;

    bool isPending(std::chrono::system_clock::time_point now = std::chrono::system_clock::now()) const
    {
        return status == HybridWorldDeviceAuthorizationStatus::Pending &&
               !device_code.empty() && expires_at > now;
    }

    bool canPoll(std::chrono::system_clock::time_point now = std::chrono::system_clock::now()) const
    {
        return isPending(now) && now >= next_poll_at;
    }

    void clear()
    {
        device_code.clear();
        user_code.clear();
        verification_uri.clear();
        expires_at = {};
        next_poll_at = {};
        poll_interval_seconds = 5;
        status = HybridWorldDeviceAuthorizationStatus::Idle;
        error.clear();
    }
};

struct HybridWorldDeviceAuthorization
{
    std::string device_code;
    std::string user_code;
    std::string verification_uri;
    std::string last_error;
    int interval_seconds = 5;
    std::chrono::system_clock::time_point expires_at{};
    std::chrono::system_clock::time_point next_poll_at{};
    bool pending = false;
    bool authorized = false;

    bool isValid(std::chrono::system_clock::time_point now = std::chrono::system_clock::now()) const
    {
        return pending && !device_code.empty() && expires_at > now;
    }

    bool canPoll(std::chrono::system_clock::time_point now = std::chrono::system_clock::now()) const
    {
        return isValid(now) && now >= next_poll_at;
    }

    void clear()
    {
        device_code.clear();
        user_code.clear();
        verification_uri.clear();
        last_error.clear();
        interval_seconds = 5;
        expires_at = {};
        next_poll_at = {};
        pending = false;
        authorized = false;
    }
};

struct HybridWorldRuntimeCheckpoint
{
    HWVec3 position;
    HWQuat rotation;
    HWVec3 velocity;
    bool grounded = true;
    bool available = false;
    std::chrono::system_clock::time_point checkpointed_at{};
};

struct HybridWorldRuntimeSession
{
    std::string world_id;
    std::string scene_package_id;
    std::string room_key = "main";
    std::string world_instance_id;
    std::string session_id;
    std::int64_t runtime_epoch = 0;
    std::string ws_ticket;
    std::string realtime_path;
    std::chrono::system_clock::time_point ws_ticket_expires_at{};
    HybridWorldRuntimeCheckpoint checkpoint;

    bool hasWorldBinding() const
    {
        return !world_id.empty() && !scene_package_id.empty() && !room_key.empty();
    }

    bool hasRuntimeBinding() const
    {
        return hasWorldBinding() && !world_instance_id.empty() && !session_id.empty() &&
               runtime_epoch >= 0 && !realtime_path.empty();
    }

    bool hasRealtimeTicket(
        std::chrono::system_clock::time_point now = std::chrono::system_clock::now()) const
    {
        return hasRuntimeBinding() && !ws_ticket.empty() && ws_ticket_expires_at > now;
    }

    void clearRealtimeTicket()
    {
        ws_ticket.clear();
        ws_ticket_expires_at = {};
    }

    void clear()
    {
        world_id.clear();
        scene_package_id.clear();
        room_key = "main";
        world_instance_id.clear();
        session_id.clear();
        runtime_epoch = 0;
        clearRealtimeTicket();
        realtime_path.clear();
        checkpoint = {};
    }
};

} // namespace hybridworld
