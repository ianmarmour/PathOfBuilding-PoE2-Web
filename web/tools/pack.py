#!/usr/bin/env python3
"""Packs Path of Building's program files for the browser build.

The browser build runs the program from one directory, /app, laid out like an
installed copy: the files that upstream's release manifest ships (selected
by manifest.cfg, exactly as update_manifest.py selects them) with the
"default", "program", "tree" and "runtime" parts merged, plus:
  manifest.xml   the local manifest PoB reads for its version and update
                 check, generated for this deployment;
  installed.cfg  marks an installed copy, so user data goes to the user's
                 Documents folder (kept in the browser's IndexedDB).

Output (in --out):
  app/<name>            every file, served as is: images are fetched from
                        here when first used, and the in-app update check
                        reads manifest.xml and changed files from here;
  core.<hash>.pack.zst  every file except images, loaded into memory at
                        start (one request); .pack.gz when the zstd
                        command is missing;
  files.json            the index: version, the core pack, and for every
                        lazily fetched file its size, image extent and a
                        content hash used to version its URL.
"""

import argparse
import configparser
import fnmatch
import gzip
import hashlib
import json
import os
import pathlib
import shutil
import struct
import subprocess
import sys
import xml.etree.ElementTree as Et

# Fetched when first used instead of loaded at start
LAZY_SUFFIXES = {".png", ".jpg", ".jpeg", ".gif", ".dds", ".zst", ".bmp", ".webp"}
# Files fetched on demand that are larger than this are served in parts
# (<name>.part0, <name>.part1, ...), fetched at once and joined: some hosts
# limit the size of a file (Cloudflare's static assets to 25 MiB)
PART_SIZE = 20 << 20
# Platform-specific runtime files that have no meaning in the browser
SKIP_SUFFIXES = {".dll", ".exe"}

PACK_MAGIC = b"POBPACK1"


def exclude_file(patterns, path):
    return any(fnmatch.fnmatch(path.name, pattern) for pattern in patterns)


def exclude_directory(directories, path):
    return any(
        len(path.parts) <= 1 or all(a == b for a, b in zip(directory.split("/"), path.parts))
        for directory in directories
    )


def list_option(config, section, option):
    if not config.has_option(section, option):
        return set()
    return {entry for entry in map(str.strip, config[section][option].split(",")) if entry}


def select_files(repo):
    """The files a release ships, as update_manifest.py selects them."""
    config = configparser.ConfigParser()
    config.read(repo / "manifest.cfg")
    files = {}
    for section in config.sections():
        include_files = list_option(config, section, "include-files")
        include_dirs = list_option(config, section, "include-directories")
        exclude_files = list_option(config, section, "exclude-files")
        exclude_dirs = list_option(config, section, "exclude-directories")
        base = config[section]["path"]
        source = repo / base
        for path in sorted(source.glob("**/*.*")):
            rel = path.relative_to(repo)
            if not path.is_file():
                continue
            if rel.parts[0] == "web":  # the port and its build output
                continue
            if include_files and not exclude_file(include_files, rel):
                continue
            if include_dirs and not exclude_directory(include_dirs, rel):
                continue
            if exclude_files and exclude_file(exclude_files, rel):
                continue
            if exclude_dirs and exclude_directory(exclude_dirs, rel):
                continue
            if path.suffix.lower() in SKIP_SUFFIXES:
                continue
            name = path.relative_to(source).as_posix()
            files[name] = (section, path)
    return files


def image_info(imginfo, paths):
    if not paths:
        return {}
    result = subprocess.run(
        [imginfo], input="\n".join(str(p) for p in paths) + "\n",
        capture_output=True, text=True, check=True)
    info = {}
    for line in result.stdout.splitlines():
        path, w, h, layers = line.rsplit("\t", 3)
        info[path] = (int(w), int(h), int(layers))
    return info


def write_if_changed(path, data):
    if path.exists() and path.stat().st_size == len(data) and path.read_bytes() == data:
        return False
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_name(path.name + ".tmp")
    tmp.write_bytes(data)
    os.replace(tmp, path)
    return True


