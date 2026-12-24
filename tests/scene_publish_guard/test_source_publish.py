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
        self.assertIn('as_string() == "published"', body)
        self.assertIn("modelAssetPathForLocalPath(local_path)", body)
        self.assertIn("safeModelFileName(local_path)", body)
        # Pre-flight must reject non-local-only placeholders / missing files before launching coroutine.
        launch_idx = body.index("LLCoros::instance().launch")
        preflight = body[:launch_idx]
        self.assertIn("Placeholder item", preflight)
        self.assertIn("is not readable", preflight)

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
        for key in ("InRealmCreatorMode", "InRealmCloudApiBase", "InRealmGatewayToken", "InRealmOwnerApiKey"):
            self.assertIn(key, settings)
        def field_value(m, field):
            ch = list(m)
            for i in range(len(ch) - 1):
                if ch[i].tag == "key" and ch[i].text == field:
                    return ch[i + 1].text
            return None
        for key in ("InRealmOwnerApiKey", "InRealmViewerSecret"):
            self.assertEqual(field_value(settings[key], "Persist"), "0")


if __name__ == "__main__":
    unittest.main()
