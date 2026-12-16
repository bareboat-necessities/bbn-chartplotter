#!/usr/bin/env python3
"""Collect the native UCRT runtime closure for an already installed Windows build."""
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys


def imports(binary):
    output = subprocess.check_output(["objdump", "-p", str(binary)], text=True)
    if "pei-x86-64" not in output:
        raise RuntimeError(f"Expected an AMD64 PE binary: {binary}")
    return re.findall(r"DLL Name:\s*(\S+)", output, re.IGNORECASE)


def package(prefix, root):
    bin_dir = root / "bin"
    available = {p.name.lower(): p for p in (prefix / "bin").glob("*")
                 if p.suffix.lower() == ".dll"}
    system = Path(os.environ["SystemRoot"]) / "System32"
    executables = [bin_dir / f"{name}.exe" for name in ("chartplotter", "chart-pdf", "chart-query")]
    if any(not p.is_file() for p in executables):
        raise RuntimeError("All three installed executables are required")

    # Drivers loaded dynamically by GDAL and SDL are not always in import tables.
    for relative in ("share/gdal", "share/proj", "etc/fonts", "share/fontconfig",
                     "share/fonts", "lib/gdalplugins", "share/licenses"):
        source = prefix / relative
        if source.is_dir():
            shutil.copytree(source, root / relative, dirs_exist_ok=True)
    cert = Path("etc/ssl/certs/ca-bundle.crt")
    target = root / cert
    target.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(prefix / cert, target)

    pending = executables + list((root / "lib/gdalplugins").glob("*.dll"))
    # SDL2 compatibility dynamically loads SDL3.
    if "sdl3.dll" in available:
        shutil.copy2(available["sdl3.dll"], bin_dir / available["sdl3.dll"].name)
        pending.append(bin_dir / available["sdl3.dll"].name)
    visited = set()
    while pending:
        binary = pending.pop()
        if binary in visited:
            continue
        visited.add(binary)
        for dependency in imports(binary):
            name = dependency.lower()
            if name.startswith(("msys-", "cygwin")):
                raise RuntimeError(f"Non-native runtime dependency: {dependency}")
            if name.startswith(("api-ms-win-", "ext-ms-win-")):
                continue
            if name in available:
                destination = bin_dir / available[name].name
                if not destination.exists():
                    shutil.copy2(available[name], destination)
                pending.append(destination)
            elif not (system / dependency).is_file():
                raise RuntimeError(f"{binary.name}: missing DLL {dependency}")
    print(f"Verified {len(executables)} executables and {len(visited)-len(executables)} DLLs")


if __name__ == "__main__":
    package(Path(sys.argv[1]), Path(sys.argv[2]))
