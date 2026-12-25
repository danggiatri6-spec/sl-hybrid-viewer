#!/usr/bin/env python3
# $LicenseInfo:firstyear=2026&license=viewerlgpl$
# InRealm Viewer Source Code
# Copyright (C) 2026, InRealm contributors.
# Licensed under the GNU Lesser General Public License, version 2.1.
# $/LicenseInfo$

"""Generate .inrealm fixture archives for the local scene pack unit tests.

Builds raw ZIP bytes directly so malformed / hostile archives (zip-slip,
symlinks, encrypted flags, bad CRC, compression ratio, ZIP64 markers, ...)
can be produced deterministically without any third-party library.
"""
import json
import struct
import sys
import zlib
from pathlib import Path

PNG_MAGIC = b"\x89PNG\r\n\x1a\n"


def png_bytes(width=4, height=2, corrupt=False):
    data = PNG_MAGIC if not corrupt else b"NOTAPNG!"
    ihdr_data = struct.pack(">II", width, height) + bytes([8, 6, 0, 0, 0])
    chunk = struct.pack(">I", len(ihdr_data)) + b"IHDR" + ihdr_data
    crc = zlib.crc32(b"IHDR" + ihdr_data) & 0xFFFFFFFF
    return data + chunk + struct.pack(">I", crc)


def jpeg_bytes(width=4, height=2):
    # SOI + APP0 stub + SOF0 (height, width) + EOI
    app0 = b"\xff\xe0" + struct.pack(">H", 5) + b"JFIF\x00"
    sof0 = b"\xff\xc0" + struct.pack(">HBHHB", 8, 8, height, width, 1) + b"\x01\x11\x00"
    return b"\xff\xd8" + app0 + sof0 + b"\xff\xd9"


def webp_bytes():
    body = b"WEBP" + b"VP8 " + struct.pack("<I", 4) + b"\x00\x00\x00\x00"
    return b"RIFF" + struct.pack("<I", len(body)) + body


def glb_bytes(asset_version="2.0", extra=None, bad_length=False, bin_chunk=True, first_chunk_bin=False):
    doc = {"asset": {"version": asset_version}}
    if extra:
        doc.update(extra)
    j = json.dumps(doc, separators=(",", ":")).encode("utf-8")
    j += b" " * ((4 - len(j) % 4) % 4)
    total = 12 + 8 + len(j)
    chunks = struct.pack("<II", len(j), 0x4E4F534A) + j
    if first_chunk_bin:
        chunks = struct.pack("<II", 4, 0x004E4942) + b"\x00\x00\x00\x00" + chunks
        total += 12
    if bin_chunk:
        b = b"\x00\x00\x00\x00"
        total += 8 + len(b)
        chunks += struct.pack("<II", len(b), 0x004E4942) + b
    declared = total + (4 if bad_length else 0)
    return b"glTF" + struct.pack("<II", 2, declared) + chunks


def build_zip(entries, comment=b""):
    out = bytearray()
    central = []
    for e in entries:
        name = e["name"].encode("utf-8") if isinstance(e["name"], str) else e["name"]
        data = e.get("data", b"")
        method = e.get("method", 0)
        flags = e.get("flags", 0)
        crc = e.get("crc", zlib.crc32(data) & 0xFFFFFFFF)
        if e.get("symlink"):
            ext = (0o120777 << 16)
        else:
            ext = e.get("external_attr", (0o040755 << 16) if name.endswith(b"/") else (0o100644 << 16))
        if method == 8:
            co = zlib.compressobj(6, zlib.DEFLATED, -15)
            comp = co.compress(data) + co.flush()
        else:
            comp = data
        comp_size = e.get("comp_size_override", len(comp))
        uncomp_size = e.get("uncomp_size_override", len(data))
        local_off = len(out)
        out += struct.pack("<IHHHHHIIIHH", 0x04034B50, 20, flags, method, 0, 0, crc,
                           comp_size, uncomp_size, len(name), 0) + name + comp
        central.append(struct.pack("<IHHHHHHIIIHHHHHII", 0x02014B50, 0x031E, 20, flags, method,
                                   0, 0, crc, comp_size, uncomp_size, len(name), 0, 0, 0, 0, ext,
                                   local_off) + name)
    cd_off = len(out)
    cd = b"".join(central)
    out += cd
    out += struct.pack("<IHHHHIIH", 0x06054B50, 0, 0, len(central), len(central), len(cd), cd_off,
                       len(comment)) + comment
    return bytes(out)


