# Copyright (C) 2026 half144 and PS5 React contributors
# SPDX-License-Identifier: GPL-3.0-or-later
# Additional attribution term: see LICENSE-ATTRIBUTION.
"""Offline PS4 build of the Overdrive store through the Open Orbis toolchain.

The React engine, the JS bundle and the staged data tree are shared with the PS5 build
(tools/build_ps5.py); the native host is native/ps4. RAR and oversized 7z extraction runs
the rar_worker driver in-process (the console cannot start processes), so the engine links
the UnRAR library too and the staged tree carries its license in notices/. The console
bring-up plan and the per-component status live in docs/PS4.md. The staged tree ends up as
a homebrew folder (eboot.bin) and a fake PKG built with the toolchain's PkgTool.
"""
import argparse
import json
import os
import struct
import shutil
from pathlib import Path

from common import ROOT, run, dependency, bundle, layouts, layout_directory, resource_files, stb_image, digest
from ca_bundle import ca_bundle
from rar_worker import unrar_source, SOURCES as UNRAR_SOURCES
from text_fonts import harfbuzz, sheenbidi

BUILD = None


def param_sfo(path, title, title_id, content_id, version):
    """The console's game metadata; the entry set and sizes follow LibOrbisPkg's gd default."""
    def text(value, max_len):
        payload = value.encode() + b"\0"
        return 0x0204, payload, max_len

    def number(value):
        return 0x0404, struct.pack("<I", value), 4

    entries = [
        ("APP_TYPE", number(0)),
        ("APP_VER", text(version, 8)),
        ("ATTRIBUTE", number(0)),
        ("CATEGORY", text("gd", 4)),
        ("CONTENT_ID", text(content_id, 48)),
        ("DOWNLOAD_DATA_SIZE", number(0)),
        ("PARENTAL_LEVEL", number(1)),
        ("TITLE", text(title, 128)),
        ("TITLE_ID", text(title_id, 12)),
        ("SYSTEM_VER", number(0)),
        ("VERSION", text(version, 8)),
    ]
    key_table = bytearray()
    key_offsets = []
    for key, *_ in entries:
        key_offsets.append(len(key_table))
        key_table += key.encode() + b"\0"
    while len(key_table) % 4:
        key_table += b"\0"
    data_table = bytearray()
    index = bytearray()
    for key_offset, (key, (fmt, payload, max_len)) in zip(key_offsets, entries):
        index += struct.pack("<HHIII", key_offset, fmt, len(payload), max_len, len(data_table))
        data_table += payload + b"\0" * (max_len - len(payload))
        while len(data_table) % 4:
            data_table += b"\0"
    while len(index) % 4:
        index += b"\0"
    blob = struct.pack("<4sIIII", b"\0PSF", 0x00000101, 20 + len(index), 20 + len(index) + len(key_table), len(entries))
    blob += bytes(index) + bytes(key_table) + bytes(data_table)
    path.write_bytes(blob)


def content_id_for(title_id, config):
    return f"IV0000-{title_id}_00-{config['contentId'].split('-')[-1]}"


def ps4_version(config):
    numbers = [int(x) for x in config["version"].split(".")]
    return f"{numbers[0]:02d}.{numbers[1]:02d}"


def pkg_project(app, content_id):
    files, tree = [], []

    def walk(directory, relative, depth):
        children = sorted(directory.iterdir(), key=lambda p: (not p.is_dir(), p.name))
        pad = "\t" * depth
        for child in children:
            if child.is_dir():
                name = f"{relative}/{child.name}" if relative else child.name
                tree.append(f"{pad}\t<dir targ_name=\"{child.name}\">")
                walk(child, name, depth + 1)
                tree.append(f"{pad}\t</dir>")
            else:
                files.append(f"{relative}/{child.name}" if relative else child.name)

    walk(app, "", 2)
    body = "\n".join(f'\t\t<file targ_path="{name}" orig_path="{name}" />' for name in files)
    return f'''<?xml version="1.0"?>
<psproject xmlns:xsd="http://www.w3.org/2001/XMLSchema" xmlns:xsi="http://www.w3.org/2001/XMLSchema-instance" fmt="gp4" version="1000">
\t<volume>
\t\t<volume_type>pkg_ps4_app</volume_type>
\t\t<volume_id>PS4VOLUME</volume_id>
\t\t<volume_ts>2026-12-13 00:00:00</volume_ts>
\t\t<package content_id="{content_id}" passcode="00000000000000000000000000000000" storage_type="digital50" app_type="full" />
\t\t<chunk_info chunk_count="1" scenario_count="1">
\t\t\t<chunks>
\t\t\t\t<chunk id="0" layer_no="0" label="Chunk #0" />
\t\t\t</chunks>
\t\t\t<scenarios default_id="0">
\t\t\t\t<scenario id="0" type="sp" initial_chunk_count="1" label="Scenario #0">0</scenario>
\t\t\t</scenarios>
\t\t</chunk_info>
\t</volume>
\t<files img_no="0">
{body}
\t</files>
\t<rootdir>
{chr(10).join(tree)}
\t</rootdir>
</psproject>
'''


