#!/usr/bin/env python3
# $LicenseInfo:firstyear=2026&license=viewerlgpl$
# InRealm Viewer Source Code
# Copyright (C) 2026, InRealm contributors.
# Licensed under the GNU Lesser General Public License, version 2.1.
# $/LicenseInfo$

"""Execute _add_inrealm_sidecar from viewer_manifest.py against real temp files."""
import ast
import contextlib
import pathlib
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[2]


class FakeManifest:
    def __init__(self):
        self.copied = []  # list of (src_abs, dst_rel)
        self._stack = []

    @contextlib.contextmanager
    def prefix(self, src="", dst=""):
        self._stack.append((src, dst))
        try:
            yield
        finally:
            self._stack.pop()

    def path(self, name):
        src_root = self._stack[-1][0]
        dst_root = self._stack[-1][1]
        src_abs = pathlib.Path(src_root) / name
        assert src_abs.exists(), f"missing required source {src_abs}"
        if src_abs.is_dir():
            for f in sorted(src_abs.rglob("*")):
                if f.is_file():
                    self.copied.append((f, dst_root + "/" + str(pathlib.PurePosixPath(f.relative_to(src_root).as_posix()))))
        else:
            self.copied.append((src_abs, dst_root + "/" + name))


def main():
    tree = ast.parse((ROOT / "indra/newview/viewer_manifest.py").read_text())
    fn = next(n for n in tree.body if isinstance(n, ast.FunctionDef) and n.name == "_add_inrealm_sidecar")
    ns = {}
    exec(compile(ast.Module(body=[fn], type_ignores=[]), "viewer_manifest.py", "exec"), ns)
    add_fn = ns["_add_inrealm_sidecar"]

    with tempfile.TemporaryDirectory() as td:
        base = pathlib.Path(td)
        src = base / "sidecar_src"
        (src / "tests").mkdir(parents=True)
        (src / "__pycache__").mkdir()
        for f in ("inrealm_stream_sidecar.py", "requirements.txt", "README.md", "requirements-dev.txt", "tests/test_x.py", "__pycache__/x.pyc"):
            (src / f).write_text("dummy")

        m = FakeManifest()
        add_fn(m, str(src), None)
        rels = sorted(dst for _, dst in m.copied)
        assert rels == sorted([
            "sidecar/inrealm_stream_sidecar.py",
            "sidecar/requirements.txt",
            "sidecar/README.md",
        ]), rels

        # Frozen dir without exe must NOT be copied; with exe must be overlaid.
        fr_bad = base / "fr_bad"
        fr_bad.mkdir()
        (fr_bad / "some.dll").write_text("x")
        m2 = FakeManifest()
        add_fn(m2, str(src), str(fr_bad))
        assert all("some.dll" not in dst for _, dst in m2.copied)

        fr_ok = base / "fr_ok"
        (fr_ok / "_internal").mkdir(parents=True)
        (fr_ok / "inrealm-stream-sidecar.exe").write_text("exe")
        (fr_ok / "_internal" / "av.dll").write_text("dll")
        (fr_ok / "README.md").write_text("duplicate README")
        (fr_ok / "INSTALL.txt").write_text("install")
        m3 = FakeManifest()
        add_fn(m3, str(src), str(fr_ok))
        dsts = sorted(dst for _, dst in m3.copied)
        assert "sidecar/inrealm-stream-sidecar.exe" in dsts
        assert "sidecar/_internal/av.dll" in dsts
        assert "sidecar/INSTALL.txt" in dsts
        assert dsts.count("sidecar/README.md") == 1
        assert not any("test_" in dst or "__pycache__" in dst for dst in dsts)

    print("viewer_manifest Sidecar packaging tests OK")


if __name__ == "__main__":
    sys.exit(main())
