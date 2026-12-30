/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

// Pure C++17 policy for mobile Companion touch control validation and rate limiting.
// No LL or Boost headers: unit-tested directly with g++ and used by InRealmCompanionBridge.
#pragma once

#include <chrono>
#include <cctype>
#include <cstddef>
#include <string_view>

namespace inrealm::companion::policy
{
constexpr double kMaxMoveAbs = 1.0;
constexpr double kMaxCameraAngleDelta = 1.0;
constexpr double kMaxCameraZoomDelta = 5.0;
constexpr std::size_t kMaxChatBytes = 1024;
constexpr std::size_t kMaxChannelBytes = 32;
constexpr std::size_t kMaxTargetIdBytes = 64;
constexpr std::size_t kMaxObjectIdBytes = 64;

inline bool finiteInRange(double value, double low, double high)
{
    // std::isfinite guard via self-comparison and bounds: NaN fails every comparison.
    if (!(value == value) || value > 1e300 || value < -1e300)
    {
        return false;
    }
    return value >= low && value <= high;
}

inline bool isValidMove(double x, double y)
{
    return finiteInRange(x, -kMaxMoveAbs, kMaxMoveAbs)
        && finiteInRange(y, -kMaxMoveAbs, kMaxMoveAbs);
}

inline bool isValidCamera(double delta_yaw, double delta_pitch, double delta_zoom)
{
    return finiteInRange(delta_yaw, -kMaxCameraAngleDelta, kMaxCameraAngleDelta)
        && finiteInRange(delta_pitch, -kMaxCameraAngleDelta, kMaxCameraAngleDelta)
        && finiteInRange(delta_zoom, -kMaxCameraZoomDelta, kMaxCameraZoomDelta);
}

inline bool isValidTapPick(double u, double v)
{
    return finiteInRange(u, 0.0, 1.0) && finiteInRange(v, 0.0, 1.0);
}

inline bool isSafeIdentifier(std::string_view value, std::size_t max_bytes, bool allow_empty)
{
    if (value.empty())
    {
        return allow_empty;
    }
    if (value.size() > max_bytes)
    {
        return false;
    }
    for (const char c : value)
    {
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-'))
        {
            return false;
        }
    }
    return true;
}

inline bool isValidChatChannel(std::string_view channel)
{
    if (channel.empty() || channel == "local" || channel == "im")
    {
        return true;
    }
    std::size_t pos = 0;
    if (channel[0] == '-')
    {
        if (channel.size() == 1)
        {
            return false;
        }
        pos = 1;
    }
    std::size_t digits = 0;
    for (; pos < channel.size(); ++pos)
    {
        if (channel[pos] < '0' || channel[pos] > '9')
        {
            return false;
        }
        if (++digits > 9)
        {
            return false;
        }
    }
    return true;
}

inline bool isValidChatText(std::string_view text)
{
    if (text.empty() || text.size() > kMaxChatBytes)
    {
        return false;
    }
    bool non_space = false;
    for (const unsigned char c : text)
    {
        if (c == 0 || c == '\r' || c == '\n')
        {
            return false;
        }
        if (c > ' ' || (c >= 0x80))
        {
            non_space = true;
        }
    }
    return non_space;
}

inline bool isValidSendChat(std::string_view channel, std::string_view target_id, std::string_view text)
{
    if (channel.size() > kMaxChannelBytes || target_id.size() > kMaxTargetIdBytes)
    {
        return false;
    }
    return isValidChatChannel(channel)
        && isSafeIdentifier(target_id, kMaxTargetIdBytes, true)
        && isValidChatText(text);
}

inline bool isValidObjectActionText(std::string_view object_id, std::string_view action)
{
    if (!isSafeIdentifier(object_id, kMaxObjectIdBytes, false))
    {
        return false;
    }
    // Protocol allows pay parsing for bridge compatibility, but remote mobile
    // control (Gateway) and SL adapter both block payment without confirmation.
    return action == "touch" || action == "sit" || action == "pay";
}

inline bool isValidQualityPreset(std::string_view preset)
{
    return preset == "480p24" || preset == "540p30" || preset == "720p30"
        || preset == "portrait480p24" || preset == "portrait720p30" || preset == "idle5";
}

inline bool isValidViewMode(std::string_view mode)
{
    return mode == "video" || mode == "voice_only" || mode == "text_only";
}

inline bool isValidMobileViewport(int width, int height)
{
    return width >= 320 && width <= 1920 && height >= 180 && height <= 1920
        && (width % 2) == 0 && (height % 2) == 0;
}

inline bool isValidLoopbackToken(std::string_view token)
{
    if (token.size() < 16 || token.size() > 256)
    {
        return false;
    }
    for (const unsigned char c : token)
    {
        if (c <= 0x20 || c >= 0x7f)
        {
            return false;
        }
    }
    return true;
}

class ControlRateLimiter
{
public:
    explicit ControlRateLimiter(double rate_per_sec = 60.0, double burst = 120.0)
        : rate_(rate_per_sec > 0.0 ? rate_per_sec : 1.0), burst_(burst > 1.0 ? burst : 1.0),
          tokens_(burst > 1.0 ? burst : 1.0), last_seconds_(-1.0)
    {
    }

    bool allowAt(double now_seconds)
    {
        if (last_seconds_ < 0.0 || now_seconds < last_seconds_)
        {
            last_seconds_ = now_seconds;
        }
        else
        {
            const double elapsed = now_seconds - last_seconds_;
            last_seconds_ = now_seconds;
            tokens_ += elapsed * rate_;
            if (tokens_ > burst_)
            {
                tokens_ = burst_;
            }
        }
        if (tokens_ < 1.0)
        {
            return false;
        }
        tokens_ -= 1.0;
        return true;
    }

    bool allowNow()
    {
        using clock = std::chrono::steady_clock;
        const double now = std::chrono::duration<double>(clock::now().time_since_epoch()).count();
        return allowAt(now);
    }

private:
    double rate_;
    double burst_;
    double tokens_;
    double last_seconds_;
};
} // namespace inrealm::companion::policy