def manifest_bytes(obj):
    return (json.dumps(obj, ensure_ascii=False, indent=2, allow_nan=False) + "\n").encode("utf-8")


def scene_obj(scene_id="scene_demo", title="Demo Scene"):
    return {"id": scene_id, "title": title}


def v1_manifest(scene_id="scene_demo", title="Demo Scene", model_asset="assets/models/scene.glb",
                extra_content=None):
    content = {"models": [{"id": "main_scene", "name": title, "asset": model_asset,
                           "position": [0, 0, 0], "rotation": [0, 0, 0, 1], "scale": [1, 1, 1]}]}
    if extra_content:
        content.update(extra_content)
    return {"format": "inrealm-scene-pack", "formatVersion": 1, "scene": scene_obj(scene_id, title),
            "content": content}


def v2_manifest(scene_id="scene_terrain", title="Terrain Scene", with_splat=True, with_models=False,
                layer_fields=None, water="water/water.json"):
    manifest = {
        "format": "inrealm-scene-pack",
        "formatVersion": 2,
        "scene": scene_obj(scene_id, title),
        "environment": {"useSlNativeSky": True, "useSlNativeLighting": True, "weather": "clear",
                        "weatherIntensity": 0.0},
        "terrain": {
            "heightmap": "terrain/heightmap.png",
            "sizeMeters": [128.0, 128.0],
            "heightRangeMeters": [-4.0, 28.0],
            "skirtDepthMeters": 8.0,
            "materials": {"sand": {"roughness": 0.88}, "grass": {"roughness": 0.82},
                          "rock": {"roughness": 0.92}},
            "enableLocalCollision": False,
        },
    }
    if with_splat:
        manifest["terrain"]["splatmap"] = "terrain/splatmap.png"
    if water is not None:
        manifest["water"] = water
    if with_models:
        manifest["content"] = {"models": [{"id": "main_scene", "name": "Main", "asset": "assets/models/scene.glb",
                                           "position": [0, 0, 0], "rotation": [0, 0, 0, 1], "scale": [1, 1, 1]}]}
    if layer_fields:
        manifest.update(layer_fields)
    return manifest


