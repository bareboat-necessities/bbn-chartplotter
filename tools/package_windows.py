#!/usr/bin/env python3
"""Complete an installed MSVC build into a portable Windows directory.

usage: package_windows.py CONDA_PREFIX DIST_ROOT

Copies the DLL closure of the executables and GDAL plugins from the
conda-forge environment (tools/windows-environment.yml), the newest Visual C++
runtime, GDAL, PROJ and fontconfig data, DejaVu fonts, and the licenses of
every conda package that contributed a file.
"""
import json
import os
from pathlib import Path
import re
import shutil
import struct
import sys

EXECUTABLES = ("chartplotter", "chart-pdf", "chart-query")
VC_RUNTIME = re.compile(r"^(vcruntime140|msvcp140|concrt140|vcomp140|vccorlib140|vcamp140)(_\w+)?\.dll$", re.I)
# Part of Windows 10 and later. Never bundle these, even if conda ships a copy.
SYSTEM_ONLY = {"ucrtbase.dll"}
FOREIGN_RUNTIMES = ("msys-", "cygwin", "libgcc_s", "libstdc++", "libwinpthread")


def pe_imports(path):
    """Return the DLL names a PE32+ (AMD64) image imports, including delay loads."""
    data = Path(path).read_bytes()
    if data[:2] != b"MZ":
        raise RuntimeError(f"Not a PE image: {path}")
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe:pe + 4] != b"PE\0\0":
        raise RuntimeError(f"Not a PE image: {path}")
    machine, sections, _, _, _, optional_size, _ = struct.unpack_from("<HHIIIHH", data, pe + 4)
    optional = pe + 24
    if machine != 0x8664 or struct.unpack_from("<H", data, optional)[0] != 0x20B:
        raise RuntimeError(f"Expected an AMD64 PE32+ image: {path}")
    table = optional + optional_size
    ranges = []
    for i in range(sections):
        virtual_size, address, raw_size, raw = struct.unpack_from("<IIII", data, table + 40 * i + 8)
        ranges.append((address, max(virtual_size, raw_size), raw))

    def offset(rva):
        for address, size, raw in ranges:
            if address <= rva < address + size:
                return rva - address + raw
        raise RuntimeError(f"{path}: RVA {rva:#x} is outside every section")

    def string(rva):
        start = offset(rva)
        return data[start:data.index(b"\0", start)].decode("ascii")

    def directory(index):
        return struct.unpack_from("<II", data, optional + 112 + 8 * index)

    names = []
    rva, size = directory(1)
    if rva and size:
        entry = offset(rva)
        while True:
            fields = struct.unpack_from("<5I", data, entry)
            if not any(fields):
                break
            names.append(string(fields[3]))
            entry += 20
    rva, size = directory(13)
    if rva and size:
        entry = offset(rva)
        while True:
            fields = struct.unpack_from("<8I", data, entry)
            if not any(fields):
                break
            names.append(string(fields[1]))
            entry += 32
    return names


def file_version(path):
    """Return the four-part file version of a DLL, or (0,) where unavailable."""
    if os.name != "nt":
        return (0,)
    import ctypes
    from ctypes import wintypes
    version = ctypes.WinDLL("version")
    size = version.GetFileVersionInfoSizeW(str(path), None)
    if not size:
        return (0,)
    buffer = ctypes.create_string_buffer(size)
    if not version.GetFileVersionInfoW(str(path), 0, size, buffer):
        return (0,)
    info = ctypes.c_void_p()
    length = wintypes.UINT()
    if not version.VerQueryValueW(buffer, "\\", ctypes.byref(info), ctypes.byref(length)):
        return (0,)
    ms, ls = struct.unpack_from("<II", ctypes.string_at(info.value, length.value), 8)
    return (ms >> 16, ms & 0xFFFF, ls >> 16, ls & 0xFFFF)


def runtime_sources(prefix):
    """Directories with Visual C++ runtime DLLs, best (newest vcruntime140.dll) first."""
    candidates = [prefix / "Library" / "bin", prefix]
    redist = os.environ.get("VCToolsRedistDir")
    if redist:
        candidates = sorted(Path(redist).glob("x64/Microsoft.VC*.CRT")) + \
                     sorted(Path(redist).glob("x64/Microsoft.VC*.OpenMP")) + candidates
    found = [d for d in candidates if (d / "vcruntime140.dll").is_file()]
    if not found:
        raise RuntimeError("No Visual C++ runtime found in the environment or Visual Studio")
    best = max(found, key=lambda d: file_version(d / "vcruntime140.dll"))
    return [best] + [d for d in candidates if d != best]


def copy_tree(source, destination):
    if source.is_dir():
        shutil.copytree(source, destination, dirs_exist_ok=True)


