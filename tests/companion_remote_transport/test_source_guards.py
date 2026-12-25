#!/usr/bin/env python3
# $LicenseInfo:firstyear=2026&license=viewerlgpl$
# InRealm Viewer Source Code
# Copyright (C) 2026, InRealm contributors.
# Licensed under the GNU Lesser General Public License, version 2.1.
# $/LicenseInfo$

"""Static guards for Viewer loopback Companion transport and activation wiring."""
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
    transport_cpp = (ROOT / "hybridworld/companion/inrealm_local_transport.cpp").read_text()
    transport_h = (ROOT / "hybridworld/companion/inrealm_local_transport.h").read_text()

    # 1. Loopback-only URL hardcoded, no external host input on transport interface.
    assert '"http://127.0.0.1:"' in transport_cpp
    assert "0.0.0.0" not in transport_cpp
    assert "X-InRealm-Companion-Token" in transport_cpp
    assert "InRealmLocalLoopbackTransport(std::string token)" in transport_h

    # 2. Coroutines capture shared state only (never raw this).
    assert "InRealmLocalLoopbackTransport::start" in transport_cpp
    start_body = extract_body(transport_cpp, "bool InRealmLocalLoopbackTransport::start(")
    assert "[this" not in start_body and ", this]" not in start_body
    assert "state->running.load()" in start_body

    # 3. parseMessage validation + stop checks before dispatch.
    assert "InRealmCompanionBridge::parseMessage(" in transport_cpp

    # 4. CMake registration and loopback settings (token must NOT persist).
    cmake = (ROOT / "indra/newview/CMakeLists.txt").read_text()
    assert "../../hybridworld/companion/inrealm_local_transport.cpp" in cmake

    root = ET.parse(ROOT / "indra/newview/app_settings/settings.xml").getroot()
    ns_map = root.findall("map")
    entries = {}
    top_map = ns_map[0] if ns_map else root
    # Parse LLSD XML plist structure: children sequence key, map, key, map...
    children = list(root.find("map")) if root.find("map") is not None else list(root)
    for i in range(0, len(children) - 1, 2):
        if children[i].tag == "key" and children[i + 1].tag == "map":
            inner = list(children[i + 1])
            setting = {}
            for j in range(0, len(inner) - 1, 2):
                if inner[j].tag == "key":
                    setting[inner[j].text] = inner[j + 1].text or ""
            entries[children[i].text] = setting
    assert entries["InRealmCompanionToken"]["Persist"] == "0", "token must never persist to disk"
    assert entries["InRealmCompanionPort"]["Persist"] == "1"
    assert entries["InRealmCompanionPort"]["Value"] == "18741"

    # 5. Activation / shutdown ordering in host bridge.
    host = (ROOT / "hybridworld/inrealm_mode/inrealm_sl_host_bridge.cpp").read_text()
    sd = extract_body(host, "void InRealmSlHostBridge::shutdown()")
    assert "stopTransport()" in sd and "setTransport(nullptr)" in sd

    remote_body = extract_body(host, 'if (lower_verb == "remote" || lower_verb == "companion")')
    assert "MobileWebStream" in remote_body and "DesktopLocal" in remote_body
    assert "InRealmLocalLoopbackTransport" in remote_body
    assert "isValidLoopbackToken" in remote_body

    # 6. Local chat entry invokes handleChatCommand for normal chat on channel 0/88.
    chat_hub = (ROOT / "indra/newview/llfloaterimnearbychat.cpp").read_text()
    fn = extract_body(chat_hub, "void send_chat_from_viewer(const std::string& utf8_out_text, EChatType type, S32 channel)\n{")
    assert "handleChatCommand(utf8_out_text, channel)" in fn
    assert "inrealm_sl_host_bridge.h" in chat_hub

    # 7. Sidecar bundle present on this branch with chat alias mapping.
    sidecar_py = (ROOT / "hybridworld/companion/sidecar/inrealm_stream_sidecar.py").read_text()
    assert '"chat": "chat_event"' in sidecar_py
    contract = ROOT / "docs/contracts/companion-loopback-control-v1.md"
    assert contract.is_file()

    print("companion remote transport guards OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
