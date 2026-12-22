#!/usr/bin/env python3
"""Deterministic .glad (zip) writer for the built-in campaigns.

The campaign archives are BUILD OUTPUTS composed from committed source
trees (campaigns/<id>/ — one root per campaign, mirroring the archive
1:1, packs/ subtrees included). The container must be byte-for-byte
reproducible: two builds of the same tree produce identical archives on
any machine, so archive diffs are always content diffs.

Determinism rules (all deliberate, all load-bearing):
  * members are STORED, never deflated — no zlib version can vary the bytes
    (the corpus is ~1 MB and dominated by already-compressed PNGs; HTTP
    compression covers the wire for the web build),
  * member order is the bytewise sort of the archive paths,
  * every timestamp is the DOS epoch (1980-01-01 00:00:00),
  * no directory entries — PhysFS and libzip both synthesize directories
    from member paths,
  * fixed unix permissions (0644) and a fixed creator system.

The output file is left untouched (mtime preserved) when the composed
bytes already match, so downstream steps that depend on the archive file
(the emscripten preload link, staged-asset consumers) do not churn.

The archive is always composed afresh from the files the roots hold now,
never updated in place: a file that left the tree leaves the archive.

Usage:
  make_glad.py OUTPUT.glad --root DIR [--root DIR@ARCPREFIX ...]
  make_glad.py --list-inputs LIST [--every-file]
               --root DIR [--root DIR@ARCPREFIX ...]

The second form composes nothing. It writes LIST: one line per member the
first form would compose, in archive order, giving the SHA-256 of its
bytes, its size and its archive path. Like the archive, LIST is left
untouched when its content is unchanged. The build runs this form on every
build and composes the archive only when LIST changed
(cmake/OpenGladGladArchive.cmake), so a file deleted, added, renamed or
changed in any byte composes the archive again, whatever its modification
time says: a backup moved back over a newer file has other bytes, so the
list changes although the file is older than the archive.

With --every-file, LIST names every file under the roots instead of the
archive's members, .gitkeep, dotfiles and a root-level README.md
included: what a package that takes whole directories holds. The web
build's preload package is one (CMakeLists.txt, the play target), and its
link depends on such a list.

Each --root contributes every regular file under DIR at its DIR-relative
path, prefixed with ARCPREFIX/ when given. Files named .gitkeep are
git-empty-dir placeholders and are skipped; a root-level README.md is
the campaign's provenance note (repo documentation, never campaign
content) and is skipped too; any other dotfile is an error (nothing
hidden ships silently). Two roots contributing the same archive path is
an error.
"""

from __future__ import annotations

import argparse
import os
import sys

DOS_EPOCH = (1980, 1, 1, 0, 0, 0)
# The first line of an input list. A change to the list's layout changes
# this line, so a build tree's old list never reads as current.
INPUT_LIST_HEADER = "make_glad input list 1: sha256 size path"


def collect_members(
    roots: list[tuple[str, str]], every_file: bool = False
) -> dict[str, str]:
    """Map archive path -> filesystem path for every file under the roots.

    Unless every_file is set, only the files an archive holds (the rules
    in the header above)."""
    members: dict[str, str] = {}
    for root, prefix in roots:
        if not os.path.isdir(root):
            sys.exit(f"make_glad: root is not a directory: {root}")
        for dirpath, dirnames, filenames in os.walk(root):
            dirnames.sort()
            for name in sorted(filenames):
                if name == ".gitkeep" and not every_file:
                    continue
                if name.startswith(".") and not every_file:
                    sys.exit(
                        f"make_glad: refusing hidden file "
                        f"{os.path.join(dirpath, name)} (only .gitkeep is "
                        f"understood; delete it or rename it)"
                    )
                fs_path = os.path.join(dirpath, name)
                rel = os.path.relpath(fs_path, root)
                arcname = rel.replace(os.sep, "/")
                if arcname == "README.md" and not every_file:
                    continue  # the provenance note never ships
                if prefix:
                    arcname = f"{prefix}/{arcname}"
                if arcname in members:
                    sys.exit(
                        f"make_glad: archive path collision on {arcname}: "
                        f"{members[arcname]} vs {fs_path}"
                    )
                members[arcname] = fs_path
    if not members:
        sys.exit("make_glad: no members collected — empty campaign tree?")
    return members


def archive_order(members: dict[str, str]) -> list[str]:
    """The archive paths in member order: the bytewise sort."""
    return sorted(members, key=lambda n: n.encode("utf-8"))


def compose(members: dict[str, str]) -> bytes:
    """Build the deterministic archive bytes in memory."""
    # Imported here: the input list, which the build makes on every build,
    # needs neither, and zipfile alone is a third of the start-up time.
    import io
    import zipfile

    buf = io.BytesIO()
    with zipfile.ZipFile(buf, "w", allowZip64=False) as zf:
        for arcname in archive_order(members):
            with open(members[arcname], "rb") as fh:
                data = fh.read()
            zi = zipfile.ZipInfo(arcname, date_time=DOS_EPOCH)
            zi.compress_type = zipfile.ZIP_STORED
            zi.create_system = 3  # unix
            zi.external_attr = 0o100644 << 16
            zf.writestr(zi, data)
    return buf.getvalue()


def input_list(members: dict[str, str]) -> bytes:
    """The input list: SHA-256, size and archive path of every member."""
    import hashlib

    lines = [INPUT_LIST_HEADER]
    for arcname in archive_order(members):
        with open(members[arcname], "rb") as fh:
            data = fh.read()
        lines.append(f"{hashlib.sha256(data).hexdigest()} {len(data)} {arcname}")
    return ("\n".join(lines) + "\n").encode("utf-8")


def write_if_changed(path: str, data: bytes) -> None:
    """Write data to path, leaving the file (and its mtime) alone when it
    already holds exactly these bytes."""
    try:
        with open(path, "rb") as fh:
            if fh.read() == data:
                return
    except OSError:
        pass

    os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
    tmp = f"{path}.tmp.{os.getpid()}"
    with open(tmp, "wb") as fh:
        fh.write(data)
    os.replace(tmp, path)


def parse_root(spec: str) -> tuple[str, str]:
    root, sep, prefix = spec.partition("@")
    if sep and not prefix:
        sys.exit(f"make_glad: empty archive prefix in root spec: {spec}")
    return root, prefix.strip("/")


def main() -> None:
    ap = argparse.ArgumentParser(allow_abbrev=False)
    ap.add_argument("output", nargs="?", help="the archive to compose")
    ap.add_argument(
        "--list-inputs",
        metavar="LIST",
        help="write the input list to LIST instead of composing",
    )
    ap.add_argument(
        "--every-file",
        action="store_true",
        help="with --list-inputs: list every file under the roots, not "
        "only the archive's members",
    )
    ap.add_argument(
        "--root",
        action="append",
        required=True,
        metavar="DIR[@ARCPREFIX]",
        help="source dir to compose (optionally mapped under ARCPREFIX/)",
    )
    args = ap.parse_args()
    if (args.output is None) == (args.list_inputs is None):
        ap.error("give either OUTPUT.glad or --list-inputs LIST")
    if args.every_file and args.list_inputs is None:
        ap.error("--every-file goes only with --list-inputs")

    roots = [parse_root(spec) for spec in args.root]
    members = collect_members(roots, args.every_file)
    if args.list_inputs is not None:
        write_if_changed(args.list_inputs, input_list(members))
    else:
        write_if_changed(args.output, compose(members))


if __name__ == "__main__":
    main()