def package(prefix, root):
    library = prefix / "Library"
    bin_dir = root / "bin"
    executables = [bin_dir / f"{name}.exe" for name in EXECUTABLES]
    if any(not p.is_file() for p in executables):
        raise RuntimeError("All three installed executables are required")

    # Data read at runtime. chart::platform::initializeRuntime() points GDAL,
    # PROJ and fontconfig at these directories relative to bin.
    copy_tree(library / "share" / "gdal", root / "share" / "gdal")
    copy_tree(library / "share" / "proj", root / "share" / "proj")
    copy_tree(library / "lib" / "gdalplugins", root / "lib" / "gdalplugins")
    copy_tree(library / "etc" / "fonts", root / "etc" / "fonts")
    copy_tree(library / "share" / "fontconfig", root / "share" / "fontconfig")
    fonts = root / "share" / "fonts"
    fonts.mkdir(parents=True, exist_ok=True)
    for font in (prefix / "fonts").glob("DejaVu*.ttf"):
        shutil.copy2(font, fonts / font.name)
    if not (fonts / "DejaVuSans.ttf").is_file():
        raise RuntimeError("DejaVu Sans is missing from the environment")
    config = root / "etc" / "fonts" / "fonts.conf"
    text = config.read_text(encoding="utf-8")
    if "../../share/fonts" not in text:
        text = text.replace("<fontconfig>", '<fontconfig>\n  <dir prefix="relative">../../share/fonts</dir>', 1)
        config.write_text(text, encoding="utf-8")

    available = {}
    for directory in (library / "bin", prefix):
        for dll in directory.glob("*.dll"):
            available.setdefault(dll.name.lower(), dll)
    runtimes = runtime_sources(prefix)
    runtime_dlls = {}
    for directory in reversed(runtimes):
        runtime_dlls.update({dll.name.lower(): dll for dll in directory.glob("*.dll") if VC_RUNTIME.match(dll.name)})
    system = Path(os.environ.get("SystemRoot", r"C:\Windows")) / "System32"

    pending = executables + list((root / "lib" / "gdalplugins").glob("*.dll"))
    # The SDL2 compatibility library loads SDL3 dynamically.
    if "sdl3.dll" in available:
        shutil.copy2(available["sdl3.dll"], bin_dir / available["sdl3.dll"].name)
        pending.append(bin_dir / available["sdl3.dll"].name)
    visited = set()
    system_dlls = set()  # assumed to be part of Windows when packaging elsewhere
    while pending:
        binary = pending.pop()
        if binary in visited:
            continue
        visited.add(binary)
        for dependency in pe_imports(binary):
            name = dependency.lower()
            if name.startswith(FOREIGN_RUNTIMES):
                raise RuntimeError(f"{binary.name}: non-MSVC runtime dependency {dependency}")
            if name.startswith(("api-ms-win-", "ext-ms-win-")) or name in SYSTEM_ONLY:
                continue
            source = (runtime_dlls if VC_RUNTIME.match(name) else available).get(name)
            if source is None:
                if os.name != "nt":
                    system_dlls.add(dependency)
                elif not (system / dependency).is_file():
                    raise RuntimeError(f"{binary.name}: missing DLL {dependency}")
                continue
            destination = bin_dir / source.name
            if not destination.exists():
                shutil.copy2(source, destination)
            pending.append(destination)

    # The bundled libcurl must verify servers with the Windows certificate
    # store (Schannel): the package does not carry a CA bundle.
    curl = bin_dir / "libcurl.dll"
    if curl.is_file() and any(n.lower().startswith("libssl") for n in pe_imports(curl)):
        raise RuntimeError("libcurl uses OpenSSL for TLS, which needs a bundled CA certificate file")

    # Licenses and versions of every conda package that contributed a file.
    shipped = {p.relative_to(root).as_posix().lower() for p in root.rglob("*") if p.is_file()}
    packages = []
    for record_path in sorted((prefix / "conda-meta").glob("*.json")):
        record = json.loads(record_path.read_text(encoding="utf-8"))
        contributed = False
        for file in record.get("files", []):
            relative = file.replace("\\", "/")
            relative = relative[len("Library/"):] if relative.startswith("Library/") else relative
            name = relative.rsplit("/", 1)[-1].lower()
            if relative.lower() in shipped or (name.endswith(".dll") and f"bin/{name}" in shipped) or \
                    (relative.startswith("fonts/") and f"share/{relative.lower()}" in shipped):
                contributed = True
                break
        if not contributed:
            continue
        packages.append(f"{record['name']} {record['version']} {record['build']} {record.get('channel', '')}")
        licenses = Path(record.get("extracted_package_dir", "")) / "info" / "licenses"
        copy_tree(licenses, root / "share" / "licenses" / record["name"])
    (root / "dependencies.txt").write_text("\n".join(packages) + "\n", encoding="utf-8")
    if system_dlls:
        print("Assumed to be part of Windows: " + ", ".join(sorted(system_dlls, key=str.lower)))
    runtime = [p.name for p in bin_dir.glob("*.dll") if VC_RUNTIME.match(p.name)]
    print(f"Verified {len(executables)} executables and {len(visited) - len(executables)} DLLs "
          f"from {len(packages)} packages; Visual C++ runtime from {runtimes[0]}: {', '.join(sorted(runtime))}")


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    package(Path(sys.argv[1]), Path(sys.argv[2]))
