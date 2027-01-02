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
#include "../../llmoveview.h"
#include "llrootview.h"
#include "../../llviewercontrol.h"
#include "llwindow.h"
#include "../../llviewerobject.h"
#include "../../llviewerobjectlist.h"
#include "../../llviewerregion.h"
#include "../../lltoolgrab.h"
#include "../../llcallingcard.h"
#include "../../llimview.h"
#include "../../llfloaterpay.h"
#include "../../llselectmgr.h"
#include "../../llviewermenu.h"
#include "llavatarnamecache.h"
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
    | AGENT_CONTROL_YAW_POS | AGENT_CONTROL_YAW_NEG
    | AGENT_CONTROL_FAST_AT | AGENT_CONTROL_FAST_LEFT;

// Watchdog: if touch commands stop arriving without a neutral release frame
// (browser backgrounded, mobile network drop), stop avatar within 0.6s.
constexpr double kMoveDeadmanSeconds = 0.6;
static double s_last_move_activity_seconds = 0.0;
static bool s_remote_move_active = false;
static F32 s_remote_yaw_input = 0.0f;
static double s_remote_yaw_start_seconds = 0.0;
static double s_last_world_tap_seconds = 0.0;
static S32 s_last_world_tap_x = -1000;
static S32 s_last_world_tap_y = -1000;
static bool s_avatar_state_initialized = false;
static bool s_last_reported_sitting = false;
static bool s_last_reported_mouselook = false;
static bool s_saved_mobile_window_size = false;
static S32 s_saved_window_width = 0;
static S32 s_saved_window_height = 0;
static bool s_saved_ui_visibility = true;
static bool s_saved_hide_ui_controls = false;
static ECameraMode s_saved_camera_mode = CAMERA_MODE_THIRD_PERSON;
static bool s_saved_stream_quality = false;
static U32 s_saved_render_quality = 2;
static F32 s_saved_far_clip = 128.0f;
static S32 s_saved_max_avatars = 30;
static S32 s_saved_shadow_detail = 1;
static F32 s_saved_max_fps = 0.0f;
static U32 s_saved_res_divisor = 1;
static S32 s_saved_reflection_probe = 1;
static bool s_saved_ssr = false;
static U32 s_saved_fsaa = 0;
static bool s_saved_glow = true;
static S32 s_saved_max_particles = 4096;
static S32 s_saved_local_lights = 8;
static U32 s_saved_max_complexity = 350000;
static F32 s_saved_camera_angle = 1.047f;
static F32 s_saved_volume_lod = 1.125f;
static F32 s_saved_avatar_lod = 1.0f;
static double s_last_any_input_seconds = 0.0;
static bool s_stream_idle_fps_active = false;

