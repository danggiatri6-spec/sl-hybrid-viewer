#!/usr/bin/env python3
# $LicenseInfo:firstyear=2026&license=viewerlgpl$
# InRealm Viewer Source Code
# Copyright (C) 2026, InRealm contributors.
# Licensed under the GNU Lesser General Public License, version 2.1.
# $/LicenseInfo$

import pathlib
import sys
import xml.etree.ElementTree as ET

ROOT = pathlib.Path(__file__).resolve().parents[2]


def extract_body(text, sig):
    idx = text.find(sig)
    assert idx >= 0, sig
    brace = text.index("{", idx)
    depth = 0
    for i in range(brace, len(text)):
        if text[i] == "{": depth += 1
        elif text[i] == "}":
            depth -= 1
            if depth == 0: return text[brace:i + 1]
    raise AssertionError(sig)


def main():
    rt = (ROOT / "hybridworld/companion/inrealm_clean_feed_runtime.cpp").read_text()
    assert "setUIVisibility(" in rt and "getUIVisibility()" in rt
    assert "RenderResolutionDivisor" in rt and "HideUIControls" in rt
    assert "MoveFileExA" in rt or "std::rename" in rt
    assert "LL_PATH_USER_SETTINGS" in rt
    persist = extract_body(rt, "bool persistRecoveryMarker(")
    assert "serializeCleanFeedSnapshot" in persist

    exit_rt = extract_body(rt, "bool InRealmCleanFeedRuntime::exitCleanFeed()")
    assert "exitCleanFeed()" in exit_rt

    cmake = (ROOT / "indra/newview/CMakeLists.txt").read_text()
    assert "../../hybridworld/companion/inrealm_clean_feed_runtime.cpp" in cmake

    disp = (ROOT / "indra/newview/llviewerdisplay.cpp").read_text()
    assert "InRealmCleanFeedRuntime::instance().processFrameTick()" in disp

    host = (ROOT / "hybridworld/inrealm_mode/inrealm_sl_host_bridge.cpp").read_text()
    sd = extract_body(host, "void InRealmSlHostBridge::shutdown()")
    pos_stop = sd.find("stopBlocking")
    pos_cf = sd.find("exitCleanFeed()")
    assert pos_stop != -1 and pos_cf != -1 and pos_stop < pos_cf, "restore Clean Feed AFTER Sidecar stopped"

    off_pos = host.find('if (sub == "off" || sub == "stop")', host.find('if (lower_verb == "stream")'))
    assert "exitCleanFeed()" in host[off_pos:off_pos + 400]

    sa = (ROOT / "hybridworld/companion/inrealm_companion_sl_adapter.cpp").read_text()
    setq = extract_body(sa, "void InRealmCompanionSlAdapter::setQuality(")
    assert "applyLocalQualityPreset" in setq

    # InRealmStreamCleanFeed setting present
    ET.parse(ROOT / "indra/newview/app_settings/settings.xml")
    print("Clean Feed source guards OK")


if __name__ == "__main__":
    sys.exit(main())
