# $LicenseInfo:firstyear=2026&license=viewerlgpl$
# InRealm Viewer Source Code
# Copyright (C) 2026, InRealm contributors.
# Licensed under the GNU Lesser General Public License, version 2.1.
# $/LicenseInfo$

"""Contract guard for the Sidecar mobile viewport bounds.

The backend and native Companion policy accept 320x180 through 1920x1920
(even dimensions). Keep the Sidecar's input validation aligned so short
landscape/portrait layouts don't get rejected after signaling validation.
"""
from pathlib import Path
import unittest


ROOT = Path(__file__).resolve().parents[1]
SIDECAR = ROOT / "inrealm_stream_sidecar.py"


class MobileViewportBoundsContract(unittest.TestCase):
    def test_sidecar_matches_companion_minimum_height(self):
        source = SIDECAR.read_text(encoding="utf-8")
        self.assertIn("320 <= width <= 1920 and 180 <= height <= 1920", source)
        self.assertNotIn("320 <= width <= 1920 and 320 <= height <= 1920", source)


if __name__ == "__main__":
    unittest.main()
