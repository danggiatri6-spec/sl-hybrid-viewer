/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

#include "../../llviewerprecompiledheaders.h"
#include "inrealm_companion_sl_adapter.h"
#include "inrealm_companion_bridge.h"
#include "inrealm_companion_control_policy.h"
#include "../../llagent.h"
#include "../../llagentcamera.h"
#include "../../llviewerwindow.h"
#include "../../llviewerobject.h"
#include "../../llviewerobjectlist.h"
#include "../../llviewerregion.h"
#include "../../lltoolgrab.h"
#if __has_include("rlvactions.h")
#include "rlvactions.h"
#define INREALM_HAVE_RLVA 1
#endif
#include "llvolume.h"
#include "llchat.h"
#include "lltimer.h"
#include "v3math.h"
#include "message.h"
#include "indra_constants.h"

// Defined in indra/newview/llfloaterimnearbychat.cpp.
void send_chat_from_viewer(const std::string& utf8_out_text, EChatType type, S32 channel);

namespace
{
constexpr U32 kRemoteMoveFlags =
    AGENT_CONTROL_AT_POS | AGENT_CONTROL_AT_NEG
    | AGENT_CONTROL_LEFT_POS | AGENT_CONTROL_LEFT_NEG
    | AGENT_CONTROL_FAST_AT | AGENT_CONTROL_FAST_LEFT;

// Watchdog: if touch commands stop arriving without a neutral release frame
// (browser backgrounded, mobile network drop), stop avatar within 0.6s.
constexpr double kMoveDeadmanSeconds = 0.6;
static double s_last_move_activity_seconds = 0.0;
static bool s_remote_move_active = false;
static bool s_saved_mobile_window_size = false;
static S32 s_saved_window_width = 0;
static S32 s_saved_window_height = 0;
static bool s_saved_ui_visibility = true;
static bool s_saved_hide_ui_controls = false;
static ECameraMode s_saved_camera_mode = CAMERA_MODE_THIRD_PERSON;

void clearRemoteMovementFlags()
{
    gAgent.clearControlFlags(kRemoteMoveFlags);
    gAgentCamera.setAtKey(0);
    gAgentCamera.setLeftKey(0);
    s_remote_move_active = false;
}

bool resolveTargetObject(const std::string& object_id, LLViewerObject** out)
{
    if (!out || object_id.empty())
    {
        return false;
    }
    const LLUUID id(object_id);
    if (id.isNull())
    {
        return false;
    }
    LLViewerObject* obj = gObjectList.findObject(id);
    if (!obj)
    {
        return false;
    }
    *out = obj;
    return true;
}
}
#include "../../llagent.h"
#include "../../llagentcamera.h"
#include "../../llviewerwindow.h"
#include "../../llviewerobject.h"
#include "llfloaterreg.h"
#include "llfloater.h"
#include <algorithm>
#include <cmath>
namespace inrealm::companion
{
namespace
{
bool number(const boost::json::object& o, const char* k, F32& v)
{
    auto p=o.if_contains(k); if(!p||!p->is_number()) return false;
    const double n=p->to_number<double>(); if(!std::isfinite(n)) return false;
    v=static_cast<F32>(n); return true;
}
bool boolean(const boost::json::object& o,const char* k,bool& v)
{ auto p=o.if_contains(k); if(!p||!p->is_bool()) return false; v=p->as_bool(); return true; }
std::string stringValue(const boost::json::object& o,const char* k)
{ auto p=o.if_contains(k); return p&&p->is_string()?std::string(p->as_string().c_str()):std::string(); }
}
void InRealmCompanionSlAdapter::beginMobileStream()
{
    if (!gViewerWindow || !gViewerWindow->getWindow() || s_saved_mobile_window_size)
    {
        return;
    }
    LLCoordWindow size;
    if (gViewerWindow->getWindow()->getSize(&size))
    {
        s_saved_window_width = size.mX;
        s_saved_window_height = size.mY;
        s_saved_mobile_window_size = size.mX > 0 && size.mY > 0;
        s_saved_ui_visibility = gViewerWindow->getUIVisibility();
        s_saved_hide_ui_controls = gSavedSettings.getBOOL("HideUIControls");
        s_saved_camera_mode = gAgentCamera.getCameraMode();
    }
}

void InRealmCompanionSlAdapter::restoreMobileViewport()
{
    if (!s_saved_mobile_window_size)
    {
        return;
    }
    if (gViewerWindow && gViewerWindow->getWindow())
    {
        LLCoordWindow size;
        size.mX = s_saved_window_width;
        size.mY = s_saved_window_height;
        if (!gViewerWindow->getWindow()->setSize(size))
        {
            LL_WARNS("InRealmStream") << "Unable to restore the saved desktop Viewer window size." << LL_ENDL;
        }
        gViewerWindow->setUIVisibility(s_saved_ui_visibility);
        gSavedSettings.setBOOL("HideUIControls", s_saved_hide_ui_controls);
        switch (s_saved_camera_mode)
        {
            case CAMERA_MODE_MOUSELOOK:
                gAgentCamera.changeCameraToMouselook();
                break;
            case CAMERA_MODE_CUSTOMIZE_AVATAR:
                gAgentCamera.changeCameraToCustomizeAvatar();
                break;
            case CAMERA_MODE_FOLLOW:
                gAgentCamera.changeCameraToFollow();
                break;
            case CAMERA_MODE_THIRD_PERSON:
            default:
                gAgentCamera.changeCameraToThirdPerson();
                break;
        }
    }
}

void InRealmCompanionSlAdapter::endMobileStream()
{
    restoreMobileViewport();
    s_saved_mobile_window_size = false;
}

void InRealmCompanionSlAdapter::applyMobileViewport(int width, int height)
{
    if (!gViewerWindow || !gViewerWindow->getWindow()
        || !policy::isValidMobileViewport(width, height))
    {
        return;
    }
    if (!s_saved_mobile_window_size)
    {
        beginMobileStream();
    }
    if (!s_saved_mobile_window_size)
    {
        return;
    }
    // The mobile page supplies its own touch/chat controls. Hide desktop
    // menus, toolbars and floaters so the captured HWND contains the world view.
    gViewerWindow->setUIVisibility(false);
    gSavedSettings.setBOOL("HideUIControls", true);
    LLCoordWindow size;
    size.mX = width;
    size.mY = height;
    if (!gViewerWindow->getWindow()->setSize(size))
    {
        LL_WARNS("InRealmStream") << "Native Viewer rejected mobile viewport "
            << width << "x" << height << "; Sidecar will retain aspect-preserving crop." << LL_ENDL;
    }
}

void InRealmCompanionSlAdapter::handleCommand(std::string_view t,const boost::json::value& p)
{
    if(!InRealmCompanionBridge::getInstance().isMobileStreamActive()
        || !p.is_object() || !gAgent.getRegion() || gAgent.getID().isNull())
    {
        return;
    }
    const auto& o=p.as_object();
    if(t=="move") { MobileMoveCommand c; F32 x=0,y=0; if(!number(o,"x",x)||!number(o,"y",y)||!boolean(o,"run",c.run)||!boolean(o,"fly",c.fly)||!boolean(o,"stand_up",c.stand_up))return; c.x=x;c.y=y;applyMove(c); }
    else if(t=="camera") { MobileCameraCommand c; if(!number(o,"delta_yaw",c.delta_yaw)||!number(o,"delta_pitch",c.delta_pitch)||!number(o,"delta_zoom",c.delta_zoom)||!boolean(o,"toggle_mouselook",c.toggle_mouselook))return;applyCamera(c); }
    else if(t=="tap_pick") { MobileTapPickCommand c; if(!number(o,"u",c.u)||!number(o,"v",c.v))return;pick(c); }
    else if(t=="object_action") { MobileObjectActionCommand c{stringValue(o,"object_id"),stringValue(o,"action")};performObjectAction(c); }
    else if(t=="send_chat") { MobileChatSendCommand c{stringValue(o,"channel"),stringValue(o,"target_id"),stringValue(o,"text")};sendChat(c); }
    else if(t=="reset_viewport")
    {
        endMobileStream();
    }
    else if(t=="set_viewport")
    {
        const auto* width = o.if_contains("width");
        const auto* height = o.if_contains("height");
        if (!width || !height || !width->is_int64() || !height->is_int64()) return;
        const auto w = width->as_int64();
        const auto h = height->as_int64();
        if (w < 0 || h < 0 || w > 1920 || h > 1920) return;
        applyMobileViewport(static_cast<int>(w), static_cast<int>(h));
    }
}
void InRealmCompanionSlAdapter::applyMove(const MobileMoveCommand& c)
{
    if(!InRealmCompanionBridge::getInstance().isMobileStreamActive())
    {
        releaseAllControls();
        return;
    }
    // Every touch frame re-asserts the full directional state (never accumulates
    // un-released AT_POS/LEFT_NEG flags from previous frames).
    clearRemoteMovementFlags();

    if(c.stand_up)
    {
        s_last_move_activity_seconds = 0.0;
        if(gAgent.getFlying()) gAgent.setFlying(false);
        gAgent.standUp();
        return;
    }

    if(c.fly && !gAgent.getFlying())
    {
        gAgent.setFlying(true);
    }
    // Note: an ordinary stick frame with fly=false does NOT force-land a flying avatar;
    // landing is explicit via stand_up.

    if(gAgent.isMovementLocked())
    {
        s_last_move_activity_seconds = 0.0;
        return;
    }

    const bool forward_pos = c.y > 0.15f;
    const bool forward_neg = c.y < -0.15f;
    const bool right_pos = c.x > 0.15f; // right = negative Left control axis
    const bool left_pos = c.x < -0.15f;

    U32 flags = 0;
    if(forward_pos) flags |= AGENT_CONTROL_AT_POS;
    if(forward_neg) flags |= AGENT_CONTROL_AT_NEG;
    if(right_pos) flags |= AGENT_CONTROL_LEFT_NEG;
    if(left_pos) flags |= AGENT_CONTROL_LEFT_POS;
    if((forward_pos || forward_neg) && c.run) flags |= AGENT_CONTROL_FAST_AT;
    if((left_pos || right_pos) && c.run) flags |= AGENT_CONTROL_FAST_LEFT;

    if(flags != 0)
    {
        gAgent.setControlFlags(flags);
        gAgentCamera.setAtKey(forward_pos ? 1 : (forward_neg ? -1 : 0));
        gAgentCamera.setLeftKey(right_pos ? -1 : (left_pos ? 1 : 0));
        s_last_move_activity_seconds = LLTimer::getTotalSeconds();
        s_remote_move_active = true;
    }
    else
    {
        s_last_move_activity_seconds = 0.0;
    }
}
void InRealmCompanionSlAdapter::applyCamera(const MobileCameraCommand& c)
{
    if(!InRealmCompanionBridge::getInstance().isMobileStreamActive()) return;
    if(c.toggle_mouselook) { if(gAgentCamera.cameraMouselook())gAgentCamera.changeCameraToThirdPerson();else gAgentCamera.changeCameraToMouselook(); }
    gAgent.moveYaw(c.delta_yaw,false); gAgent.movePitch(c.delta_pitch);
    gAgentCamera.mTargetCameraDistance=llclamp(gAgentCamera.mTargetCameraDistance-c.delta_zoom,0.5f,20.f);
}
void InRealmCompanionSlAdapter::pick(const MobileTapPickCommand& c)
{
    if(!InRealmCompanionBridge::getInstance().isMobileStreamActive()||!gViewerWindow)return;
    const S32 w=gViewerWindow->getWindowWidthRaw();
    const S32 h=gViewerWindow->getWindowHeightRaw();
    if(w<=0||h<=0)return;
    const S32 x=llclamp(static_cast<S32>(c.u*w),0,w-1);
    // Client v is measured from the top of video content; LL pick y is from bottom.
    const S32 y=llclamp(static_cast<S32>((1.0f-c.v)*h),0,h-1);
    LLPickInfo info=gViewerWindow->pickImmediate(x,y,true,true,false,true,false);
    // Never advertise remote pay: touch/sit only.
    if(info.isValid()&&info.getObject()) { CompanionPickResult result;result.object_id=info.getObjectID().asString();result.name=info.getObject()->getName();result.actions={"touch","sit"};InRealmCompanionBridge::getInstance().pushPickResult(result); }
}
void InRealmCompanionSlAdapter::performObjectAction(const MobileObjectActionCommand& c)
{
    if(!InRealmCompanionBridge::getInstance().isMobileStreamActive()) return;
    // Remote mobile control can NEVER trigger L$ payment / buy / delete / build.
    if(c.action!="touch" && c.action!="sit") return;
    if(c.action=="touch")
    {
        // Only touch the object that was picked/targeted by id (no click-on-behalf-of pay dialogs).
        LLViewerObject* objectp=nullptr;
        if(!resolveTargetObject(c.object_id,&objectp)) return;
        if(objectp->getPCode()==LL_PCODE_VOLUME)
        {
#ifdef INREALM_HAVE_RLVA
            if((!RlvActions::isRlvEnabled()) || RlvActions::canTouch(objectp))
#else
            if(true)
#endif
            {
                LLPickInfo pick;
                send_ObjectGrab_message(objectp, pick, LLVector3::zero);
                send_ObjectDeGrab_message(objectp, pick);
            }
        }
        return;
    }
    // action == "sit"
    {
        LLViewerObject* object=nullptr;
        if(!resolveTargetObject(c.object_id,&object)) return;
        if(object->getPCode() != LL_PCODE_VOLUME) return;
#ifdef INREALM_HAVE_RLVA
        if(!RlvActions::canSit(object)) return;
#endif
        LLMessageSystem* msg = gMessageSystem;
        if(!msg || !object->getRegion()) return;
        msg->newMessageFast(_PREHASH_AgentRequestSit);
        msg->nextBlockFast(_PREHASH_AgentData);
        msg->addUUIDFast(_PREHASH_AgentID, gAgent.getID());
        msg->addUUIDFast(_PREHASH_SessionID, gAgent.getSessionID());
        msg->nextBlockFast(_PREHASH_TargetObject);
        msg->addUUIDFast(_PREHASH_TargetID, object->mID);
        msg->addVector3Fast(_PREHASH_Offset, LLVector3::zero);
        object->getRegion()->sendReliableMessage();
    }
}
void InRealmCompanionSlAdapter::sendChat(const MobileChatSendCommand& c)
{
    if(!InRealmCompanionBridge::getInstance().isMobileStreamActive()) return;
    if(!policy::isValidSendChat(c.channel, c.target_id, c.text)) return;
    // Remote mobile control is limited to public nearby chat (channel 0) only:
    // no arbitrary object/group channels and no IM/private channels.
    if(c.channel != "" && c.channel != "local" && c.channel != "0") return;
    // Fail closed for targeted/private sends until whisper-IM plumbing is verified:
    // never broadcast publicly text that the sender intended for one target.
    if(!c.target_id.empty()) return;
    // Remote chat must never invoke local "/inrealm ..." bridge commands or SL "/channel" parser.
    std::size_t pos = 0;
    while(pos < c.text.size() && (c.text[pos]==' ' || c.text[pos]=='\t')) ++pos;
    if(pos < c.text.size() && c.text[pos]=='/') return;

    S32 channel = 0;
    if(c.channel != "" && c.channel != "local")
    {
        try { channel = std::stoi(c.channel); } catch(...) { return; }
    }
    send_chat_from_viewer(c.text, CHAT_TYPE_NORMAL, channel);
}
void InRealmCompanionSlAdapter::releaseAllControls()
{
    clearRemoteMovementFlags();
    s_last_move_activity_seconds = 0.0;
}
void InRealmCompanionSlAdapter::processFrameTick()
{
    if(!InRealmCompanionBridge::getInstance().isMobileStreamActive())
    {
        if(s_remote_move_active) releaseAllControls();
        return;
    }
    if(s_remote_move_active
        && s_last_move_activity_seconds > 0.0
        && (LLTimer::getTotalSeconds() - s_last_move_activity_seconds) > kMoveDeadmanSeconds)
    {
        releaseAllControls();
    }
}
void InRealmCompanionSlAdapter::refreshConnectionStatus(){}
}
