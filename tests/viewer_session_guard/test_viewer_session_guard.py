# $LicenseInfo:firstyear=2026&license=viewerlgpl$
# InRealm Viewer Source Code
# Copyright (C) 2026, InRealm contributors.
# Licensed under the GNU Lesser General Public License, version 2.1.
# $/LicenseInfo$

"""Source guards for server-issued viewer session authentication (§九).

The public Viewer must not embed a long-lived shared HMAC secret, must not send
client-asserted SL avatar UUID/username/signature headers, and must only use a
provisioned per-user session token after GET /api/v1/viewer/session confirmed
it is bound to the SL avatar logged in locally.
"""
from __future__ import annotations

import re
import unittest
import xml.etree.ElementTree as ET
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
BRIDGE_H = ROOT / "hybridworld/inrealm_mode/inrealm_sl_host_bridge.h"
BRIDGE = ROOT / "hybridworld/inrealm_mode/inrealm_sl_host_bridge.cpp"
SETTINGS = ROOT / "indra/newview/app_settings/settings.xml"


def _body(source: str, signature: str) -> str:
    start = source.index(signature)
    brace = source.index("{", start)
    depth = 0
    for i in range(brace, len(source)):
        if source[i] == "{":
            depth += 1
        elif source[i] == "}":
            depth -= 1
            if depth == 0:
                return source[brace:i + 1]
    raise AssertionError(f"unbalanced body for {signature}")


class ViewerSessionGuards(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.bridge = BRIDGE.read_text(encoding="utf-8")
        cls.header = BRIDGE_H.read_text(encoding="utf-8")
        cls.settings = SETTINGS.read_text(encoding="utf-8")

    def test_no_shared_viewer_secret_anywhere_in_port_or_settings(self) -> None:
        self.assertNotIn("InRealmViewerSecret", self.settings)
        self.assertNotIn("viewer_secret_", self.header)
        self.assertNotIn("viewer_secret_", self.bridge)
        self.assertNotIn("InRealmViewerSecret", self.bridge)
        root = ET.parse(SETTINGS).getroot()
        top_map = root.find("map")
        settings = {}
        children = list(top_map)
        for i, el in enumerate(children[:-1]):
            if el.tag == "key" and children[i + 1].tag == "map":
                settings[el.text] = children[i + 1]
        self.assertIn("InRealmViewerSessionToken", settings)
        self.assertNotIn("InRealmViewerSecret", settings)

    def test_no_client_asserted_identity_headers_or_hmac_signing(self) -> None:
        for token in (
            "X-InRealm-SL-Avatar-UUID",
            "X-InRealm-SL-Username",
            "X-InRealm-SL-Timestamp",
            "X-InRealm-SL-Signature",
            "X-InRealm-SL-Nonce",
        ):
            self.assertNotIn(token, self.bridge)
            self.assertNotIn(token, self.header)
        self.assertNotIn("HMAC(", self.bridge)
        self.assertNotIn("EVP_sha256", self.bridge)
        self.assertNotIn("RAND_bytes", self.bridge)

    def test_build_identity_headers_sends_only_bearer_for_verified_bound_avatar(self) -> None:
        body = _body(self.bridge, "InRealmSlHostBridge::buildSlIdentityHeaders() const")
        self.assertIn('headers.emplace_back("Authorization", "Bearer " + viewer_session_token_)', body)
        self.assertIn("viewer_session_token_.empty()", body)
        self.assertIn("!viewer_session_verified_", body)
        self.assertIn("viewer_session_bound_avatar_ != local_avatar", body)
        self.assertEqual(body.count("emplace_back"), 1, "only the Authorization header may be emitted")

    def test_session_verification_uses_introspection_and_binding_check(self) -> None:
        body = _body(self.bridge, "void InRealmSlHostBridge::verifyViewerSessionAsync()")
        self.assertIn('"/api/v1/viewer/session"', body)
        self.assertIn('headers->append("Authorization", "Bearer " + token)', body)
        self.assertIn('json_get_string(parsed.as_object(), "avatar_uuid")', body)
        self.assertIn("if (bound != local_avatar)", body)
        # verification flag is cleared up-front and set only inside the match branch
        self.assertLess(body.index("viewer_session_verified_ = false;"), body.index("if (bound != local_avatar)"))
        self.assertGreater(body.index("viewer_session_verified_ = true;"), body.index("if (bound != local_avatar)"))
        # no trust of any client-supplied avatar header in verification
        self.assertNotIn("X-InRealm-SL-", body)

    def test_session_lifecycle_wiring(self) -> None:
        init_body = _body(self.bridge, "void InRealmSlHostBridge::initialize(")
        self.assertIn('gSavedSettings.getString("InRealmViewerSessionToken")', init_body)
        self.assertIn("verifyViewerSessionAsync();", init_body)
        runtime_body = _body(self.bridge, "void InRealmSlHostBridge::ensureRuntimeInitialized()")
        self.assertIn("verifyViewerSessionAsync();", runtime_body)
        toggle_body = _body(self.bridge, "void InRealmSlHostBridge::toggleModeManually()")
        self.assertIn("verifyViewerSessionAsync();", toggle_body)
        shutdown_body = _body(self.bridge, "void InRealmSlHostBridge::shutdown()")
        for token in ("viewer_session_token_.clear()", "viewer_session_bound_avatar_.clear()", "viewer_session_verified_ = false"):
            self.assertIn(token, shutdown_body)

    def test_api_authority_change_forces_session_reverification(self) -> None:
        runtime_body = _body(self.bridge, "void InRealmSlHostBridge::ensureRuntimeInitialized()")
        self.assertIn("(live_api != cloud_api_base_) || (live_viewer_session != viewer_session_token_)", runtime_body)
        self.assertIn("if (verification_target_changed)", runtime_body)
        toggle_body = _body(self.bridge, "void InRealmSlHostBridge::toggleModeManually()")
        self.assertIn("(live_api != cloud_api_base_) || (live_viewer_session != viewer_session_token_)", toggle_body)
        self.assertIn("if (verification_target_changed)", toggle_body)

    def test_required_settings_order_and_auth_flow(self) -> None:
        # verification must happen before any use: buildSlIdentityHeaders demands the flag
        inits = [m.start() for m in re.finditer(r"buildSlIdentityHeaders\(\)", self.bridge)]
        self.assertGreater(len(inits), 3)
        self.assertIn("GET /api/v1/viewer/session", self.bridge)


if __name__ == "__main__":
    unittest.main()