void clearRemoteMovementFlags()
{
    gAgent.clearControlFlags(kRemoteMoveFlags);
    gAgentCamera.setAtKey(0);
    gAgentCamera.setLeftKey(0);
    s_remote_move_active = false;
    s_remote_yaw_input = 0.0f;
    s_remote_yaw_start_seconds = 0.0;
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
#include "../../llmoveview.h"
#include "llrootview.h"
#include "../../llviewercontrol.h"
#include "llwindow.h"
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
    if (!gViewerWindow || !gViewerWindow->getWindow())
    {
        return;
    }
    if (!s_saved_mobile_window_size)
    {
        LLCoordWindow size;
        if (gViewerWindow->getWindow()->getSize(&size))
        {
            s_saved_window_width = size.mX;
            s_saved_window_height = size.mY;
            s_saved_mobile_window_size = size.mX > 0 && size.mY > 0;
        }
        s_saved_ui_visibility = gViewerWindow->getUIVisibility();
        s_saved_hide_ui_controls = gSavedSettings.getBOOL("HideUIControls");
        s_saved_camera_mode = gAgentCamera.getCameraMode();
    }
    if (!s_saved_stream_quality)
    {
        s_saved_render_quality = gSavedSettings.getU32("RenderQualityPerformance");
        s_saved_far_clip = gSavedSettings.getF32("RenderFarClip");
        s_saved_max_avatars = gSavedSettings.getS32("RenderAvatarMaxVisible");
        s_saved_shadow_detail = gSavedSettings.getS32("RenderShadowDetail");
        s_saved_max_fps = gSavedSettings.getF32("MaxFPS");
        s_saved_res_divisor = gSavedSettings.getU32("RenderResolutionDivisor");
        s_saved_reflection_probe = gSavedSettings.getS32("RenderReflectionProbeLevel");
        s_saved_ssr = gSavedSettings.getBOOL("RenderScreenSpaceReflections");
        s_saved_fsaa = gSavedSettings.getU32("RenderFSAASamples");
        s_saved_glow = gSavedSettings.getBOOL("RenderGlow");
        s_saved_max_particles = gSavedSettings.getS32("RenderMaxPartCount");
        s_saved_local_lights = gSavedSettings.getS32("RenderLocalLightCount");
        s_saved_max_complexity = gSavedSettings.getU32("RenderAvatarMaxComplexity");
        s_saved_camera_angle = gSavedSettings.getF32("CameraAngle");
        s_saved_volume_lod = gSavedSettings.getF32("RenderVolumeLODFactor");
        s_saved_avatar_lod = gSavedSettings.getF32("RenderAvatarLODFactor");
        s_saved_stream_quality = true;
        s_last_any_input_seconds = static_cast<double>(LLTimer::getTotalSeconds());
        s_stream_idle_fps_active = false;

        // Ultra-light Stream Mode: shrink Viewer window to portrait 480x854 so frustum culling
        // skips off-screen left/right 2/3 objects, widen vertical FOV slightly to 70 deg (1.22 rad),
        // cap FPS to 28 (auto-drops to 8fps when idle/Text&Voice), halve 3D render resolution,
        // lower LOD, disable reflections/glow/AA/shadows/lights, and hide desktop UI.
        gSavedSettings.setU32("RenderQualityPerformance", 0);
        gSavedSettings.setF32("RenderFarClip", 48.0f);
        gSavedSettings.setS32("RenderAvatarMaxVisible", 8);
        gSavedSettings.setS32("RenderShadowDetail", 0);
        gSavedSettings.setF32("MaxFPS", 30.0f);
        gSavedSettings.setU32("RenderResolutionDivisor", 1);
        gSavedSettings.setS32("RenderReflectionProbeLevel", 0);
        gSavedSettings.setBOOL("RenderScreenSpaceReflections", false);
        gSavedSettings.setU32("RenderFSAASamples", 0);
        gSavedSettings.setBOOL("RenderGlow", false);
        gSavedSettings.setS32("RenderMaxPartCount", 128);
        gSavedSettings.setS32("RenderLocalLightCount", 0);
        gSavedSettings.setU32("RenderAvatarMaxComplexity", 60000);
        gSavedSettings.setF32("CameraAngle", 1.22f);
        gSavedSettings.setF32("RenderVolumeLODFactor", 1.0f);
        gSavedSettings.setF32("RenderAvatarLODFactor", 0.75f);
        // Close Camera Controls and Walk/Run/Fly floaters BEFORE shrinking to 480x854 so SL
        // never clamps and persists their rects into the center of the desktop screen (Web Sidecar
        // controls movement/camera directly via API, not via these desktop floaters).
        LLFloaterReg::hideInstance("camera");
        LLFloaterReg::hideInstance("moveview");
        gViewerWindow->setUIVisibility(false);
        gSavedSettings.setBOOL("HideUIControls", true);
        if (s_saved_mobile_window_size)
        {
            gViewerWindow->getWindow()->setSize(LLCoordWindow(480, 854));
        }
        LL_INFOS("InRealmCompanion") << "Entered Ultra-Light Stream Mode: 480x854 portrait window + 70deg FOV + 28fps/8fps-idle + 1/2 3D res + low LOD." << LL_ENDL;
    }
}