def main():
    global BUILD
    parser = argparse.ArgumentParser()
    source = parser.add_mutually_exclusive_group()
    source.add_argument("--app", default="starter")
    source.add_argument("--app-dir", type=Path)
    parser.add_argument("--title-id", help="Override the PS4 homebrew title ID for the staged folder name")
    parser.add_argument("--toolchain", type=Path, help="Open Orbis toolchain root; defaults to $OO_PS4_TOOLCHAIN")
    parser.add_argument("--ffmpeg", type=Path, help="PS4 FFmpeg port prefix; required only with --video")
    parser.add_argument("--video", action="store_true", help="Link the FFmpeg port (needs --ffmpeg)")
    args = parser.parse_args()

    toolchain = args.toolchain or os.environ.get("OO_PS4_TOOLCHAIN") or None
    if not toolchain:
        raise SystemExit("Set OO_PS4_TOOLCHAIN to the Open Orbis-PS4-Toolchain root (docs/PS4.md)")
    toolchain = Path(toolchain).resolve()
    if shutil.which("clang") is None or shutil.which("ld.lld") is None:
        raise SystemExit("clang and ld.lld must be on PATH; install LLVM separately (the Open Orbis release ships no compiler)")
    if args.video and not args.ffmpeg:
        raise SystemExit("--video needs --ffmpeg pointing at the PS4 FFmpeg port prefix")

    app_dir = (args.app_dir.resolve() if args.app_dir else ROOT / "apps" / args.app)
    BUILD = ROOT / ".build" / app_dir.name / "ps4"
    for directory in (BUILD, BUILD / "runtime"):
        directory.mkdir(parents=True, exist_ok=True)

    hui = dependency("platform")
    er = dependency("embeddedReact")
    quickjs = dependency("quickjsSource")
    unrar = unrar_source()
    worker_sources = [unrar / f"{name}.cpp" for name in UNRAR_SOURCES]
    driver_sources = [ROOT / "native/rar_worker/rar_worker.cpp", ROOT / "native/rar_worker/sevenzip.cpp"]
    _, config, generated = bundle(app_dir, er)
    title = args.title_id or config["titleId"]
    app_layouts = layouts(config)
    layout_dirs = [layout_directory(generated, layout) for layout in app_layouts]
    bundle_bytes = (layout_dirs[0] / "app.bundle.js").read_bytes()
    (layout_dirs[0] / "bundle.generated.c").write_text(
        "const char ps4_react_bundle[] = {" + ",".join(str(x) for x in bundle_bytes) + ",0};\n"
        "const unsigned long ps4_react_bundle_length = sizeof ps4_react_bundle - 1;\n")
    env = dict(os.environ, OO_PS4_TOOLCHAIN=str(toolchain))

    configure = ["cmake", "-S", ROOT / "native/ps4", "-B", BUILD / "runtime",
                 "-DCMAKE_TOOLCHAIN_FILE=" + str(ROOT / "native/ps4/toolchain-openorbis.cmake"),
                 f"-DOO_PS4_TOOLCHAIN={toolchain}",
                 f"-DFETCHCONTENT_SOURCE_DIR_QUICKJS={quickjs}",
                 f"-DER_ROOT={er}", f"-DHUI_ROOT={hui}", f"-DAPP_GENERATED={generated}",
                 f"-DAPP_LAYOUT={layout_dirs[0]}",
                 f"-DAPP_LAYOUT_WIDTH={app_layouts[0][0]}", f"-DAPP_LAYOUT_HEIGHT={app_layouts[0][1]}",
                 f"-DSTB_IMAGE_DIR={stb_image()}", f"-DHB_ROOT={harfbuzz()}", f"-DSB_ROOT={sheenbidi()}",
                 f"-DUNRAR_SOURCE={unrar}",
                 f"-DRAREXTRACT_SOURCES={';'.join(str(p) for p in [*worker_sources, *driver_sources])}",
                 f"-DRAREXTRACT_DRIVER={';'.join(str(p) for p in driver_sources)}",
                 "-DCMAKE_BUILD_TYPE=Release"]
    if args.video:
        configure += ["-DPS4_REACT_VIDEO=ON", f"-DFFMPEG_PREFIX={args.ffmpeg}"]
    run(configure, env=env, log=BUILD / "configure.log")
    run(["cmake", "--build", BUILD / "runtime", "--target", "overdrive-ps4", "-j", "6"],
        env=env, log=BUILD / "build.log")

    elf = BUILD / "runtime/overdrive-ps4.elf"
    if not elf.exists():
        raise SystemExit("The build produced no overdrive-ps4.elf; see .build/" + app_dir.name + "/ps4/runtime/build.log")
    app = ROOT / "dist" / f"{title}-ps4"
    shutil.rmtree(app, ignore_errors=True)
    app.mkdir(parents=True)
    for relative, source in resource_files(app_dir, config).items():
        target = app / relative
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(source, target)
    fonts = sorted((generated / "fonts").glob("*"))
    if fonts:
        (app / "fonts").mkdir()
        for font in fonts:
            shutil.copy2(font, app / "fonts" / font.name)
    for path in sorted([*(app_dir / "sce_sys").glob("*.png"), *(app_dir / "sce_sys").glob("*.dds")]):
        target = app / "sce_sys" / path.name
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(path, target)
    version = ps4_version(config)
    content_id = content_id_for(title, config)
    param_sfo(app / "sce_sys/param.sfo", config["name"], title, content_id, version)
    (app / "certs").mkdir()
    shutil.copy2(ca_bundle(), app / "certs/cacert.pem")
    notices = app / "notices"
    notices.mkdir()
    shutil.copy2(ROOT / "licenses/Noto-fonts-LICENSE.txt", notices / "Noto-fonts-LICENSE.txt")
    shutil.copy2(unrar / "license.txt", notices / "unRAR-license.txt")
    shutil.copy2(ROOT / "LICENSE", notices / "overdrive-LICENSE")
    shutil.copy2(ROOT / "LICENSE-ATTRIBUTION", notices / "overdrive-LICENSE-ATTRIBUTION")
    shutil.copy2(ROOT / "NOTICE", notices / "overdrive-NOTICE")
    shutil.copy2(hui / "LICENSE", notices / "ps5-homebrew-ui-LICENSE")
    shutil.copy2(er / "LICENSE", notices / "embedded-react-LICENSE")
    shutil.copy2(er / "engine/LICENSE", notices / "embedded-react-engine-LICENSE")
    shutil.copy2(quickjs / "LICENSE", notices / "QuickJS-LICENSE")
    shutil.copy2(harfbuzz() / "COPYING", notices / "harfbuzz-COPYING")
    shutil.copy2(sheenbidi() / "LICENSE", notices / "SheenBidi-LICENSE")
    shutil.copy2(ROOT / "licenses/material-sounds-NOTICE.txt", notices / "material-sounds-NOTICE.txt")
    shutil.copy2(ROOT / "licenses/ArtCNN-LICENSE", notices / "ArtCNN-LICENSE")
    shutil.copy2(ROOT / "licenses/Anime4K-LICENSE", notices / "Anime4K-LICENSE")
    stb = (stb_image() / "stb_image.h").read_text()
    (notices / "stb_image-LICENSE").write_text(stb[stb.index("This software is available under 2 licenses"):])
    for entry in json.loads((ROOT / "licenses/archives-SOURCES.json").read_text()):
        shutil.copy2(ROOT / "licenses" / entry["file"], notices / entry["file"])
    shutil.copy2(ROOT / "licenses/archives-SOURCES.json", notices / "archives-SOURCES.json")

    fself = toolchain / "bin/linux/create-fself"
    run([str(fself), "-in", str(elf), "-out", str(BUILD / "overdrive.oelf"), "-eboot", str(app / "eboot.bin")],
        env=env, log=BUILD / "fself.log")
    project = app / "overdrive.gp4"
    project.write_text(pkg_project(app, content_id))
    pkg_dir = BUILD / "pkg"
    shutil.rmtree(pkg_dir, ignore_errors=True)
    pkg_dir.mkdir(parents=True)
    run([str(toolchain / "bin/linux/PkgTool.Core"), "pkg_build", str(project), str(pkg_dir)],
        env=env, log=BUILD / "pkg.log")
    packages = sorted(pkg_dir.glob("*.pkg"))
    if not packages:
        raise SystemExit("PkgTool produced no .pkg; see .build/" + app_dir.name + "/ps4/pkg.log")
    pkg = packages[0]
    destination = ROOT / "dist" / f"{title}-ps4.pkg"
    shutil.move(str(pkg), destination)
    project.unlink()
    receipt = {"title": title, "app": app_dir.name, "platform": "ps4", "toolchain": str(toolchain),
               "config": config, "hardware_tested": False, "content_id": content_id, "version": version,
               "bundle_sha256": {d.name: digest(d / "app.bundle.js") for d in layout_dirs},
               "eboot_bin_sha256": digest(app / "eboot.bin"), "pkg_sha256": digest(destination),
               "files": {str(p.relative_to(app)): digest(p) for p in sorted(app.rglob("*")) if p.is_file()}}
    (ROOT / "dist" / f"{title}-ps4.receipt.json").write_text(json.dumps(receipt, indent=2) + "\n")
    print(f"PS4 staging tree complete: {app}")
    print(f"Homebrew eboot.bin and fake PKG complete: {destination}")


if __name__ == "__main__":
    main()
