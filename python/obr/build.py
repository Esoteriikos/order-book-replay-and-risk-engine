"""Locate or build the C++ engine."""

from __future__ import annotations

import os
import platform
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
MSYS_BIN = Path("C:/msys64/mingw64/bin")


def binary_path() -> Path:
    exe = "obr-replay.exe" if platform.system() == "Windows" else "obr-replay"
    return ROOT / "build" / exe


def _env() -> dict:
    env = dict(os.environ)
    if platform.system() == "Windows" and MSYS_BIN.exists() and not shutil.which("g++"):
        env["PATH"] = str(MSYS_BIN) + os.pathsep + env.get("PATH", "")
    return env


def preset() -> str:
    if (
        platform.system() == "Windows"
        and (MSYS_BIN / "g++.exe").exists()
        and not shutil.which("cl")
    ):
        return "mingw"
    return "default"


def ensure_binary() -> Path:
    exe = binary_path()
    return exe if exe.exists() else build()


def build(tests: bool = False) -> Path:
    """Configure and build; CMake only recompiles what changed."""
    exe = binary_path()
    env = _env()
    cmake = shutil.which("cmake", path=env["PATH"])
    if not cmake:
        sys.exit("cmake not found: install CMake and a C++20 compiler, see README")
    p = preset()
    cmd = [cmake, "--preset", p, f"-DOBR_BUILD_TESTS={'ON' if tests else 'OFF'}"]
    print("+", " ".join(cmd), flush=True)
    subprocess.run(cmd, cwd=ROOT, env=env, check=True)
    cmd = [cmake, "--build", "--preset", p]
    print("+", " ".join(cmd), flush=True)
    subprocess.run(cmd, cwd=ROOT, env=env, check=True)
    if not exe.exists():
        sys.exit(f"build finished but {exe} is missing")
    return exe


def compiler() -> str:
    """Compiler id and version from the CMake build directory."""
    for f in (ROOT / "build" / "CMakeFiles").glob("*/CMakeCXXCompiler.cmake"):
        text = f.read_text()
        found = [
            re.search(rf'set\(CMAKE_CXX_COMPILER_{k} "([^"]*)"\)', text) for k in ("ID", "VERSION")
        ]
        return " ".join(m.group(1) for m in found if m)
    return "unknown"


def run_engine(args: list[str], env: dict | None = None) -> subprocess.CompletedProcess:
    exe = ensure_binary()
    cmd = [str(exe), *args]
    print("+", " ".join(cmd), flush=True)
    return subprocess.run(
        cmd, cwd=ROOT, env=env or _env(), check=False, capture_output=True, text=True
    )
