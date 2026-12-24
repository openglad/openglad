#!/usr/bin/env python3
"""When the build composes a campaign archive again (#625), and when a step
that packs whole directories runs again.

Drives og_add_glad_archive and og_add_input_list
(cmake/OpenGladGladArchive.cmake), the functions the build composes every
campaign archive with and relinks the web build's preload package by, in a
project of its own over a scratch tree, both made in a temporary directory:
the real build tree and the repository's campaigns/ are never touched. The
project has three steps besides the archive's own: a step that reads the
archive file itself (as the web build's preload link does), and a "preload"
step that depends on the EVERY_FILE input list of the campaign tree and of
a second tree, assets (as the web link depends on the list of cfg/, pix/,
sound/ and packs/). After each build the test lists the archive's members
and their bytes, and tells which steps ran by whether the file each one
writes has a new modification time (the build's printed output depends on
the caller's environment: VERBOSE=1 prints commands instead of the steps'
descriptions):

                                          archive   reader   preload
   1  first build                         composed  runs     runs
      the members are exactly the tree's files (README.md never ships)
   2  nothing changed                     -         -        -
   3  a file touched, bytes the same      -         -        -
   4  README.md edited                    -         -        runs
   5  a file's bytes changed, same size   composed  runs     runs
   6  a file added, its time old          composed  runs     runs
   7  a file renamed                      composed  runs     runs
   8  a pack script deleted               composed  runs     runs
   9  a backup moved back over a file:    composed  runs     runs
      same name, same size, its time
      older than the archive
  10  a hidden file added to assets       -         -        runs
  11  nothing changed                     -         -        -

Cases 6 to 9 are the ones a build that compares modification times misses:
the file is gone, or older than the archive. Case 3 shows the decision
rests on the bytes, not on the time. Before every case that composes, a
stale copy of the archive is put where the archive's EVICT names, and the
compose must delete it.

Usage: test_glad_archive_rebuild.py --cmake CMAKE --generator GENERATOR
           --make-program PROGRAM --source-root DIR
"""

from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path

# 2001-01-01: older than anything this test builds.
OLD_TIME_NS = 978307200 * 1_000_000_000

PROJECT = """\
cmake_minimum_required(VERSION 3.25)
project(glad_archive_rebuild NONE)
include("{source_root}/cmake/OpenGladGladArchive.cmake")
og_add_glad_archive(scratch
    ARCHIVE "${{CMAKE_BINARY_DIR}}/out/scratch.glad"
    ROOT "{campaign}"
    STAMP "${{CMAKE_BINARY_DIR}}/stamps/scratch.stamp"
    INPUTS "${{CMAKE_BINARY_DIR}}/stamps/scratch.inputs"
    EVICT "${{CMAKE_BINARY_DIR}}/old/scratch.glad")
add_custom_target(archives ALL DEPENDS "${{CMAKE_BINARY_DIR}}/stamps/scratch.stamp")
# Reads the archive file itself, as the web build's preload link does.
add_custom_command(
    OUTPUT "${{CMAKE_BINARY_DIR}}/read.stamp"
    COMMAND "${{CMAKE_COMMAND}}" -E touch "${{CMAKE_BINARY_DIR}}/read.stamp"
    DEPENDS "${{CMAKE_BINARY_DIR}}/out/scratch.glad"
    COMMENT "Reading scratch.glad"
    VERBATIM)
add_custom_target(reader ALL DEPENDS "${{CMAKE_BINARY_DIR}}/read.stamp")
add_dependencies(reader archives)
# Packs whole directories, as the web build's preload link does.
og_add_input_list(preload_inputs
    LIST "${{CMAKE_BINARY_DIR}}/stamps/preload.inputs"
    FOR "the scratch preload"
    ROOTS "{campaign}@campaign" "{assets}@assets"
    EVERY_FILE)
add_custom_command(
    OUTPUT "${{CMAKE_BINARY_DIR}}/preload.stamp"
    COMMAND "${{CMAKE_COMMAND}}" -E touch "${{CMAKE_BINARY_DIR}}/preload.stamp"
    DEPENDS "${{CMAKE_BINARY_DIR}}/stamps/preload.inputs"
    COMMENT "Preloading the scratch trees"
    VERBATIM)
add_custom_target(preloader ALL DEPENDS "${{CMAKE_BINARY_DIR}}/preload.stamp")
add_dependencies(preloader preload_inputs)
"""


