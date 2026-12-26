/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

#pragma once
#include <array>
#include <cstdint>
#include <string>
#include <vector>
namespace inrealm::companion {
enum class ViewerControlMode { DesktopLocal, MobileWebStream };
enum class StreamViewMode { Video, VoiceOnly, TextOnly, ChatOnly = VoiceOnly };
inline const char* toString(StreamViewMode m)
{
    switch (m)
    {
        case StreamViewMode::VoiceOnly: return "voice_only";
        case StreamViewMode::TextOnly: return "text_only";
        case StreamViewMode::Video:
        default: return "video";
    }
}
struct MobileViewportSpec { int width{}; int height{}; bool portrait{}; };
enum class StreamQualityPreset { P480_24fps, P540_30fps, P720_30fps, Idle_5fps };
inline const char* toString(StreamQualityPreset p) { switch(p){case StreamQualityPreset::P480_24fps:return "480p24";case StreamQualityPreset::P540_30fps:return "540p30";case StreamQualityPreset::P720_30fps:return "720p30";default:return "idle5";} }
struct MobileMoveCommand { float x{},y{}; bool run{},fly{},stand_up{}; };
struct MobileCameraCommand { float delta_yaw{},delta_pitch{},delta_zoom{}; bool toggle_mouselook{}; };
struct MobileTapPickCommand { float u{},v{}; };
struct MobileObjectActionCommand { std::string object_id,action; };
struct MobileChatSendCommand { std::string channel,target_id,text; };
struct CompanionWorldState { std::string region,parcel; bool inrealm_active{}; std::string user_mode,audio_stream_url; };
struct CompanionChatEvent { std::string channel,sender_id,sender_name,text; int64_t ts{}; };
struct CompanionRadarEntry { std::string avatar_id,name; std::array<float,3> pos{}; float distance{}; };
struct CompanionPickResult { std::string object_id,name; std::vector<std::string> actions; };
}
