#!/usr/bin/env python3
"""The profile of a Linux training run (cmake -DSCBL_PGO=GEN, kill -USR1 while it plays) for the Switch build.

pgo_collect.py <training build>/pgo <out folder> <aarch64-none-elf-gcc> [an older profile from the console]

A profile carries the version of the compiler that wrote it and another one refuses it; within one major version the
format is the same, so the version is set to the reader's. The runtime is not trained on Linux (another renderer, other
threads): its files come from the older profile, which must have been written by the same compiler.
"""
import pathlib
import shutil
import subprocess
import sys


def stamp(compiler):
    """gcov's version word: 16.1.0 is "B61*", in the file's little endian order"""
    major, minor = subprocess.check_output([compiler, "-dumpfullversion"], text=True).split(".")[:2]
    major = int(major)
    return bytes([ord("*"), ord("0") + int(minor), ord("0") + major % 10, ord("A") + major // 10])


trained, out, want = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2]), stamp(sys.argv[3])
out.mkdir(parents=True, exist_ok=True)
game = runtime = 0
for f in trained.rglob("*#gamecode.dir#*.gcda"):
    data = bytearray(f.read_bytes())
    if data[:4] != b"adcg":
        sys.exit(f"{f}: no profile")
    if data[6:8] != want[2:4]:
        sys.exit(f"{f}: written by another major version of the compiler")
    data[4:8] = want
    # CMake calls the objects code_000.c.o here and code_000.o with devkitPro's toolchain file
    (out / f.name.replace(".c.gcda", ".gcda")).write_bytes(data)
    game += 1
if len(sys.argv) > 4:
    for f in pathlib.Path(sys.argv[4]).glob("*#scbl.dir#*.gcda"):
        shutil.copy2(f, out / f.name)
        runtime += 1
print(f"{out}: {game} files of game code, {runtime} of the runtime")