class Failed(Exception):
    pass


def mtime_ns(path: Path) -> int | None:
    try:
        return path.stat().st_mtime_ns
    except FileNotFoundError:
        return None


class Scratch:
    def __init__(self, args: argparse.Namespace, root: Path) -> None:
        self.args = args
        self.campaign = root / "campaign"
        self.assets = root / "assets"
        self.backup = root / "backup"
        self.project = root / "project"
        self.build_dir = root / "build"
        self.archive = self.build_dir / "out" / "scratch.glad"
        self.stale = self.build_dir / "old" / "scratch.glad"
        self.stamp = self.build_dir / "stamps" / "scratch.stamp"
        # Each watched step, as (it ran, it did not run, the file it writes
        # when it runs).
        self.watched = [
            ("the archive was composed", "the archive was not composed",
             self.stamp),
            ("the archive's reader ran", "the archive's reader did not run",
             self.build_dir / "read.stamp"),
            ("the preload ran", "the preload did not run",
             self.build_dir / "preload.stamp"),
        ]
        # What the archive must hold: archive path -> bytes.
        self.expected: dict[str, bytes] = {}

    def write(self, rel: str, data: bytes, ships: bool = True) -> None:
        path = self.campaign / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
        if ships:
            self.expected[rel] = data

    def run(self, command: list[str]) -> str:
        done = subprocess.run(command, stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT, text=True)
        if done.returncode != 0:
            raise Failed(f"{' '.join(command)} exited {done.returncode}:\n"
                         f"{done.stdout}")
        return done.stdout

    def configure(self) -> None:
        self.project.mkdir()
        (self.project / "CMakeLists.txt").write_text(PROJECT.format(
            source_root=Path(self.args.source_root).resolve().as_posix(),
            campaign=self.campaign.as_posix(),
            assets=self.assets.as_posix()))
        self.run([self.args.cmake, "-S", str(self.project),
                  "-B", str(self.build_dir), "-G", self.args.generator,
                  f"-DCMAKE_MAKE_PROGRAM={self.args.make_program}",
                  f"-DPython3_EXECUTABLE={sys.executable}"])

    def members(self) -> dict[str, bytes]:
        with zipfile.ZipFile(self.archive) as zf:
            return {name: zf.read(name) for name in zf.namelist()}

    def step(self, case: str, composed: bool, read: bool,
             preloaded: bool) -> None:
        if composed:
            self.stale.parent.mkdir(parents=True, exist_ok=True)
            self.stale.write_bytes(b"a stale copy")
        before = [mtime_ns(path) for _, _, path in self.watched]
        output = self.run([self.args.cmake, "--build", str(self.build_dir)])
        problems = []
        for (did, did_not, path), was, expected in zip(
                self.watched, before, (composed, read, preloaded)):
            ran = mtime_ns(path) != was
            if ran != expected:
                problems.append(did if ran else did_not)
        if composed and self.stale.exists():
            problems.append("the stale copy the archive's EVICT names is "
                            "still there")
        actual = self.members()
        if actual != self.expected:
            missing = sorted(set(self.expected) - set(actual))
            extra = sorted(set(actual) - set(self.expected))
            differ = sorted(name for name in set(actual) & set(self.expected)
                            if actual[name] != self.expected[name])
            problems.append(f"the archive's members are wrong: missing {missing}, "
                            f"left over {extra}, other bytes in {differ}")
        if problems:
            raise Failed(f"case {case}: " + "; ".join(problems) +
                         f"\n--- build output ---\n{output}")
        print(f"ok   case {case}")


