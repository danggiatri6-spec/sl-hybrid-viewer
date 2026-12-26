# $LicenseInfo:firstyear=2026&license=viewerlgpl$
# InRealm Viewer Source Code
# Copyright (C) 2026, InRealm contributors.
# Licensed under the GNU Lesser General Public License, version 2.1.
# $/LicenseInfo$

"""Static contract checks for Viewer scene save/publish source (not a substitute for MSVC build)."""
from __future__ import annotations

import re
import unittest
import xml.etree.ElementTree as ET
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
MODE = ROOT / "hybridworld" / "inrealm_mode"
CPP = (MODE / "inrealm_scene_builder.cpp").read_text(encoding="utf-8")
BRIDGE = (MODE / "inrealm_sl_host_bridge.cpp").read_text(encoding="utf-8")
HTTP_CPP = (ROOT / "indra" / "llmessage" / "llcorehttputil.cpp").read_text(encoding="utf-8")
HTTP_H = (ROOT / "indra" / "llmessage" / "llcorehttputil.h").read_text(encoding="utf-8")


def extract_fn(src: str, sig: str) -> str:
    idx = src.index(sig)
    brace = src.index("{", idx)
    depth = 0
    for i in range(brace, len(src)):
        if src[i] == "{":
            depth += 1
        elif src[i] == "}":
            depth -= 1
            if depth == 0:
                return src[brace : i + 1]
    raise AssertionError("unbalanced braces")