def main():
    out_dir = Path(sys.argv[1])
    out_dir.mkdir(parents=True, exist_ok=True)
    manifests_dir = out_dir / "manifests"
    manifests_dir.mkdir(exist_ok=True)
    expect = {}

    def emit(name, entries, expect_ok, error_substr=""):
        (out_dir / f"{name}.inrealm").write_bytes(build_zip(entries))
        expect[name] = {"ok": expect_ok, "error": error_substr}

    glb = glb_bytes()
    glb2 = glb_bytes(extra={"scene": 0})  # different payload, still valid
    height_png = png_bytes(8, 8)
    splat_png = png_bytes(8, 8)
    env_png = png_bytes(4, 2)
    env_jpg = jpeg_bytes(4, 2)
    env_webp = webp_bytes()
    water_json = b'{"localWaterLevelMeters":0.0,"sizeMeters":[128,128],"waveAmplitude":0.15}\n'

    # ---------------- valid packs ----------------
    m = v1_manifest()
    (manifests_dir / "v1_models.json").write_bytes(manifest_bytes(m))
    emit("v1_models", [{"name": "manifest.json", "data": manifest_bytes(m)},
                       {"name": "assets/models/scene.glb", "data": glb}], True)

    emit("v1_models_deflate", [{"name": "manifest.json", "data": manifest_bytes(m), "method": 8},
                               {"name": "assets/models/scene.glb", "data": glb, "method": 8}], True)

    m_env = v1_manifest(scene_id="scene_env", title="Env Scene",
                        extra_content={"environment": {"type": "equirectangular",
                                                       "image": "assets/environment/sky.png",
                                                       "rotationDegrees": 45, "exposure": 1.0},
                                       "thumbnail": "thumbnails/scene.png"})
    emit("v1_env", [{"name": "manifest.json", "data": manifest_bytes(m_env)},
                    {"name": "assets/models/scene.glb", "data": glb},
                    {"name": "assets/environment/sky.png", "data": env_png},
                    {"name": "thumbnails/scene.png", "data": png_bytes(4, 4)}], True)

    m_env_jpg = {"format": "inrealm-scene-pack", "formatVersion": 1, "scene": scene_obj("scene_env_jpg", "Env JPG"),
                 "content": {"environment": {"type": "equirectangular", "image": "assets/environment/sky.jpg"}}}
    emit("v1_env_jpg", [{"name": "manifest.json", "data": manifest_bytes(m_env_jpg)},
                        {"name": "assets/environment/sky.jpg", "data": env_jpg}], True)

    m_env_webp = {"format": "inrealm-scene-pack", "formatVersion": 1, "scene": scene_obj("scene_env_webp", "Env WebP"),
                  "content": {"environment": {"type": "equirectangular", "image": "assets/environment/sky.webp"}}}
    emit("v1_env_webp", [{"name": "manifest.json", "data": manifest_bytes(m_env_webp)},
                         {"name": "assets/environment/sky.webp", "data": env_webp}], True)

    m_v2 = v2_manifest(layer_fields={"min_z": -10.0, "max_z": 80.0, "layer_radius_z": 40.0,
                                     "footprint_xy": [[0, 0], [128, 0], [128, 128], [0, 128]],
                                     "audio_stream_url": "https://stream.example/floor.mp3",
                                     "hide_outside_parcel": True, "ocean_enabled": True,
                                     "ground_type": "grassland", "env_settings": {"wave": 0.4}})
    (manifests_dir / "v2_terrain.json").write_bytes(manifest_bytes(m_v2))
    v2_entries = [{"name": "manifest.json", "data": manifest_bytes(m_v2)},
                  {"name": "terrain/heightmap.png", "data": height_png},
                  {"name": "terrain/splatmap.png", "data": splat_png},
                  {"name": "water/water.json", "data": water_json}]
    emit("v2_terrain", v2_entries, True)
    emit("v2_terrain_deflate", [dict(e, method=8) for e in v2_entries], True)

    m_v2m = v2_manifest(scene_id="scene_terrain_models", title="Terrain + Models", with_splat=False,
                        with_models=True)
    emit("v2_models", [{"name": "manifest.json", "data": manifest_bytes(m_v2m)},
                       {"name": "terrain/heightmap.png", "data": height_png},
                       {"name": "water/water.json", "data": water_json},
                       {"name": "assets/models/scene.glb", "data": glb}], True)

    m_v2_opt = {"format": "inrealm-scene-pack", "formatVersion": 2, "scene": scene_obj("scene_opt", "Optional GLB"),
                "water": "water/water.json", "objects": {"optionalGlb": "objects/extra.glb"}}
    emit("v2_optional_glb", [{"name": "manifest.json", "data": manifest_bytes(m_v2_opt)},
                             {"name": "water/water.json", "data": water_json},
                             {"name": "objects/extra.glb", "data": glb}], True)

    m_water_only = {"format": "inrealm-scene-pack", "formatVersion": 2,
                    "scene": scene_obj("scene_water", "Water Only"), "water": "water/water.json"}
    emit("v2_water_only", [{"name": "manifest.json", "data": manifest_bytes(m_water_only)},
                           {"name": "water/water.json", "data": water_json}], True)

    # Directory entries are allowed when a referenced file lives under them.
    emit("v2_with_dir_entries", [{"name": "manifest.json", "data": manifest_bytes(m_v2)},
                                 {"name": "terrain/"},
                                 {"name": "terrain/heightmap.png", "data": height_png},
                                 {"name": "terrain/splatmap.png", "data": splat_png},
                                 {"name": "water/"},
                                 {"name": "water/water.json", "data": water_json}], True)

    # Replacement fixtures: same scene id, different title + different asset path/content.
    m_a = v1_manifest(scene_id="scene_replace", title="Original Title")
    emit("v1_replace_a", [{"name": "manifest.json", "data": manifest_bytes(m_a)},
                          {"name": "assets/models/scene.glb", "data": glb}], True)
    m_b = v1_manifest(scene_id="scene_replace", title="Replaced Title", model_asset="assets/models/v2.glb")
    emit("v1_replace_b", [{"name": "manifest.json", "data": manifest_bytes(m_b)},
                          {"name": "assets/models/v2.glb", "data": glb2}], True)

    # ---------------- invalid packs ----------------
    emit("zip_slip", [{"name": "manifest.json", "data": manifest_bytes(m)},
                      {"name": "assets/models/scene.glb", "data": glb},
                      {"name": "../evil.txt", "data": b"evil"}], False, "unsafe archive entry path")

    emit("abs_path", [{"name": "manifest.json", "data": manifest_bytes(m)},
                      {"name": "assets/models/scene.glb", "data": glb},
                      {"name": "/abs.txt", "data": b"x"}], False, "unsafe archive entry path")

    emit("symlink_entry", [{"name": "manifest.json", "data": manifest_bytes(m)},
                           {"name": "assets/models/scene.glb", "data": glb},
                           {"name": "assets/link", "data": b"/etc/passwd", "symlink": True}],
         False, "symbolic links")

    emit("unreferenced", [{"name": "manifest.json", "data": manifest_bytes(m)},
                          {"name": "assets/models/scene.glb", "data": glb},
                          {"name": "assets/models/extra.glb", "data": glb}],
         False, "unreferenced")

    emit("missing_asset", [{"name": "manifest.json", "data": manifest_bytes(m)}],
         False, "missing assets")

    emit("duplicate_entry", [{"name": "manifest.json", "data": manifest_bytes(m)},
                             {"name": "assets/models/scene.glb", "data": glb},
                             {"name": "assets/models/scene.glb", "data": glb}],
         False, "duplicate archive entry")

    emit("encrypted_entry", [{"name": "manifest.json", "data": manifest_bytes(m)},
                             {"name": "assets/models/scene.glb", "data": glb, "flags": 1}],
         False, "encrypted")

    emit("unsupported_method", [{"name": "manifest.json", "data": manifest_bytes(m)},
                                {"name": "assets/models/scene.glb", "data": glb, "method": 12}],
         False, "unsupported ZIP compression method")

    emit("bad_crc", [{"name": "manifest.json", "data": manifest_bytes(m)},
                     {"name": "assets/models/scene.glb", "data": glb, "crc": 123456}],
         False, "CRC mismatch")

    emit("bad_glb_length", [{"name": "manifest.json", "data": manifest_bytes(m)},
                            {"name": "assets/models/scene.glb", "data": glb_bytes(bad_length=True)}],
         False, "correct declared length")

    emit("bad_glb_first_bin", [{"name": "manifest.json", "data": manifest_bytes(m)},
                               {"name": "assets/models/scene.glb", "data": glb_bytes(first_chunk_bin=True)}],
         False, "JSON chunk must be first")

    emit("bad_gltf_version", [{"name": "manifest.json", "data": manifest_bytes(m)},
                              {"name": "assets/models/scene.glb", "data": glb_bytes(asset_version="1.0")}],
         False, "asset.version must be 2.0")

    m_gltf = v1_manifest(scene_id="scene_gltf", title="GLTF", model_asset="assets/models/scene.gltf")
    emit("gltf_external_uri", [{"name": "manifest.json", "data": manifest_bytes(m_gltf)},
                               {"name": "assets/models/scene.gltf",
                                "data": json.dumps({"asset": {"version": "2.0"},
                                                    "buffers": [{"uri": "scene.bin", "byteLength": 4}]}).encode()}],
         False, "external URI")
    emit("gltf_data_uri", [{"name": "manifest.json", "data": manifest_bytes(m_gltf)},
                           {"name": "assets/models/scene.gltf",
                            "data": json.dumps({"asset": {"version": "2.0"},
                                                "buffers": [{"uri": "data:application/octet-stream;base64,AAAA",
                                                             "byteLength": 4}]}).encode()}],
         True)

    emit("bad_png_sig", [{"name": "manifest.json", "data": manifest_bytes(m_v2)},
                         {"name": "terrain/heightmap.png", "data": b"NOTPNG!!" + b"\x00" * 32},
                         {"name": "terrain/splatmap.png", "data": splat_png},
                         {"name": "water/water.json", "data": water_json}],
         False, "invalid PNG signature")

    emit("env_not_2to1", [{"name": "manifest.json", "data": manifest_bytes(m_env)},
                          {"name": "assets/models/scene.glb", "data": glb},
                          {"name": "assets/environment/sky.png", "data": png_bytes(4, 3)},
                          {"name": "thumbnails/scene.png", "data": png_bytes(4, 4)}],
         False, "2:1")

    emit("manifest_wrong_format", [{"name": "manifest.json",
                                    "data": manifest_bytes({"format": "other", "formatVersion": 1,
                                                            "scene": scene_obj(), "content": {"models": []}})},
                                   {"name": "assets/models/scene.glb", "data": glb}],
         False, "unsupported Scene Pack format")

    emit("manifest_unknown_version", [{"name": "manifest.json",
                                       "data": manifest_bytes({"format": "inrealm-scene-pack",
                                                               "formatVersion": 3,
                                                               "scene": scene_obj(),
                                                               "content": {"models": []}})},
                                      {"name": "assets/models/scene.glb", "data": glb}],
         False, "unsupported Scene Pack formatVersion")

    m_extra_key = dict(m)
    m_extra_key["terrain"] = {"heightmap": "terrain/heightmap.png"}
    emit("manifest_v1_extra_key", [{"name": "manifest.json", "data": manifest_bytes(m_extra_key)},
                                   {"name": "assets/models/scene.glb", "data": glb}],
         False, "unsupported field")

    emit("manifest_bad_json", [{"name": "manifest.json", "data": b"{not json"},
                                {"name": "assets/models/scene.glb", "data": glb}],
         False, "not valid JSON")

    emit("no_manifest", [{"name": "assets/models/scene.glb", "data": glb}],
         False, "missing manifest.json")

    emit("empty_zip", [], False, "file count")

    emit("v2_unknown_terrain_field", [{"name": "manifest.json", "data": manifest_bytes(
        {**m_v2, "terrain": {**m_v2["terrain"], "foo": 1}})},
        {"name": "terrain/heightmap.png", "data": height_png},
        {"name": "terrain/splatmap.png", "data": splat_png},
        {"name": "water/water.json", "data": water_json}],
         False, "terrain contains unsupported field")

    emit("water_traversal", [{"name": "manifest.json", "data": manifest_bytes(
        {**m_water_only, "water": "water/../secret.json"})},
        {"name": "water/secret.json", "data": water_json}],
         False, "water config")

    emit("audio_bad_scheme", [{"name": "manifest.json", "data": manifest_bytes(v2_manifest(
        scene_id="scene_audio", title="Audio", layer_fields={"audio_stream_url": "ftp://example.com/a.mp3"}))},
        {"name": "terrain/heightmap.png", "data": height_png},
        {"name": "terrain/splatmap.png", "data": splat_png},
        {"name": "water/water.json", "data": water_json}],
         False, "audio_stream_url")

    emit("v2_no_content", [{"name": "manifest.json", "data": manifest_bytes(
        {"format": "inrealm-scene-pack", "formatVersion": 2, "scene": scene_obj("scene_empty", "Empty"),
         "environment": {"useSlNativeSky": True}})},
        {"name": "assets/models/scene.glb", "data": glb}],
         False, "no scene content")

    emit("footprint_bad", [{"name": "manifest.json", "data": manifest_bytes(v2_manifest(
        scene_id="scene_fp", title="FP", layer_fields={"footprint_xy": [[0, 0], [1]]}))},
        {"name": "terrain/heightmap.png", "data": height_png},
        {"name": "terrain/splatmap.png", "data": splat_png},
        {"name": "water/water.json", "data": water_json}],
         False, "footprint_xy")

    emit("ratio_bomb", [{"name": "manifest.json", "data": manifest_bytes(m_v2)},
                        {"name": "terrain/heightmap.png", "data": height_png,
                         "comp_size_override": 4, "uncomp_size_override": 4 * 1024 * 1024},
                        {"name": "terrain/splatmap.png", "data": splat_png},
                        {"name": "water/water.json", "data": water_json}],
         False, "compression ratio")

    emit("oversize_file", [{"name": "manifest.json", "data": manifest_bytes(m_v2)},
                           {"name": "terrain/heightmap.png", "data": height_png,
                            "comp_size_override": 1024, "uncomp_size_override": 64 * 1024 * 1024 + 1},
                           {"name": "terrain/splatmap.png", "data": splat_png},
                           {"name": "water/water.json", "data": water_json}],
         False, "per-file limit")

    huge_entries = [{"name": "manifest.json", "data": manifest_bytes(m_v2)}]
    for i in range(5):
        huge_entries.append({"name": f"terrain/h{i}.png", "data": height_png,
                             "comp_size_override": 60 * 1024 * 1024,
                             "uncomp_size_override": 60 * 1024 * 1024})
    emit("oversize_total", huge_entries, False, "total uncompressed")

    unused_dir_entries = [{"name": "manifest.json", "data": manifest_bytes(m_v2)},
                          {"name": "terrain/heightmap.png", "data": height_png},
                          {"name": "terrain/splatmap.png", "data": splat_png},
                          {"name": "water/water.json", "data": water_json},
                          {"name": "extras/"}]
    emit("unused_directory", unused_dir_entries, False, "unused directory")

    big_manifest = dict(m)
    # > 1 MiB manifest (spaces inside a JSON string field keep it syntactically valid).
    big_manifest["scene"] = dict(big_manifest["scene"], description="x" * (1024 * 1024 + 16))
    emit("oversize_manifest", [{"name": "manifest.json", "data": manifest_bytes(big_manifest)},
                               {"name": "assets/models/scene.glb", "data": glb}],
         False, "manifest exceeds size limit")

    # ZIP64 marker in EOCD entries_total.
    zip64 = bytearray(build_zip([{"name": "manifest.json", "data": manifest_bytes(m)},
                                 {"name": "assets/models/scene.glb", "data": glb}]))
    # EOCD starts 22 bytes before the end (no comment).
    eocd_off = len(zip64) - 22
    zip64[eocd_off + 10:eocd_off + 12] = struct.pack("<H", 0xFFFF)
    zip64[eocd_off + 8:eocd_off + 10] = struct.pack("<H", 0xFFFF)
    (out_dir / "zip64_marker.inrealm").write_bytes(bytes(zip64))
    expect["zip64_marker"] = {"ok": False, "error": "ZIP64"}

    (out_dir / "not_a_zip.inrealm").write_bytes(b"this is definitely not a zip archive")
    expect["not_a_zip"] = {"ok": False, "error": "not a valid ZIP"}

    # A 4 MiB dummy file to exercise the archive-size cap without allocating it in git.
    # (Not generated here; tests cover size cap via declared entry sizes.)
    (out_dir / "expect.json").write_text(json.dumps(expect, indent=2), encoding="utf-8")
    print(f"generated {len(expect)} fixture archives in {out_dir}")


if __name__ == "__main__":
    main()