def run_cases(s: Scratch) -> None:
    s.write("campaign.yaml", b"title: Scratch\n")
    s.write("scen/scen0001.fss", b"level one")
    s.write("pix/scen0001.png", b"grid")
    s.write("packs/scratch.pack/main.lua", b"-- pack script\n")
    s.write("README.md", b"provenance\n", ships=False)
    s.assets.mkdir()
    (s.assets / "sound.wav").write_bytes(b"a sound")
    # The backup of case 9: the first version of scen0001.fss, kept outside
    # the tree.
    s.backup.mkdir()
    (s.backup / "scen0001.fss").write_bytes(b"level one")

    s.configure()
    s.step("1 first build", composed=True, read=True, preloaded=True)
    s.step("2 nothing changed", composed=False, read=False, preloaded=False)

    # Newer than the stamp by a clear margin, whatever the clock's grain.
    newer_ns = s.stamp.stat().st_mtime_ns + 10 * 1_000_000_000
    os.utime(s.campaign / "campaign.yaml", ns=(newer_ns, newer_ns))
    s.step("3 a file touched, bytes the same",
           composed=False, read=False, preloaded=False)
    # Back in the past, so that no file of the tree is newer than what the
    # later builds write: in case 9 only the bytes tell the backup apart.
    os.utime(s.campaign / "campaign.yaml", ns=(OLD_TIME_NS, OLD_TIME_NS))

    s.write("README.md", b"provenance, edited\n", ships=False)
    s.step("4 README.md edited", composed=False, read=False, preloaded=True)

    s.write("scen/scen0001.fss", b"level two")
    s.step("5 a file's bytes changed, same size",
           composed=True, read=True, preloaded=True)

    s.write("scen/scen0002.fss", b"level 2")
    os.utime(s.campaign / "scen/scen0002.fss", ns=(OLD_TIME_NS, OLD_TIME_NS))
    s.step("6 a file added, its time old",
           composed=True, read=True, preloaded=True)

    os.replace(s.campaign / "packs/scratch.pack/main.lua",
               s.campaign / "packs/scratch.pack/init.lua")
    s.expected["packs/scratch.pack/init.lua"] = s.expected.pop(
        "packs/scratch.pack/main.lua")
    s.step("7 a file renamed", composed=True, read=True, preloaded=True)

    (s.campaign / "packs/scratch.pack/init.lua").unlink()
    del s.expected["packs/scratch.pack/init.lua"]
    s.step("8 a pack script deleted", composed=True, read=True, preloaded=True)

    os.utime(s.backup / "scen0001.fss", ns=(OLD_TIME_NS, OLD_TIME_NS))
    os.replace(s.backup / "scen0001.fss", s.campaign / "scen/scen0001.fss")
    s.expected["scen/scen0001.fss"] = b"level one"
    if (s.campaign / "scen/scen0001.fss").stat().st_mtime_ns >= \
            s.archive.stat().st_mtime_ns:
        raise Failed("case 9: the backup is not older than the archive")
    s.step("9 a backup moved back, older than the archive",
           composed=True, read=True, preloaded=True)

    (s.assets / ".hidden").write_bytes(b"a dotfile")
    s.step("10 a hidden file added to assets",
           composed=False, read=False, preloaded=True)

    s.step("11 nothing changed", composed=False, read=False, preloaded=False)


def main() -> int:
    ap = argparse.ArgumentParser(allow_abbrev=False)
    ap.add_argument("--cmake", required=True)
    ap.add_argument("--generator", required=True)
    ap.add_argument("--make-program", required=True)
    ap.add_argument("--source-root", required=True)
    args = ap.parse_args()

    root = Path(tempfile.mkdtemp(prefix="glad_archive_rebuild_"))
    try:
        run_cases(Scratch(args, root))
    except Failed as failure:
        print(f"FAIL {failure}", file=sys.stderr)
        return 1
    finally:
        shutil.rmtree(root, ignore_errors=True)
    print("campaign archive rebuild: all 11 cases pass")
    return 0


if __name__ == "__main__":
    sys.exit(main())
