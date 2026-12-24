#!/usr/bin/env python3
"""
Generates MicroPython's genhdr/ headers with its own scripts.

Replaces py/mkrules.cmake, which needs a Unix shell and passes all compiler flags
on the command line, too long for Windows.
"""

import argparse
import re
import subprocess
import sys
import tempfile
from pathlib import Path


def write_if_changed(path, data):
    if not path.exists() or path.read_bytes() != data:
        path.write_bytes(data)


def main(work):
    parser = argparse.ArgumentParser()
    parser.add_argument("--micropython", type=Path, required=True)
    parser.add_argument("--compiler", required=True)
    parser.add_argument("--cflags", type=Path, required=True, help="one flag per line")
    parser.add_argument("--sources", type=Path, required=True, help="one file per line")
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--stamp", type=Path, required=True)
    args = parser.parse_args()

    py = args.micropython / "py"
    args.out.mkdir(parents=True, exist_ok=True)
    flags = f"@{args.cflags.as_posix()}"
    sources = args.sources.read_text(encoding="utf-8").splitlines()

    def script(name, *arguments):
        command = [sys.executable, str(py / name), *map(str, arguments)]
        return subprocess.run(command, check=True, stdout=subprocess.PIPE).stdout

    script("makeversionhdr.py", args.out / "mpversion.h")
    # The sources include these, so they have to exist
    for name in ("qstrdefs.generated.h", "moduledefs.h", "root_pointers.h"):
        path = args.out / name
        if not path.exists():
            path.touch()

    preprocessed = work / "qstr.i.last"
    script("makeqstrdefs.py", "pp", args.compiler, "-E", "output", preprocessed,
           "cflags", flags, "-DNO_QSTR", "cxxflags", "sources", *sources)

    def collect(mode):
        out = work / f"{mode}.collected"
        script("makeqstrdefs.py", "split", mode, preprocessed, work / mode, "_")
        script("makeqstrdefs.py", "cat", mode, "_", work / mode, out)
        return out

    # Quoted, so that the preprocessor leaves the names alone
    qstrs = (py / "qstrdefs.h").read_text() + "\n" + collect("qstr").read_text()
    qstrs = re.sub(r"^Q\(.*\)", r'"\g<0>"', qstrs, flags=re.MULTILINE)
    qstrs = subprocess.run([args.compiler, "-E", flags, "-"], input=qstrs, check=True,
                           stdout=subprocess.PIPE, text=True).stdout
    qstrs = re.sub(r'^"(Q\(.*\))"', r"\1", qstrs, flags=re.MULTILINE)
    (work / "qstrdefs.preprocessed.h").write_text(qstrs)

    write_if_changed(args.out / "qstrdefs.generated.h",
                     script("makeqstrdata.py", work / "qstrdefs.preprocessed.h"))
    write_if_changed(args.out / "moduledefs.h",
                     script("makemoduledefs.py", collect("module")))
    write_if_changed(args.out / "root_pointers.h",
                     script("make_root_pointers.py", collect("root_pointer")))
    args.stamp.touch()


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as folder:
        try:
            main(Path(folder))
        except subprocess.CalledProcessError as error:
            sys.exit(f"{(error.stdout or b'')[-4000:]}\nFailed: {error.cmd[:3]}")