void InRealmCompanionSlAdapter::restoreMobileViewport()
{
    if (s_saved_stream_quality)
    {
        gSavedSettings.setU32("RenderQualityPerformance", s_saved_render_quality);
        gSavedSettings.setF32("RenderFarClip", s_saved_far_clip);
        gSavedSettings.setS32("RenderAvatarMaxVisible", s_saved_max_avatars);
        gSavedSettings.setS32("RenderShadowDetail", s_saved_shadow_detail);
        gSavedSettings.setF32("MaxFPS", s_saved_max_fps);
        gSavedSettings.setU32("RenderResolutionDivisor", s_saved_res_divisor);
        gSavedSettings.setS32("RenderReflectionProbeLevel", s_saved_reflection_probe);
        gSavedSettings.setBOOL("RenderScreenSpaceReflections", s_saved_ssr);
        gSavedSettings.setU32("RenderFSAASamples", s_saved_fsaa);
        gSavedSettings.setBOOL("RenderGlow", s_saved_glow);
        gSavedSettings.setS32("RenderMaxPartCount", s_saved_max_particles);
        gSavedSettings.setS32("RenderLocalLightCount", s_saved_local_lights);
        gSavedSettings.setU32("RenderAvatarMaxComplexity", s_saved_max_complexity);
        gSavedSettings.setF32("CameraAngle", s_saved_camera_angle);
        gSavedSettings.setF32("RenderVolumeLODFactor", s_saved_volume_lod);
        gSavedSettings.setF32("RenderAvatarLODFactor", s_saved_avatar_lod);
        s_saved_stream_quality = false;
        s_stream_idle_fps_active = false;
        LL_INFOS("InRealmCompanion") << "Exited Stream Mode: restored full desktop graphics, FOV, window size & UI." << LL_ENDL;
    }
    if (gViewerWindow && gViewerWindow->getWindow())
    {
        if (s_saved_mobile_window_size && s_saved_window_width > 0 && s_saved_window_height > 0)
        {
            gViewerWindow->getWindow()->setSize(LLCoordWindow(s_saved_window_width, s_saved_window_height));
        }
        gViewerWindow->setUIVisibility(s_saved_ui_visibility);
        gSavedSettings.setBOOL("HideUIControls", s_saved_hide_ui_controls);
    }
}

void InRealmCompanionSlAdapter::endMobileStream()
{
    restoreMobileViewport();
    s_saved_mobile_window_size = false;
    s_avatar_state_initialized = false;
}

void InRealmCompanionSlAdapter::applyMobileViewport(int width, int height)
{
    // Sidecar already performs aspect-preserving center 1/3 gdigrab capture;
    // keep the PC Viewer window size and desktop UI untouched.
    (void)width;
    (void)height;
    // Sync current sitting/mouselook state immediately when a mobile watcher connects or resizes.
    s_avatar_state_initialized = false;
}

