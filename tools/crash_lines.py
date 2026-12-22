#!/usr/bin/env python3
"""Turns the addresses in a CANary crash report into functions and lines.

    tools/crash_lines.py canary.elf < crash.txt          the crash's text, or a whole support bundle or phone report's
                                                         bundle.json: every "stack ... 0x..." line in it is explained

canary.elf comes from building the version that crashed: check out its tag, then `idf.py build` in firmware/ with the
ESP-IDF version CI uses. The code then has the same addresses. The "build" a crash names is the start of the ELF's
SHA-256, which can differ all the same: the web pages inside are compressed by whatever zlib the machine has.
Needs xtensa-esp32s3-elf-addr2line on the path (ESP-IDF's export.sh).
SPDX-License-Identifier: GPL-3.0-or-later
"""
import hashlib
import re
import subprocess
import sys


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    elf = sys.argv[1]
    with open(elf, "rb") as f:
        sha = hashlib.sha256(f.read()).hexdigest()
    text = sys.stdin.read()
    build, found = "", False
    for line in re.split(r"\\n|\n", text):  # a bundle's JSON has its line ends written out, or a string a line
        if m := re.search(r"\bbuild ([0-9a-f]{6,})", line):
            build = m[1]
            if not sha.startswith(build):
                print(f"(this ELF is build {sha[:len(build)]}, the crash is from build {build}: fine if both are the same version)")
        elif m := re.search(r"\b(stack[a-z ]*)((?: ?0x[0-9a-f]{8})+)", line):
            found = True
            out = subprocess.run(["xtensa-esp32s3-elf-addr2line", "-pfiaC", "-e", elf, *m[2].split()], capture_output=True, text=True, check=True)
            print(f"{m[1].strip()}\n{out.stdout}")
        elif re.search(r"CANary \S+ (crashed|restarted itself)", line):
            print(line.strip().strip('",'))
    if not found:
        sys.exit("No crash in this text: it has no line that starts with 'stack 0x'.")

main()
