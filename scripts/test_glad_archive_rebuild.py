#!/usr/bin/env python3
"""When the build composes a campaign archive again (#625).

Drives og_add_glad_archive (cmake/OpenGladGladArchive.cmake), the function
the build composes every campaign archive with, in a project of its own over
a scratch campaign tree, both made in a temporary directory: the real build
tree and the repository's campaigns/ are never touched. After each step it
builds, lists the archive's members and their bytes, and reads the build's
output for the compose's line and for the line of a step that reads the
archive file itself (as the web build's preload link does):

   1  first build                         composed; the members are exactly
                                          the tree's files (README.md never
                                          ships)
   2  nothing changed                     nothing composed, nothing consumed
   3  a file touched, bytes the same      nothing composed, nothing consumed
   4  README.md edited                    nothing composed, nothing consumed
   5  a file's bytes changed, same size   composed; the new bytes
   6  a file added, its time old          composed; the new member
   7  a file renamed                      composed; only the new name
   8  a pack script deleted               composed; the member gone
   9  a backup moved back over a file:    composed; the backup's bytes
      same name, same size, its time
      older than the archive
  10  nothing changed                     nothing composed, nothing consumed

Cases 6 to 9 are the ones a build that compares modification times misses:
the file is gone, or older than the archive. Case 3 shows the decision
rests on the bytes, not on the time.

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

COMPOSED = "Composing out/scratch.glad from campaign sources"
CONSUMED = "Consuming scratch.glad"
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
    INPUTS "${{CMAKE_BINARY_DIR}}/stamps/scratch.inputs")
add_custom_target(archives ALL DEPENDS "${{CMAKE_BINARY_DIR}}/stamps/scratch.stamp")
# Reads the archive file itself, as the web build's preload link does.
add_custom_command(
    OUTPUT "${{CMAKE_BINARY_DIR}}/consumed.glad"
    COMMAND "${{CMAKE_COMMAND}}" -E copy "${{CMAKE_BINARY_DIR}}/out/scratch.glad"
            "${{CMAKE_BINARY_DIR}}/consumed.glad"
    DEPENDS "${{CMAKE_BINARY_DIR}}/out/scratch.glad"
    COMMENT "{consumed}"
    VERBATIM)
add_custom_target(consumer ALL DEPENDS "${{CMAKE_BINARY_DIR}}/consumed.glad")
add_dependencies(consumer archives)
"""


class Failed(Exception):
    pass


class Scratch:
    def __init__(self, args: argparse.Namespace, root: Path) -> None:
        self.args = args
        self.campaign = root / "campaign"
        self.backup = root / "backup"
        self.project = root / "project"
        self.build_dir = root / "build"
        self.archive = self.build_dir / "out" / "scratch.glad"
        self.stamp = self.build_dir / "stamps" / "scratch.stamp"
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
            consumed=CONSUMED))
        self.run([self.args.cmake, "-S", str(self.project),
                  "-B", str(self.build_dir), "-G", self.args.generator,
                  f"-DCMAKE_MAKE_PROGRAM={self.args.make_program}",
                  f"-DPython3_EXECUTABLE={sys.executable}"])

    def members(self) -> dict[str, bytes]:
        with zipfile.ZipFile(self.archive) as zf:
            return {name: zf.read(name) for name in zf.namelist()}

    def step(self, case: str, composed: bool, consumed: bool | None) -> None:
        output = self.run([self.args.cmake, "--build", str(self.build_dir)])
        problems = []
        if (COMPOSED in output) != composed:
            problems.append("the archive was composed" if not composed
                            else "the archive was not composed")
        if consumed is not None and (CONSUMED in output) != consumed:
            problems.append("the archive's consumer ran" if not consumed
                            else "the archive's consumer did not run")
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
    # The backup of case 9: the first version of scen0001.fss, kept outside
    # the tree.
    s.backup.mkdir()
    (s.backup / "scen0001.fss").write_bytes(b"level one")

    s.configure()
    s.step("1 first build", composed=True, consumed=True)
    s.step("2 nothing changed", composed=False, consumed=False)

    # Newer than the stamp by a clear margin, whatever the clock's grain.
    newer_ns = s.stamp.stat().st_mtime_ns + 10 * 1_000_000_000
    os.utime(s.campaign / "campaign.yaml", ns=(newer_ns, newer_ns))
    s.step("3 a file touched, bytes the same", composed=False, consumed=False)
    # Back in the past, so that no file of the tree is newer than what the
    # later builds write: in case 9 only the bytes tell the backup apart.
    os.utime(s.campaign / "campaign.yaml", ns=(OLD_TIME_NS, OLD_TIME_NS))

    s.write("README.md", b"provenance, edited\n", ships=False)
    s.step("4 README.md edited", composed=False, consumed=False)

    s.write("scen/scen0001.fss", b"level two")
    s.step("5 a file's bytes changed, same size", composed=True, consumed=True)

    s.write("scen/scen0002.fss", b"level 2")
    os.utime(s.campaign / "scen/scen0002.fss", ns=(OLD_TIME_NS, OLD_TIME_NS))
    s.step("6 a file added, its time old", composed=True, consumed=True)

    os.replace(s.campaign / "packs/scratch.pack/main.lua",
               s.campaign / "packs/scratch.pack/init.lua")
    s.expected["packs/scratch.pack/init.lua"] = s.expected.pop(
        "packs/scratch.pack/main.lua")
    s.step("7 a file renamed", composed=True, consumed=True)

    (s.campaign / "packs/scratch.pack/init.lua").unlink()
    del s.expected["packs/scratch.pack/init.lua"]
    s.step("8 a pack script deleted", composed=True, consumed=True)

    os.utime(s.backup / "scen0001.fss", ns=(OLD_TIME_NS, OLD_TIME_NS))
    os.replace(s.backup / "scen0001.fss", s.campaign / "scen/scen0001.fss")
    s.expected["scen/scen0001.fss"] = b"level one"
    if (s.campaign / "scen/scen0001.fss").stat().st_mtime_ns >= \
            s.archive.stat().st_mtime_ns:
        raise Failed("case 9: the backup is not older than the archive")
    s.step("9 a backup moved back, older than the archive",
           composed=True, consumed=True)

    s.step("10 nothing changed", composed=False, consumed=False)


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
    print("campaign archive rebuild: all 10 cases pass")
    return 0


if __name__ == "__main__":
    sys.exit(main())
