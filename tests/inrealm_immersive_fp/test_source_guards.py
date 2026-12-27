#!/usr/bin/env python3
"""Source wiring guards for InRealmImmersiveFP (viewer full build not required)."""
from pathlib import Path
import sys
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[2]
checks = []

def require(cond, msg):
    checks.append((bool(cond), msg))

def read(rel):
    return (ROOT / rel).read_text(errors="replace")

settings = read("indra/newview/app_settings/settings.xml")
ET.fromstring(settings)
for key in [
    "InRealmImmersiveFP",
    "InRealmImmersiveMotionStrength",
    "InRealmImmersiveHeadOffsetCm",
    "InRealmImmersiveDynamicFov",
    "InRealmImmersiveFootsteps",
    "InRealmImmersiveCollapseMeshHead",
]:
    require(f"<key>{key}</key>" in settings, f"settings.xml defines {key}")

cam = read("indra/newview/llagentcamera.cpp")
require('#include "llinrealmimmersivefp.h"' in cam, "llagentcamera includes immersive header")
require("applyCameraFov(inrealm_base_fov)" in cam, "updateCamera uses applyCameraFov for base FOV")
require("applyCameraMotion(LLFrameTimer::getFrameDeltaTimeF32(), inrealm_base_fov)" in cam,
        "updateCamera applies procedural motion at end of camera update")

agent = read("indra/newview/llagent.cpp")
require("LLInRealmImmersiveFP::instance().isActiveMouselook()" in agent,
        "LLAgent render checks consult immersive active state")
require("LLPipeline::sShadowRender || LLPipeline::sReflectionRender" in agent,
        "needsRenderHead keeps shadow/reflection head rendering")

selfav = read("indra/newview/llvoavatarself.cpp")
require("hybridworld::inrealm::isHeadAttachmentPoint((int)iter->first)" in selfav,
        "self attachment visibility culls head-region attachment points")
require("isMainPassActive()" in selfav, "head culling limited to main pass")

pipeline = read("indra/newview/pipeline.cpp")
require("immersive_self_visible" in pipeline, "shadow pass updates self avatar when immersive FP active")

av = read("indra/newview/llvoavatar.cpp")
require("triggerInRealmFootstep" in av, "LLVOAvatar implements local immersive footstep trigger")
require("shouldUseCoreFootsteps()" in av, "legacy footstep playback suppressed when immersive core drives timing")
require("InRealmImmersiveHeadCollapseGuard" in av, "combined mesh head collapse guard present")
require("shouldCollapseHeadBoneInMainPass" in av, "head collapse limited to main pass/settings")
require("mHead->setScale(LLVector3(0.001f, 0.001f, 0.001f))" in av, "head joint scaled to 0.001")
require("mHead->setScale(mSavedScale)" in av, "head joint scale restored")

ctl = read("indra/newview/llviewercontrol.cpp")
require('setting_setup_signal_listener(gSavedSettings, "InRealmImmersiveFP"' in ctl,
        "master switch listener registered")
require("onSettingsChanged()" in ctl, "master switch resets camera state immediately")

bridge = read("indra/newview/llinrealmimmersivefp.cpp")
require("setViewNoBroadcast(mLastBaseFov)" in bridge,
        "dynamic FOV silently restores base before setView (no AgentFOV spam)")
require("camera->setView(base_fov_rad)" in bridge, "base FOV still broadcasts normal zoom changes")
require("LLQuaternion roll_quat(out.roll_rad, at)" in bridge, "strafe roll applied about look axis")
require("triggerInRealmFootstep" in bridge, "camera bridge triggers local footstep on phase trough")

menu = read("indra/newview/llviewermenu.cpp")
require('"InRealm.OpenImmersiveFP"' in menu, "native menu listener registered")
require('"inrealm_immersive_fp"' in menu, "menu opens immersive floater")
menu_xml = read("indra/newview/skins/default/xui/en/menu_viewer.xml")
ET.fromstring(menu_xml)
require('function="InRealm.OpenImmersiveFP"' in menu_xml, "World menu has immersive FP entry")

reg = read("indra/newview/llviewerfloaterreg.cpp")
require('LLFloaterReg::add("inrealm_immersive_fp"' in reg, "immersive floater registered")
xui = read("indra/newview/skins/default/xui/en/floater_inrealm_immersive_fp.xml")
ET.fromstring(xui)
require("control_name=\"InRealmImmersiveFP\"" in xui, "floater has master switch")
require("control_name=\"InRealmImmersiveMotionStrength\"" in xui, "floater has motion strength slider")
require("control_name=\"InRealmImmersiveHeadOffsetCm\"" in xui, "floater has head offset slider")
require("can_minimize=\"true\"" in xui, "floater panel is collapsible")

cmake = read("indra/newview/CMakeLists.txt")
for src in [
    "../../hybridworld/inrealm_mode/inrealm_immersive_fp.cpp",
    "../../hybridworld/inrealm_mode/inrealm_immersive_fp.h",
    "llinrealmimmersivefp.cpp",
    "llinrealmimmersivefp.h",
    "llfloaterinrealmimmersivefp.cpp",
    "llfloaterinrealmimmersivefp.h",
]:
    require(src in cmake, f"CMake lists {src}")

failed = [m for ok, m in checks if not ok]
for ok, m in checks:
    print(("PASS: " if ok else "FAIL: ") + m)
if failed:
    print(f"{len(failed)} SOURCE GUARD FAILURES", file=sys.stderr)
    sys.exit(1)
print("ALL IMMERSIVE FP SOURCE GUARDS PASSED")