class SourcePublishTests(unittest.TestCase):
    def test_manifest_uses_only_allowed_model_keys(self) -> None:
        body = extract_fn(CPP, "std::string InRealmSceneBuilder::buildManifestJson(")
        self.assertNotIn('m["kind"]', body)
        self.assertNotIn("pendingUpload", body)
        for key in ("m[\"id\"]", "m[\"name\"]", "m[\"asset\"]", "m[\"position\"]", "m[\"rotation\"]", "m[\"scale\"]"):
            self.assertIn(key, body)
        self.assertIn("modelAssetPathForLocalPath(item.local_glb_path)", body)
        self.assertIn("isValidModelAssetPath(asset_path)", body)

    def test_save_publish_checks_inner_status_and_uses_real_routes(self) -> None:
        body = extract_fn(CPP, "void InRealmSceneBuilder::saveAndPublishSceneAsync(")
        self.assertNotIn('append("X-HTTP-Method-Override"', body)
        self.assertNotIn("putAndSuspend(", body)
        self.assertIn("LLCore::BufferArray::ptr_t mp", body)
        self.assertIn('"/publish"', body)
        # Every getStatusFromLLSD call must pass the inner http_result map (res[hk]), never outer res.
        for arg in re.findall(r"getStatusFromLLSD\(([^)]+)\)", body):
            self.assertNotRegex(arg.strip(), r"^res\w*$", f"outer LLSD passed to getStatusFromLLSD: {arg}")
        self.assertIn('st != "published" || cur_rev != revision_number', body)
        self.assertIn("modelAssetPathForLocalPath(local_path)", body)
        self.assertIn("safeModelFileName(local_path)", body)
        # Pre-flight must reject non-local-only placeholders / missing files before launching coroutine.
        launch_idx = body.index("LLCoros::instance().launch")
        preflight = body[:launch_idx]
        self.assertIn("placeholder item", preflight.lower())
        self.assertIn("is not readable", preflight)

    def test_publish_uses_real_http_patch_and_raw_json_body(self) -> None:
        # llcorehttputil gained a raw-body PATCH coroutine used with application/json.
        self.assertIn("patchRawAndSuspend", HTTP_H)
        self.assertIn("patchRawAndSuspend", HTTP_CPP)
        impl = extract_fn(HTTP_CPP, "LLSD HttpCoroutineAdapter::patchRawAndSuspend_(")
        self.assertIn("request->requestPatch(", impl)
        self.assertIn("rawbody.get()", impl)
        self.assertIn("HttpCoroRawHandler", HTTP_CPP)
        body = extract_fn(CPP, "void InRealmSceneBuilder::saveAndPublishSceneAsync(")
        self.assertNotIn("X-HTTP-Method-Override", body)
        self.assertNotIn("patchAndSuspend(", body)  # LLSD PATCH would not be JSON
        self.assertIn("patchRawAndSuspend(", body)
        patch_idx = body.index("patchRawAndSuspend(")
        self.assertLess(body.index('"/api/v1/scenes/" + scene_id'), patch_idx + 600)
        self.assertIn('patch_body["title"] = clean_title;', body)
        self.assertIn('patch_body["visibility"] = "unlisted";', body)
        self.assertIn("Update scene metadata (PATCH) failed", body)

    def test_publish_verifies_upload_digest_revision_and_persisted_state(self) -> None:
        body = extract_fn(CPP, "void InRealmSceneBuilder::saveAndPublishSceneAsync(")
        # Upload: local SHA-256 compared with the digest echoed by the backend.
        self.assertIn("sha256HexOfBytes(bytes, hash_ok)", body)
        self.assertIn('jstr(ou, "sha256")', body)
        self.assertIn("SHA-256 mismatch", body)
        # Publish response: must be status=published and the revision we just created.
        self.assertIn('st != "published" || cur_rev != revision_number', body)
        # Server-side confirmation GETs after publish.
        self.assertGreaterEqual(body.count("getRawAndSuspend("), 2)
        self.assertIn("Verify saved scene failed", body)
        self.assertIn("Verify saved revision failed", body)
        self.assertIn('jstr(og, "status")', body)
        self.assertIn("jint(orv, \"revision_number\", -1) != revision_number", body)
        self.assertIn("server_models != expected_model_count", body)
        self.assertIn('fmt == "inrealm-scene-pack" && ver == 1', body)
        # Success is reported only after every verification step.
        success_idx = body.index("callback(true,")
        for token in ("Verify saved scene failed", "Verify saved revision failed", "server_models != expected_model_count"):
            self.assertLess(body.index(token), success_idx)
        # Failure paths always report false with a reason, never success.
        self.assertNotIn('callback(true, "Saved', body.split("getRawAndSuspend(")[0])

    def test_failure_messages_and_no_shared_owner_key(self) -> None:
        body = extract_fn(CPP, "void InRealmSceneBuilder::saveAndPublishSceneAsync(")
        for msg in (
            "Publish failed: InRealmCloudApiBase is not configured.",
            "Publish failed: InRealmOwnerApiKey is empty",
            "Publish failed: cannot publish an empty scene",
            "Publish failed: local GLB file is not readable",
        ):
            self.assertIn(msg, body)
        self.assertIn("describeHttpFailure", body)
        self.assertIn("HTTP status", body)
        self.assertIn("detail", body)
        # Chat surface: exact reason shown, no legacy "save failed - " prefix.
        m = re.search(r'if \(lower_verb == "save_scene"\)\s*\{(.*?)\n        \}\n', BRIDGE, re.S)
        self.assertIsNotNone(m)
        self.assertIn('showSystemTipSafe("InRealm: " + msg)', m.group(1))
        self.assertNotIn("save failed - ", m.group(1))
        # No hardcoded development owner key anywhere in the viewer sources.
        for rel in ("hybridworld/inrealm_mode/inrealm_scene_builder.cpp", "hybridworld/inrealm_mode/inrealm_sl_host_bridge.cpp", "indra/newview/app_settings/settings.xml"):
            self.assertNotIn("dev-owner-key", (ROOT / rel).read_text(encoding="utf-8"), rel)

    def test_chat_command_guarded_and_settings_declared(self) -> None:
        m = re.search(r'if \(lower_verb == "save_scene"\)\s*\{(.*?)\n        \}\n', BRIDGE, re.S)
        self.assertIsNotNone(m)
        self.assertIn('gSavedSettings.getBOOL("InRealmCreatorMode")', m.group(1))
        self.assertIn("saveAndPublishSceneAsync", m.group(1))

        root = ET.parse(ROOT / "indra/newview/app_settings/settings.xml").getroot()
        top_map = root.find("map")
        self.assertIsNotNone(top_map)
        settings = {}
        children = list(top_map)
        for i, el in enumerate(children[:-1]):
            if el.tag == "key" and children[i + 1].tag == "map":
                settings[el.text] = children[i + 1]
        for key in ("InRealmCreatorMode", "InRealmCloudApiBase", "InRealmGatewayToken", "InRealmOwnerApiKey", "InRealmViewerSessionToken"):
            self.assertIn(key, settings)
        self.assertNotIn("InRealmViewerSecret", settings)
        def field_value(m, field):
            ch = list(m)
            for i in range(len(ch) - 1):
                if ch[i].tag == "key" and ch[i].text == field:
                    return ch[i + 1].text
            return None
        self.assertEqual(field_value(settings["InRealmOwnerApiKey"], "Persist"), "0")
        self.assertEqual(field_value(settings["InRealmViewerSessionToken"], "Persist"), "1")


if __name__ == "__main__":
    unittest.main()