def sync_file(src, dst):
    if dst.exists():
        s, d = src.stat(), dst.stat()
        if s.st_size == d.st_size and int(s.st_mtime) == int(d.st_mtime):
            return
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(src, dst)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--repo", required=True, help="Path of Building repository")
    parser.add_argument("--out", required=True, help="output directory")
    parser.add_argument("--imginfo", required=True, help="the imginfo tool")
    parser.add_argument("--branch", default="web", help="branch name written to manifest.xml")
    args = parser.parse_args()

    repo = pathlib.Path(args.repo).resolve()
    out = pathlib.Path(args.out).resolve()
    app = out / "app"

    upstream = Et.parse(repo / "manifest.xml").getroot()
    version = upstream.find("Version").get("number")

    files = select_files(repo)
    contents = {}
    for name, (part, path) in files.items():
        contents[name] = path

    # The local manifest: version, the sources of this deployment (relative
    # URLs resolve against the deployment) and the files kept in memory.
    # Images are not listed: they are fetched on demand, and listing them
    # would make the update check download all of them to verify them.
    core_names = sorted(n for n in files if pathlib.PurePosixPath(n).suffix.lower() not in LAZY_SUFFIXES)
    lazy_names = sorted(n for n in files if n not in core_names)
    root = Et.Element("PoBVersion")
    Et.SubElement(root, "Version", number=version, branch=args.branch, platform="web")
    for part in ("default", "program", "runtime", "tree"):
        Et.SubElement(root, "Source", part=part, url="app/")
    for name in core_names:
        part = files[name][0]
        sha1 = hashlib.sha1(files[name][1].read_bytes()).hexdigest()
        Et.SubElement(root, "File", name=name.replace(" ", "{space}"), part=part, sha1=sha1)
    tree = Et.ElementTree(root)
    Et.indent(tree, "\t")
    manifest = Et.tostring(root, encoding="UTF-8", xml_declaration=True) + b"\n"

    generated = {
        "manifest.xml": manifest,
        "installed.cfg": b"",
    }

    # app/: every file, as served (large images in parts)
    core_set = set(core_names)
    wanted = set()
    parts = {}
    for name in sorted(files):
        src = files[name][1]
        size = src.stat().st_size
        if name in core_set or size <= PART_SIZE:
            sync_file(src, app / name)
            wanted.add(app / name)
            continue
        data = src.read_bytes()
        parts[name] = (size + PART_SIZE - 1) // PART_SIZE
        for i in range(parts[name]):
            dst = app / f"{name}.part{i}"
            write_if_changed(dst, data[i * PART_SIZE:(i + 1) * PART_SIZE])
            wanted.add(dst)
    for name, data in generated.items():
        write_if_changed(app / name, data)
        wanted.add(app / name)
    for path in sorted(app.glob("**/*"), reverse=True):
        if path.is_file() and path not in wanted:
            path.unlink()
        elif path.is_dir() and not any(path.iterdir()):
            path.rmdir()

    # The core pack
    entries = []
    blobs = []
    for name in core_names:
        data = files[name][1].read_bytes()
        entries.append([name, len(data)])
        blobs.append(data)
    for name, data in generated.items():
        entries.append([name, len(data)])
        blobs.append(data)
    index = json.dumps(entries, separators=(",", ":")).encode()
    raw = PACK_MAGIC + struct.pack("<I", len(index)) + index + b"".join(blobs)
    digest = hashlib.sha1(raw).hexdigest()[:12]
    # zstd -19 makes the pack about half the size gzip does (worker.js
    # decodes it with codec.wasm); without the zstd command, gzip
    zstd = shutil.which("zstd")
    pack_name = f"core.{digest}.pack.{'zst' if zstd else 'gz'}"
    pack_path = out / pack_name
    if not pack_path.exists():
        if zstd:
            subprocess.run([zstd, "-19", "-q", "-f", "--no-progress", "-o", str(pack_path)], input=raw, check=True)
        else:
            with open(pack_path, "wb") as f, gzip.GzipFile(fileobj=f, mode="wb", compresslevel=9, mtime=0) as gz:
                gz.write(raw)
    for old in out.glob("core.*.pack.*"):
        if old.name != pack_name:
            old.unlink()

    # The index of lazily fetched files
    infos = image_info(args.imginfo, [files[n][1] for n in lazy_names])
    lazy = {}
    undecodable = []
    for name in lazy_names:
        path = files[name][1]
        data = path.read_bytes()
        w, h, layers = infos.get(str(path), (0, 0, 0))
        lazy[name] = [len(data), w, h, layers, hashlib.sha1(data).hexdigest()[:10]]
        if name in parts:
            lazy[name].append(parts[name])
        if w == 0:
            undecodable.append(name)
    if undecodable:
        # The page would draw these as blank squares: a format or variant
        # the decoder (host/codec.c) does not support
        for name in undecodable:
            print(f"error: cannot decode {name} (host/codec.c)", file=sys.stderr)
        sys.exit(1)
    index = {
        "version": version,
        "core": pack_name,
        "coreSize": len(raw),
        "lazy": lazy,
    }
    write_if_changed(out / "files.json", json.dumps(index, separators=(",", ":"), sort_keys=True).encode())
    print(f"packed {len(core_names)} core files ({len(raw) >> 20} MiB) into {pack_name}, "
          f"{len(lazy_names)} files fetched on demand")


if __name__ == "__main__":
    main()
