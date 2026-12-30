/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

#include "inrealm_companion_bridge.h"
#include "inrealm_companion_sl_adapter.h"
#include "llerror.h"

#include <boost/json.hpp>

#include <cmath>
#include <utility>

namespace inrealm::companion
{
namespace
{
constexpr std::size_t MAX_MESSAGE_BYTES = 16 * 1024;

bool number(const boost::json::object& object, const char* key, double& value)
{
    const auto* item = object.if_contains(key);
    if (!item || !item->is_number())
    {
        return false;
    }
    value = item->to_number<double>();
    return std::isfinite(value);
}

bool boolean(const boost::json::object& object, const char* key)
{
    const auto* item = object.if_contains(key);
    return item && item->is_bool();
}

bool stringField(
    const boost::json::object& object,
    const char* key,
    std::size_t max_bytes,
    bool non_empty = false)
{
    const auto* item = object.if_contains(key);
    if (!item || !item->is_string())
    {
        return false;
    }
    const auto& value = item->as_string();
    return (!non_empty || !value.empty()) && value.size() <= max_bytes;
}

bool valid(std::string_view type, const boost::json::value& payload)
{
    if (!payload.is_object())
    {
        return false;
    }

    const auto& object = payload.as_object();
    double x{}, y{}, z{};

    if (type == "move")
    {
        return number(object, "x", x) && number(object, "y", y)
            && policy::isValidMove(x, y)
            && boolean(object, "run") && boolean(object, "fly")
            && boolean(object, "stand_up");
    }

    if (type == "camera")
    {
        return number(object, "delta_yaw", x)
            && number(object, "delta_pitch", y)
            && number(object, "delta_zoom", z)
            && policy::isValidCamera(x, y, z)
            && boolean(object, "toggle_mouselook");
    }

    if (type == "tap_pick")
    {
        return number(object, "u", x) && number(object, "v", y)
            && policy::isValidTapPick(x, y);
    }

    if (type == "object_action")
    {
        if (!stringField(object, "object_id", policy::kMaxObjectIdBytes, true)
            || !stringField(object, "action", 16, true))
        {
            return false;
        }
        const auto& object_id = object.at("object_id").as_string();
        const auto& action = object.at("action").as_string();
        return policy::isValidObjectActionText(
            std::string_view(object_id.c_str(), object_id.size()),
            std::string_view(action.c_str(), action.size()));
    }

    if (type == "send_chat")
    {
        if (!stringField(object, "channel", policy::kMaxChannelBytes)
            || !stringField(object, "target_id", policy::kMaxTargetIdBytes)
            || !stringField(object, "text", policy::kMaxChatBytes, true))
        {
            return false;
        }
        const auto& channel = object.at("channel").as_string();
        const auto& target_id = object.at("target_id").as_string();
        const auto& text = object.at("text").as_string();
        return policy::isValidSendChat(
            std::string_view(channel.c_str(), channel.size()),
            std::string_view(target_id.c_str(), target_id.size()),
            std::string_view(text.c_str(), text.size()));
    }

    if (type == "set_quality")
    {
        if (!stringField(object, "preset", 16, true))
        {
            return false;
        }
        const auto& preset = object.at("preset").as_string();
        return policy::isValidQualityPreset(std::string_view(preset.c_str(), preset.size()));
    }

    if (type == "reset_viewport" || type == "request_friends")
    {
        return true;
    }

    if (type == "set_viewport")
    {
        const auto* width = object.if_contains("width");
        const auto* height = object.if_contains("height");
        if (!width || !height || !width->is_int64() || !height->is_int64())
        {
            return false;
        }
        const auto w = width->as_int64();
        const auto h = height->as_int64();
        if (w < 0 || h < 0 || w > 1920 || h > 1920)
        {
            return false;
        }
        return policy::isValidMobileViewport(static_cast<int>(w), static_cast<int>(h));
    }

    // Unknown command types are never forwarded to the Viewer adapter.
    return false;
}
} // namespace

InRealmCompanionBridge::InRealmCompanionBridge()
{
    handler_ = [](std::string_view type, const boost::json::value& payload)
    {
        InRealmCompanionSlAdapter::handleCommand(type, payload);
    };
}

InRealmCompanionBridge& InRealmCompanionBridge::getInstance()
{
    static InRealmCompanionBridge bridge;
    return bridge;
}

void InRealmCompanionBridge::setTransport(std::unique_ptr<ICompanionTransport> transport)
{
    transport_->stop();
    owned_ = std::move(transport);
    transport_ = owned_ ? owned_.get() : &null_;
    transport_->setCommandHandler([this](auto type, const auto& payload)
    {
        dispatch(type, payload);
    });
}

void InRealmCompanionBridge::setCommandHandler(CommandHandler handler)
{
    handler_ = std::move(handler);
}

bool InRealmCompanionBridge::startTransport(uint16_t port)
{
    return transport_->start(port);
}

void InRealmCompanionBridge::setControlMode(ViewerControlMode m)
{
    if (m == ViewerControlMode::MobileWebStream && mode_ != ViewerControlMode::MobileWebStream)
    {
        InRealmCompanionSlAdapter::beginMobileStream();
    }
    if (m != ViewerControlMode::MobileWebStream)
    {
        // Releasing remote movement keys BEFORE desktop reclaims input prevents
        // stuck walking/running when control is handed back or stream stops.
        InRealmCompanionSlAdapter::releaseAllControls();
        if (mode_ == ViewerControlMode::MobileWebStream)
        {
            InRealmCompanionSlAdapter::endMobileStream();
        }
    }
    mode_ = m;
}

void InRealmCompanionBridge::stopTransport()
{
    // Contract invariant: switch to DesktopLocal BEFORE stopping transport.
    setControlMode(ViewerControlMode::DesktopLocal);
    transport_->stop();
}

void InRealmCompanionBridge::dispatch(
    std::string_view type,
    const boost::json::value& payload)
{
    const bool active = isMobileStreamActive();
    const bool allowed = rate_limiter_.allowNow();
    const bool has_handler = static_cast<bool>(handler_);
    const bool ok = valid(type, payload);
    if (active && allowed && has_handler && ok)
    {
        if (type != "move")
        {
            LL_INFOS("InRealmCompanion") << "Dispatching command: " << type << LL_ENDL;
        }
        handler_(type, payload);
    }
    else
    {
        LL_WARNS("InRealmCompanion") << "Dropped command '" << type
            << "' active=" << active << " rate_ok=" << allowed
            << " handler=" << has_handler << " valid=" << ok << LL_ENDL;
    }
}

std::string InRealmCompanionBridge::serializeMessage(
    std::string_view type,
    const boost::json::value& payload)
{
    return boost::json::serialize(boost::json::object{
        {"v", 1}, {"type", std::string(type)}, {"payload", payload}
    });
}

bool InRealmCompanionBridge::parseMessage(
    std::string_view wire,
    std::string& type,
    boost::json::value& payload)
{
    if (wire.empty() || wire.size() > MAX_MESSAGE_BYTES)
    {
        return false;
    }

    try
    {
        const auto message = boost::json::parse(wire);
        if (!message.is_object())
        {
            return false;
        }

        const auto& object = message.as_object();
        const auto* version = object.if_contains("v");
        const auto* message_type = object.if_contains("type");
        const auto* message_payload = object.if_contains("payload");

        if (!version || !version->is_int64() || version->as_int64() != 1
            || !message_type || !message_type->is_string()
            || message_type->as_string().empty()
            || message_type->as_string().size() > 32
            || !message_payload)
        {
            return false;
        }

        type = message_type->as_string().c_str();
        payload = *message_payload;
        return true;
    }
    catch (...)
    {
        return false;
    }
}

bool InRealmCompanionBridge::handleIncomingJson(std::string_view wire)
{
    std::string type;
    boost::json::value payload;
    if (!parseMessage(wire, type, payload) || !valid(type, payload))
    {
        return false;
    }

    dispatch(type, payload);
    return true;
}

void InRealmCompanionBridge::send(
    std::string_view type,
    const boost::json::value& payload)
{
    if (isMobileStreamActive())
    {
        transport_->sendJson(serializeMessage(type, payload));
    }
}

void InRealmCompanionBridge::onMove(const MobileMoveCommand& command)
{
    dispatch("move", {{"x", command.x}, {"y", command.y},
        {"run", command.run}, {"fly", command.fly}, {"stand_up", command.stand_up}});
}

void InRealmCompanionBridge::onCamera(const MobileCameraCommand& command)
{
    dispatch("camera", {{"delta_yaw", command.delta_yaw},
        {"delta_pitch", command.delta_pitch}, {"delta_zoom", command.delta_zoom},
        {"toggle_mouselook", command.toggle_mouselook}});
}

void InRealmCompanionBridge::onTapPick(const MobileTapPickCommand& command)
{
    dispatch("tap_pick", {{"u", command.u}, {"v", command.v}});
}

void InRealmCompanionBridge::onObjectAction(const MobileObjectActionCommand& command)
{
    dispatch("object_action", {{"object_id", command.object_id}, {"action", command.action}});
}

void InRealmCompanionBridge::onSendChat(const MobileChatSendCommand& command)
{
    dispatch("send_chat", {{"channel", command.channel},
        {"target_id", command.target_id}, {"text", command.text}});
}

void InRealmCompanionBridge::onSetQuality(StreamQualityPreset preset)
{
    dispatch("set_quality", {{"preset", toString(preset)}});
}

void InRealmCompanionBridge::pushWorldState(const CompanionWorldState& state)
{
    if (mode_ != ViewerControlMode::MobileWebStream) return;
    send("world_state", {{"region", state.region}, {"parcel", state.parcel},
        {"inrealm_active", state.inrealm_active}, {"user_mode", state.user_mode},
        {"audio_stream_url", state.audio_stream_url}});
}

void InRealmCompanionBridge::pushAvatarState(bool sitting, bool mouselook)
{
    if (mode_ != ViewerControlMode::MobileWebStream) return;
    send("world_state", {{"sitting", sitting}, {"mouselook", mouselook}});
}

void InRealmCompanionBridge::pushChatEvent(const CompanionChatEvent& event)
{
    if (mode_ != ViewerControlMode::MobileWebStream) return;
    send("chat", {{"channel", event.channel}, {"sender_id", event.sender_id},
        {"sender_name", event.sender_name}, {"text", event.text}, {"ts", event.ts}});
}

void InRealmCompanionBridge::pushRadarSnapshot(const std::vector<CompanionRadarEntry>& entries)
{
    if (mode_ != ViewerControlMode::MobileWebStream) return;
    boost::json::array array;
    for (const auto& entry : entries)
    {
        array.push_back({{"avatar_id", entry.avatar_id}, {"name", entry.name},
            {"pos", boost::json::array{entry.pos[0], entry.pos[1], entry.pos[2]}},
            {"distance", entry.distance}});
    }
    send("radar", {{"entries", array}});
}

void InRealmCompanionBridge::pushPickResult(const CompanionPickResult& result)
{
    if (mode_ != ViewerControlMode::MobileWebStream) return;
    boost::json::array actions;
    for (const auto& action : result.actions) actions.push_back(boost::json::value(action));
    send("pick_result", {{"object_id", result.object_id},
        {"name", result.name}, {"actions", actions}});
}

void InRealmCompanionBridge::pushFriendsList(const boost::json::array& friends)
{
    if (mode_ != ViewerControlMode::MobileWebStream) return;
    send("friends_list", {{"friends", friends}});
}
} // namespace inrealm::companion
