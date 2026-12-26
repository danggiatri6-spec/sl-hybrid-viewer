#!/usr/bin/env python3
# $LicenseInfo:firstyear=2026&license=viewerlgpl$
# InRealm Viewer Source Code
# Copyright (C) 2026, InRealm contributors.
# Licensed under the GNU Lesser General Public License, version 2.1.
# $/LicenseInfo$

"""Static integration and credential-isolation guards for the clean Viewer Sidecar port."""
from pathlib import Path
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[2]


def body(source: str, signature: str) -> str:
    start = source.find(signature)
    assert start >= 0, f"missing {signature}"
    brace = source.find("{", start)
    depth = 0
    for i in range(brace, len(source)):
        if source[i] == "{":
            depth += 1
        elif source[i] == "}":
            depth -= 1
            if depth == 0:
                return source[brace:i + 1]
    raise AssertionError(f"unbalanced body: {signature}")


def main() -> None:
    base = ROOT / "indra/newview"
    host_cpp = (base / "inrealm/companion/inrealm_sidecar_host.cpp").read_text()
    host_h = (base / "inrealm/companion/inrealm_sidecar_host.h").read_text()
    launch = (base / "inrealm/companion/inrealm_sidecar_launch_policy.h").read_text()
    app = (base / "llappviewer.cpp").read_text()
    chat = (base / "llfloaterimnearbychat.cpp").read_text()
    controller = (base / "inrealm/companion/inrealm_stream_controller.cpp").read_text()
    sidecar = (base / "inrealm/companion/sidecar/inrealm_stream_sidecar.py").read_text()
    cmake = (base / "CMakeLists.txt").read_text()
    manifest = (base / "viewer_manifest.py").read_text()
    build_workflow = (ROOT / ".github/workflows/build.yaml").read_text()
    windows_build = (base / "inrealm/companion/sidecar/build_windows.ps1").read_text()

    # Credentials are passed only in an explicit child environment block, never argv or parent env.
    argv_body = body(launch, "std::vector<std::string> buildSidecarArgv(")
    assert "owner_key" not in argv_body
    spawn = body(host_cpp, "bool InRealmSidecarHost::spawnChild(")
    assert "buildChildEnvironmentBlock(spec.owner_key)" in spawn
    assert "CREATE_UNICODE_ENVIRONMENT" in spawn and "STARTUPINFOW" in spawn
    assert "SetEnvironmentVariableA" not in host_cpp
    assert "CreateFileA" not in host_cpp and "CreateFileW" in host_cpp
    assert "std::filesystem::u8path" in host_cpp
    env = body(host_cpp, "std::vector<wchar_t> buildChildEnvironmentBlock(")
    assert "GetEnvironmentStringsW" in env and "FreeEnvironmentStringsW" in env
    assert "INREALM_COMPANION_TOKEN" in env
    assert 'unsetenv("INREALM_COMPANION_TOKEN")' in host_cpp
    preflight = body(host_cpp, "bool InRealmSidecarHost::preflightDependencies(")
    assert "buildChildEnvironmentBlock({})" in preflight
    assert "CREATE_UNICODE_ENVIRONMENT" in preflight and "STARTUPINFOW" in preflight

    # Process lifecycle and remote-control watchdog run on the Viewer main thread.
    assert "inrealm/companion/inrealm_sidecar_host.cpp" in cmake
    assert "inrealm/companion/inrealm_stream_controller.cpp" in cmake
    idle = app.find("                    idle();")
    sidecar_tick = app.find("InRealmSidecarHost::instance().processFrameTick()", idle)
    resume = app.find('LL_PROFILE_ZONE_NAMED_CATEGORY_APP("df resumeMainloopTimeout")', idle)
    assert idle >= 0 and idle < sidecar_tick < resume
    assert "InRealmCompanionSlAdapter::processFrameTick()" in app
    cleanup = body(app, "bool LLAppViewer::cleanup()")
    assert 0 <= cleanup.find("InRealmSidecarHost::instance().stopBlocking") < cleanup.find("LLEventPumps::instance().reset")
    assert 'gSavedSettings.setString("InRealmOwnerApiKey", "")' in cleanup
    disconnect = body(app, "void LLAppViewer::disconnectViewer()")
    assert 0 <= disconnect.find("InRealmSidecarHost::instance().stop()") < disconnect.find("getInRealmSessionOwner().stop()")
    assert 'gSavedSettings.setString("InRealmOwnerApiKey", "")' in disconnect

    # Local chat commands are intercepted before ordinary SL chat dispatch.
    send_chat = body(chat, "void LLFloaterIMNearbyChat::sendChatFromViewer(const LLWString &wtext")
    assert "InRealmStreamController::instance().handleChatCommand(utf8_text)" in send_chat
    assert "Watch link: " in controller
    assert "spec.max_watchers = 1" in controller
    chat_event_body = body(chat, "void LLFloaterIMNearbyChat::addMessage(")
    assert "isMobileStreamActive()" in chat_event_body
    assert "pushChatEvent(event)" in chat_event_body
    assert "CHAT_SOURCE_AGENT" in chat_event_body and "CHAT_SOURCE_OBJECT" in chat_event_body
    assert "CHAT_STYLE_HISTORY" in chat_event_body and "!chat.mMuted" in chat_event_body
    assert "CHAT_TYPE_WHISPER" in chat_event_body and "CHAT_TYPE_SHOUT" in chat_event_body
    assert "InRealmStreamAudioUplinkDevice" in controller
    assert "macOS screen capture is not implemented yet" in controller
    assert "No X11 DISPLAY is available" in controller

    # Mobile control allowlist has no legacy mode toggle or authoring operation.
    assert '"toggle_inrealm"' not in sidecar
    assert '"move"' in sidecar and '"camera"' in sidecar and '"tap_pick"' in sidecar
    assert "if not args.owner_key and not args.check_deps" in sidecar
    assert "InRealmSlHostBridge" not in (base / "inrealm/companion/inrealm_companion_sl_adapter.cpp").read_text()
    adapter = (base / "inrealm/companion/inrealm_companion_sl_adapter.cpp").read_text()
    assert 'c.action!="touch" && c.action!="sit"' in adapter
    assert 'if(!c.target_id.empty()) return;' in adapter
    assert "!gAgent.getRegion()" in adapter and "gAgent.getID().isNull()" in adapter

    # Mobile viewport requests resize the native Viewer window and restore
    # the user's original desktop dimensions when the stream detaches.
    bridge = (base / "inrealm/companion/inrealm_companion_bridge.cpp").read_text()
    policy = (base / "inrealm/companion/inrealm_companion_control_policy.h").read_text()
    assert 'if (type == "set_viewport")' in bridge
    assert "pushChatEvent" in bridge and 'send("chat"' in bridge
    assert '"chat": "chat_event"' in sidecar
    assert "InRealmCompanionSlAdapter::beginMobileStream()" in bridge
    assert "InRealmCompanionSlAdapter::endMobileStream()" in bridge
    assert "getWindow()->setSize(size)" in adapter
    assert "--enable-companion-bridge" in (base / "inrealm/companion/inrealm_sidecar_launch_policy.h").read_text()
    assert "enable_companion_bridge_" in (base / "inrealm/companion/inrealm_sidecar_host.cpp").read_text()
    assert "restoreMobileViewport()" in adapter
    assert "setUIVisibility(false)" in adapter
    assert "changeCameraToMouselook()" in adapter
    assert "reset_viewport" in adapter and "reset_viewport" in sidecar
    assert "s_saved_window_width" in adapter and "s_saved_window_height" in adapter
    assert 'mode == "voice_only"' in policy and 'mode == "text_only"' in policy
    assert 'preset == "portrait720p30"' in policy
    assert "(width % 2) == 0" in policy and "(height % 2) == 0" in policy
    assert '"portrait720p30": (720, 1280, 30)' in sidecar
    assert 'mode == "text_only"' in sidecar and 'mode == "video"' in sidecar
    assert "native Viewer" in (base / "inrealm/companion/sidecar/README.md").read_text()

    # Cross-component mobile E2E covers frozen-frame mode and both chat directions.
    mobile_e2e = (base / "inrealm/companion/sidecar/tests/e2e_mobile_control_loopback.py").read_text()
    assert "text_mode_freezes_last_video_frame" in mobile_e2e
    assert "text_mode_shows_chat_panel" in mobile_e2e
    assert "viewer_nearby_chat_echo_returns_to_mobile" in mobile_e2e
    assert "video_mode_removes_frozen_frame_after_resume" in mobile_e2e
    assert 'elif inner.get("type") == "send_chat"' in mobile_e2e

    # Owner credential is session-only; mobile control is disabled by default.
    xml_root = ET.parse(base / "app_settings/settings.xml").getroot()
    children = list(xml_root.find("map"))
    entries = {}
    for i in range(0, len(children) - 1, 2):
        if children[i].tag == "key" and children[i + 1].tag == "map":
            inner = list(children[i + 1])
            entries[children[i].text] = {
                inner[j].text: (inner[j + 1].text or "")
                for j in range(0, len(inner) - 1, 2)
                if inner[j].tag == "key"
            }
    assert entries["InRealmOwnerApiKey"]["Persist"] == "0"
    assert entries["InRealmStreamAutoControl"]["Value"] == "0"
    assert entries["InRealmStreamAudioSource"]["Value"] == "none"
    assert entries["InRealmStreamAudioUplinkDevice"]["Value"] == ""

    # Only explicit runtime files and optional frozen executable are packaged.
    assert "def _add_inrealm_sidecar" in manifest and 'dst="sidecar"' in manifest
    assert "Build InRealm Stream Sidecar package (Windows)" in build_workflow
    assert "Run InRealm Sidecar contract tests (Linux)" in build_workflow
    assert "test_source_guards.py" in build_workflow and "test_manifest_packaging.py" in build_workflow
    assert "INREALM_SIDECAR_FROZEN_DIR" in build_workflow
    assert ".venv-build" in windows_build and "$VenvPython" in windows_build
    assert "std::string watchUrl() const" in host_h
    print("clean InRealm Sidecar source guards OK")


if __name__ == "__main__":
    main()
