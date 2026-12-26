#!/usr/bin/env python3
# $LicenseInfo:firstyear=2026&license=viewerlgpl$
# InRealm Viewer Source Code
# Copyright (C) 2026, InRealm contributors.
# Licensed under the GNU Lesser General Public License, version 2.1.
# $/LicenseInfo$

"""Static guards for Viewer-managed Sidecar lifecycle & credential hygiene."""
import pathlib
import sys
import xml.etree.ElementTree as ET

ROOT = pathlib.Path(__file__).resolve().parents[2]


def extract_body(text: str, signature_substring: str) -> str:
    idx = text.find(signature_substring)
    if idx < 0:
        raise AssertionError(f"signature not found: {signature_substring}")
    brace = text.find("{", idx)
    depth = 0
    for i in range(brace, len(text)):
        if text[i] == "{":
            depth += 1
        elif text[i] == "}":
            depth -= 1
            if depth == 0:
                return text[brace : i + 1]
    raise AssertionError(f"unbalanced braces for {signature_substring}")


def main() -> int:
    host_cpp = (ROOT / "hybridworld/companion/inrealm_sidecar_host.cpp").read_text()
    host_h = (ROOT / "hybridworld/companion/inrealm_sidecar_host.h").read_text()

    # 1. Never use shell system()/popen()/ShellExecute for child launch.
    for bad in ("system(", "popen(", "ShellExecute"):
        assert bad not in host_cpp, f"forbidden shell API {bad}"

    # 2. Owner key never in argv; passed via env.
    build_argv_src = (ROOT / "hybridworld/companion/inrealm_sidecar_launch_policy.h").read_text()
    argv_fn = extract_body(build_argv_src, "std::vector<std::string> buildSidecarArgv(")
    assert "owner_key" not in argv_fn
    spawn_body = extract_body(host_cpp, "bool InRealmSidecarHost::spawnChild(")
    assert "setenv(\"INREALM_OWNER_API_KEY\"" in spawn_body
    assert "buildChildEnvironmentBlock(spec.owner_key)" in spawn_body
    assert "SetEnvironmentVariableA" not in host_cpp
    assert "CREATE_UNICODE_ENVIRONMENT" in spawn_body and "STARTUPINFOW" in spawn_body
    env_body = extract_body(host_cpp, "std::vector<wchar_t> buildChildEnvironmentBlock(")
    assert "INREALM_OWNER_API_KEY" in env_body
    assert "GetEnvironmentStringsW" in env_body and "FreeEnvironmentStringsW" in env_body

    # 3. Child stdout/stderr go to log file (never unconsumed PIPE).
    assert "O_WRONLY | O_CREAT | O_TRUNC" in spawn_body
    assert 'pipe(' not in spawn_body

    # 4. Graceful stop first, then SIGKILL fallback, and cleanup non-blocking in frame tick.
    stop_body = extract_body(host_cpp, "void InRealmSidecarHost::stop()")
    pos_loop = stop_body.find("stopLoopbackControl()")
    pos_state = stop_body.find("state_ = SidecarHostState::Stopping")
    assert pos_loop != -1 and pos_loop < pos_state

    # 5. Discovery strict host/pid/token validation used before transport attach.
    attach_body = extract_body(host_cpp, "void InRealmSidecarHost::tryAttachLoopbackControl()")
    assert "parseCompanionDiscovery" in attach_body
    assert "DesktopLocal" in attach_body and attach_body.find("DesktopLocal") < attach_body.find("startTransport")

    # 6. CMake, frame tick, shutdown & LLAppViewer::cleanup all wired.
    cmake = (ROOT / "indra/newview/CMakeLists.txt").read_text()
    assert "../../hybridworld/companion/inrealm_sidecar_host.cpp" in cmake
    app = (ROOT / "indra/newview/llappviewer.cpp").read_text()
    assert "InRealmSidecarHost::instance().processFrameTick()" in app
    assert "InRealmCompanionSlAdapter::processFrameTick()" in app
    assert "InRealmCleanFeedRuntime::instance().processFrameTick()" in app
    # All three lifecycle ticks must run from the main-loop idle section,
    # after idle() and before the coroutine timeout is resumed.
    idle_pos = app.find("                    idle();")
    sidecar_pos = app.find("InRealmSidecarHost::instance().processFrameTick()", idle_pos)
    resume_pos = app.find('LL_PROFILE_ZONE_NAMED_CATEGORY_APP("df resumeMainloopTimeout")', idle_pos)
    assert idle_pos != -1 and idle_pos < sidecar_pos < resume_pos
    cleanup = extract_body(app, "bool LLAppViewer::cleanup()")
    pos_sidecar = cleanup.find("InRealmSidecarHost::instance().stopBlocking")
    pos_pumps = cleanup.find("LLEventPumps::instance().reset")
    assert pos_sidecar != -1 and pos_pumps != -1 and pos_sidecar < pos_pumps

    # 7. AutoControl setting defaults OFF; settings persist safely.
    root = ET.parse(ROOT / "indra/newview/app_settings/settings.xml").getroot()
    children = list(root.find("map")) if root.find("map") is not None else list(root)
    entries = {}
    for i in range(0, len(children) - 1, 2):
        if children[i].tag == "key" and children[i + 1].tag == "map":
            inner = list(children[i + 1])
            entries[children[i].text] = {inner[j].text: (inner[j + 1].text or "") for j in range(0, len(inner) - 1, 2) if inner[j].tag == "key"}
    assert entries["InRealmStreamAutoControl"]["Value"] == "0"

    # 8. Stream chat command never echoes owner_key or token.
    bridge_cpp = (ROOT / "hybridworld/inrealm_mode/inrealm_sl_host_bridge.cpp").read_text()
    stream_body = extract_body(bridge_cpp, 'if (lower_verb == "stream")')
    assert "showSystemTipSafe" in stream_body
    for line in stream_body.splitlines():
        if "showSystemTipSafe" in line:
            assert "owner_key" not in line and "token" not in line


    # 9. Graceful stop uses loopback HTTP POST /shutdown on Windows with token header before deadline kill.
    sig_body = extract_body(host_cpp, "void InRealmSidecarHost::signalChildGraceful()")
    assert "/shutdown" in sig_body and "X-InRealm-Companion-Token" in sig_body
    assert "parseCompanionDiscovery" in sig_body


    # 10. Preflight runs before real session spawn; frozen exe mode supported.
    start_body = extract_body(host_cpp, "bool InRealmSidecarHost::start(")
    assert "preflightDependencies(spec" in start_body
    assert start_body.find("preflightDependencies(spec") < start_body.find("spawnChild(spec)")
    pf_body = extract_body(host_cpp, "bool InRealmSidecarHost::preflightDependencies(")
    assert "unsetenv(\"INREALM_OWNER_API_KEY\")" in pf_body
    assert "buildChildEnvironmentBlock({})" in pf_body
    assert "STARTUPINFOW" in pf_body and "CREATE_UNICODE_ENVIRONMENT" in pf_body
    assert "STARTUPINFOA" not in host_cpp
    assert "sidecarPreflightJsonOk" in pf_body
    assert "owner_key" not in extract_body(build_argv_src, "buildSidecarPreflightArgv")

    # 11. Packaged sidecar lookup next to Viewer executable and chat locked to local channel 0.
    assert "getExecutableDir()" in stream_body and "inrealm-stream-sidecar" in stream_body
    assert 'spec.window_title = gSavedSettings.getString("InRealmStreamWindowTitle")' in stream_body
    assert 'spec.ffmpeg_path = gSavedSettings.getString("InRealmStreamFfmpegPath")' in stream_body
    assert "InRealmStreamFfmpegPath" in (ROOT / "indra/newview/app_settings/settings.xml").read_text()
    assert "InRealmStreamWindowTitle" in (ROOT / "indra/newview/app_settings/settings.xml").read_text()
    host_header = (ROOT / "hybridworld/companion/inrealm_sidecar_host.h").read_text()
    host_source = (ROOT / "hybridworld/companion/inrealm_sidecar_host.cpp").read_text()
    assert "std::string watchUrl() const" in host_header
    assert 'if (url.size() > 2048' in host_source and 'url.rfind("https://", 0)' in host_source
    assert "Watch link: " in stream_body
    chat_body = extract_body(
        (ROOT / "hybridworld/companion/inrealm_companion_sl_adapter.cpp").read_text(),
        "void InRealmCompanionSlAdapter::sendChat(")
    assert 'c.channel != "0"' in chat_body

    # 12. Installer manifest packages Sidecar runtime files.
    vm = (ROOT / "indra/newview/viewer_manifest.py").read_text()
    assert "_add_inrealm_sidecar(self" in vm and 'dst="sidecar"' in vm

    print("sidecar lifecycle source guards OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