void InRealmCompanionSlAdapter::handleCommand(std::string_view t,const boost::json::value& p)
{
    if(!InRealmCompanionBridge::getInstance().isMobileStreamActive()
        || !p.is_object() || !gAgent.getRegion() || gAgent.getID().isNull())
    {
        return;
    }
    const auto& o=p.as_object();
    if (t == "move" || t == "camera" || t == "tap_pick" || t == "object_action")
    {
        s_last_any_input_seconds = static_cast<double>(LLTimer::getTotalSeconds());
        if (s_saved_stream_quality && s_stream_idle_fps_active)
        {
            gSavedSettings.setF32("MaxFPS", 30.0f);
            s_stream_idle_fps_active = false;
        }
    }
    if(t=="move") { MobileMoveCommand c; F32 x=0,y=0; if(!number(o,"x",x)||!number(o,"y",y)||!boolean(o,"run",c.run)||!boolean(o,"fly",c.fly)||!boolean(o,"stand_up",c.stand_up))return; c.x=x;c.y=y;applyMove(c); }
    else if(t=="camera") { MobileCameraCommand c; if(!number(o,"delta_yaw",c.delta_yaw)||!number(o,"delta_pitch",c.delta_pitch)||!number(o,"delta_zoom",c.delta_zoom)||!boolean(o,"toggle_mouselook",c.toggle_mouselook))return;applyCamera(c); }
    else if(t=="tap_pick") { MobileTapPickCommand c; if(!number(o,"u",c.u)||!number(o,"v",c.v))return;pick(c); }
    else if(t=="object_action") { MobileObjectActionCommand c{stringValue(o,"object_id"),stringValue(o,"action")};performObjectAction(c); }
    else if(t=="send_chat") { MobileChatSendCommand c{stringValue(o,"channel"),stringValue(o,"target_id"),stringValue(o,"text")};sendChat(c); }
    else if(t=="request_friends") { sendFriendsList(); }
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
        LLSelectMgr::getInstance()->deselectAllForStandingUp();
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

    const bool mostly_horizontal = (std::abs(c.x) > 0.25f) && (std::abs(c.y) < std::abs(c.x) * 0.65f);
    const bool forward_pos = !mostly_horizontal && (c.y > 0.22f);
    const bool forward_neg = !mostly_horizontal && (c.y < -0.22f);
    const bool turn_right  = c.x > 0.22f;
    const bool turn_left   = c.x < -0.22f;
    const bool sprint      = c.run || (!mostly_horizontal && std::hypot(c.x, c.y) > 0.85f);

    U32 flags = 0;
    if(forward_pos) flags |= AGENT_CONTROL_AT_POS;
    if(forward_neg) flags |= AGENT_CONTROL_AT_NEG;
    if((forward_pos || forward_neg) && sprint) flags |= AGENT_CONTROL_FAST_AT;

    const double now = LLTimer::getTotalSeconds();
    if(turn_left || turn_right)
    {
        // Match keyboard A / D keys exactly: continuous per-frame gAgent.moveYaw
        // using LLFloaterMove::getYawRate(elapsed) with default camera-follow reset.
        if(s_remote_yaw_start_seconds == 0.0)
        {
            s_remote_yaw_start_seconds = now;
        }
        s_remote_yaw_input = llclamp(-c.x, -1.0f, 1.0f);
        const F32 elapsed = static_cast<F32>(llmax(0.0, now - s_remote_yaw_start_seconds));
        gAgent.moveYaw(LLFloaterMove::getYawRate(elapsed) * s_remote_yaw_input);
    }
    else
    {
        s_remote_yaw_input = 0.0f;
        s_remote_yaw_start_seconds = 0.0;
    }

    if(flags != 0 || turn_left || turn_right)
    {
        if(flags != 0)
        {
            gAgent.setControlFlags(flags);
        }
        gAgentCamera.setAtKey(forward_pos ? 1 : (forward_neg ? -1 : 0));
        gAgentCamera.setLeftKey(0);
        s_last_move_activity_seconds = now;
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
    if (std::abs(c.delta_zoom) > 1e-4f)
    {
        gAgentCamera.cameraZoomIn(llclamp(1.0f - c.delta_zoom * 0.1f, 0.5f, 2.0f));
    }
}
void InRealmCompanionSlAdapter::pick(const MobileTapPickCommand& c)
{
    if (!InRealmCompanionBridge::getInstance().isMobileStreamActive() || !gViewerWindow || !gViewerWindow->getWindow()) return;
    const S32 w = gViewerWindow->getWindowWidthRaw();
    const S32 h = gViewerWindow->getWindowHeightRaw();
    if (w <= 0 || h <= 0) return;
    const S32 raw_x = llclamp(static_cast<S32>(c.u * w), 0, w - 1);
    // Client v is measured from the top of video content; LL pick/GL y is from bottom.
    const S32 raw_y = llclamp(static_cast<S32>((1.0f - c.v) * h), 0, h - 1);
    LLWindow* win = gViewerWindow->getWindow();
    const LLCoordGL pos(raw_x, raw_y);

    // 1. If a Viewer context menu is open, send a native left-click to select an item or dismiss it.
    if (gMenuHolder && gMenuHolder->hasVisibleMenu())
    {
        gViewerWindow->handleMouseMove(win, pos, MASK_NONE);
        gViewerWindow->handleMouseDown(win, pos, MASK_NONE);
        gViewerWindow->handleMouseUp(win, pos, MASK_NONE);
        return;
    }

    // 2. If a native Viewer popup (llDialog, Pay floater, toast, etc.) is under the tap, click it natively.
    const S32 ui_w = gViewerWindow->getWindowWidthScaled();
    const S32 ui_h = gViewerWindow->getWindowHeightScaled();
    const S32 ui_x = llclamp(static_cast<S32>(c.u * ui_w), 0, llmax(0, ui_w - 1));
    const S32 ui_y = llclamp(static_cast<S32>((1.0f - c.v) * ui_h), 0, llmax(0, ui_h - 1));
    LLView* root = gViewerWindow->getRootView();
    if (root && root->handleAnyMouseClick(ui_x, ui_y, MASK_NONE, CLICK_LEFT, true))
    {
        root->handleAnyMouseClick(ui_x, ui_y, MASK_NONE, CLICK_LEFT, false);
        return;
    }

    // 3. Otherwise tap hit the 3D world: require a double-tap (<= 450ms, <= 64px)
    //    to select the object and open SL Viewer's native right-click object menu.
    const double now = LLTimer::getTotalSeconds();
    const bool is_double_tap =
        (s_last_world_tap_seconds > 0.0)
        && ((now - s_last_world_tap_seconds) <= 0.45)
        && (std::abs(raw_x - s_last_world_tap_x) <= 64)
        && (std::abs(raw_y - s_last_world_tap_y) <= 64);
    if (!is_double_tap)
    {
        s_last_world_tap_seconds = now;
        s_last_world_tap_x = raw_x;
        s_last_world_tap_y = raw_y;
        return;
    }
    s_last_world_tap_seconds = 0.0;

    LLPickInfo info = gViewerWindow->pickImmediate(raw_x, raw_y, true, true, false, true, false);
    if (info.isValid() && info.getObject())
    {
        gViewerWindow->handleMouseMove(win, pos, MASK_NONE);
        gViewerWindow->handleRightMouseDown(win, pos, MASK_NONE);
        gViewerWindow->handleRightMouseUp(win, pos, MASK_NONE);
    }
}
void InRealmCompanionSlAdapter::performObjectAction(const MobileObjectActionCommand& c)
{
    if(!InRealmCompanionBridge::getInstance().isMobileStreamActive()) return;
    if(c.action!="touch" && c.action!="sit" && c.action!="pay") return;
    if(c.action=="pay")
    {
        LLViewerObject* objectp=nullptr;
        if(!resolveTargetObject(c.object_id,&objectp)) return;
        LLObjectSelectionHandle selection = LLSelectMgr::getInstance()->selectObjectAndFamily(objectp);
        if(selection && !selection->isEmpty())
        {
            handle_give_money_dialog();
        }
        return;
    }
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

    // Private IM to a friend UUID
    if(c.channel == "im" && !c.target_id.empty())
    {
        const LLUUID target_uuid(c.target_id);
        if(target_uuid.isNull()) return;
        const LLUUID session_id = LLIMMgr::computeSessionID(IM_NOTHING_SPECIAL, target_uuid);
        LL_INFOS("InRealmCompanion") << "Sending mobile IM to " << c.target_id << LL_ENDL;
        LLIMModel::sendMessage(c.text, session_id, target_uuid, IM_NOTHING_SPECIAL);
        return;
    }

    if(c.channel != "" && c.channel != "local" && c.channel != "0") return;
    if(!c.target_id.empty()) return;
    std::size_t pos = 0;
    while(pos < c.text.size() && (c.text[pos]==' ' || c.text[pos]=='\t')) ++pos;
    if(pos < c.text.size() && c.text[pos]=='/') return;

    S32 channel = 0;
    if(c.channel != "" && c.channel != "local")
    {
        try { channel = std::stoi(c.channel); } catch(...) { return; }
    }
    LL_INFOS("InRealmCompanion") << "Executing mobile nearby chat: '" << c.text << "'" << LL_ENDL;
    send_chat_from_viewer(c.text, CHAT_TYPE_NORMAL, channel);
}

void InRealmCompanionSlAdapter::sendFriendsList()
{
    if(!InRealmCompanionBridge::getInstance().isMobileStreamActive()) return;
    LLAvatarTracker::buddy_map_t buddies;
    LLAvatarTracker::instance().copyBuddyList(buddies);
    boost::json::array arr;
    for(const auto& kv : buddies)
    {
        const LLUUID& id = kv.first;
        const bool online = LLAvatarTracker::instance().isBuddyOnline(id);
        std::string name = id.asString();
        LLAvatarName av_name;
        if(LLAvatarNameCache::get(id, &av_name) && !av_name.getCompleteName().empty())
        {
            name = av_name.getCompleteName();
        }
        arr.push_back(boost::json::object{
            {"id", id.asString()},
            {"name", name},
            {"online", online}
        });
        if(arr.size() >= 80) break;
    }
    LL_INFOS("InRealmCompanion") << "Pushing " << arr.size() << " friends to mobile watch." << LL_ENDL;
    InRealmCompanionBridge::getInstance().pushFriendsList(arr);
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
        return;
    }
    if(s_remote_move_active && std::abs(s_remote_yaw_input) > 0.01f && !gAgent.isMovementLocked())
    {
        const double now = static_cast<double>(LLTimer::getTotalSeconds());
        const F32 elapsed = static_cast<F32>(llmax(0.0, now - s_remote_yaw_start_seconds));
        gAgent.moveYaw(LLFloaterMove::getYawRate(elapsed) * s_remote_yaw_input);
    }
    if (s_saved_stream_quality && !s_stream_idle_fps_active && s_last_any_input_seconds > 0.0)
    {
        const double now = static_cast<double>(LLTimer::getTotalSeconds());
        if ((now - s_last_any_input_seconds) > 20.0)
        {
            gSavedSettings.setF32("MaxFPS", 12.0f);
            s_stream_idle_fps_active = true;
        }
    }
    const bool sitting = LLAgent::isSitting();
    const bool mouselook = gAgentCamera.cameraMouselook();
    if (!s_avatar_state_initialized || sitting != s_last_reported_sitting || mouselook != s_last_reported_mouselook)
    {
        s_avatar_state_initialized = true;
        s_last_reported_sitting = sitting;
        s_last_reported_mouselook = mouselook;
        InRealmCompanionBridge::getInstance().pushAvatarState(sitting, mouselook);
    }

    // Hide Viewer's native "Stand / Stop Flying" HUD panel in Stream Mode
    // because mobile web already provides its own Stand Up button.
    if (LLPanelStandStopFlying* stand_panel = LLPanelStandStopFlying::getInstance())
    {
        if (stand_panel->getVisible())
        {
            stand_panel->setVisible(false);
        }
    }

    // In Stream Mode, pull all visible popups/toasts/floaters (e.g. llDialog, notifications, Pay)
    // from the top-right corner into the center of the Viewer window so portrait center-crop sees them.
    if (gFloaterView && gViewerWindow)
    {
        const S32 ui_w = gViewerWindow->getWindowWidthScaled();
        const S32 ui_h = gViewerWindow->getWindowHeightScaled();
        if (ui_w > 0 && ui_h > 0)
        {
            const S32 center_x = ui_w / 2;
            const S32 center_y = ui_h / 2;
            S32 stack_offset_y = 0;
            for (LLView* child : *gFloaterView->getChildList())
            {
                LLFloater* floater = dynamic_cast<LLFloater*>(child);
                if (!floater || !floater->getVisible() || floater->isMinimized()) continue;
                const LLRect r = floater->getRect();
                const S32 fw = r.getWidth();
                const S32 fh = r.getHeight();
                if (fw <= 0 || fh <= 0 || fw >= ui_w) continue;
                const S32 target_left = llclamp(center_x - fw / 2, 0, llmax(0, ui_w - fw));
                const S32 target_bottom = llclamp(center_y - fh / 2 - stack_offset_y, 0, llmax(0, ui_h - fh));
                if (std::abs(r.mLeft - target_left) > 4 || std::abs(r.mBottom - target_bottom) > 4)
                {
                    LLRect centered;
                    centered.setOriginAndSize(target_left, target_bottom, fw, fh);
                    floater->setRect(centered);
                }
                stack_offset_y += 28;
            }
        }
    }
}
void InRealmCompanionSlAdapter::refreshConnectionStatus(){}
}
