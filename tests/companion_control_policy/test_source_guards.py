#!/usr/bin/env python3
# $LicenseInfo:firstyear=2026&license=viewerlgpl$
# InRealm Viewer Source Code
# Copyright (C) 2026, InRealm contributors.
# Licensed under the GNU Lesser General Public License, version 2.1.
# $/LicenseInfo$

"""Static guards for mobile Companion control lifecycle invariants."""
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]


def extract_body(text: str, signature_substring: str) -> str:
    """Extract balanced { ... } body of a function whose signature contains signature_substring."""
    idx = text.find(signature_substring)
    if idx < 0:
        raise AssertionError(f"signature not found: {signature_substring}")
    brace = text.find("{", idx)
    if brace < 0:
        raise AssertionError(f"opening brace not found for: {signature_substring}")
    depth = 0
    for i in range(brace, len(text)):
        ch = text[i]
        if ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
            if depth == 0:
                return text[brace : i + 1]
    raise AssertionError(f"unbalanced braces for: {signature_substring}")


def main() -> int:
    bridge_cpp = (ROOT / "hybridworld/companion/inrealm_companion_bridge.cpp").read_text()
    bridge_h = (ROOT / "hybridworld/companion/inrealm_companion_bridge.h").read_text()
    adapter_cpp = (ROOT / "hybridworld/companion/inrealm_companion_sl_adapter.cpp").read_text()

    assert '#include "inrealm_companion_control_policy.h"' in bridge_h

    # 1. DesktopLocal BEFORE transport stop.
    body = extract_body(bridge_cpp, "void InRealmCompanionBridge::stopTransport()")
    pos_mode = body.find("setControlMode(ViewerControlMode::DesktopLocal)")
    pos_stop = body.find("transport_->stop()")
    assert pos_mode != -1 and pos_stop != -1 and pos_mode < pos_stop, "must switch DesktopLocal before transport stop"

    # 2. Mode exit releases movement controls.
    mode_body = extract_body(bridge_cpp, "void InRealmCompanionBridge::setControlMode(")
    assert "InRealmCompanionSlAdapter::releaseAllControls();" in mode_body
    assert "DesktopLocal" in mode_body or "MobileWebStream" in mode_body

    # 3. Dispatch is rate limited and mode-gated.
    dispatch_body = extract_body(bridge_cpp, "void InRealmCompanionBridge::dispatch(")
    assert "isMobileStreamActive()" in dispatch_body and "rate_limiter_.allowNow()" in dispatch_body

    # 4. SL adapter never advertises pay in pick result and refuses remote pay.
    pick_body = extract_body(adapter_cpp, "void InRealmCompanionSlAdapter::pick(")
    assert '{"touch","sit"}' in pick_body and '"pay"' not in pick_body
    action_body = extract_body(adapter_cpp, "void InRealmCompanionSlAdapter::performObjectAction(")
    assert 'c.action!="touch" && c.action!="sit"' in action_body or 'c.action != "touch" && c.action != "sit"' in action_body

    # 5. Remote chat rejects leading '/' and non-local target_id (fail closed).
    chat_body = extract_body(adapter_cpp, "void InRealmCompanionSlAdapter::sendChat(")
    assert "'/'" in chat_body and "c.target_id.empty()" in chat_body

    # 6. Frame loop has a deadman movement watchdog.
    display_cpp = (ROOT / "indra/newview/llviewerdisplay.cpp").read_text()
    assert "InRealmCompanionSlAdapter::processFrameTick()" in display_cpp

    print("companion control source guards OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
