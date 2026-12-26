#!/usr/bin/env python3
"""Exercise the linked launcher with missing and synthetic invalid input only."""
from pathlib import Path
import hashlib
import os
import subprocess
import struct
import sys
import tempfile


def synthetic_pe(image_size: int = 0x590000) -> bytes:
    """Minimal PE with the expected base, but entirely synthetic table bytes."""
    data = bytearray(0x200)
    data[:2] = b"MZ"
    struct.pack_into("<I", data, 0x3C, 0x80)
    data[0x80:0x84] = b"PE\0\0"
    struct.pack_into("<HH", data, 0x84, 0x14C, 0)  # i386, no sections
    struct.pack_into("<H", data, 0x94, 0xE0)
    struct.pack_into("<H", data, 0x98, 0x10B)
    struct.pack_into("<I", data, 0x98 + 28, 0x400000)
    struct.pack_into("<I", data, 0x98 + 56, image_size)
    return bytes(data)


def main() -> int:
    if len(sys.argv) != 2:
        raise SystemExit("expected launcher executable")
    exe = str(Path(sys.argv[1]).resolve())
    env = dict(os.environ, OR2_EXE="", OR2_EXE_TRACE="")
    with tempfile.TemporaryDirectory(prefix="or2-launch-test-") as tmp:
        root = Path(tmp)
        for name in ("missing", "malformed", "wrong-edition", "wrong-hashes"):
            game = root / name
            game.mkdir()
            original = (synthetic_pe(0xC59000) if name == "wrong-edition" else
                        synthetic_pe() if name == "wrong-hashes" else b"MZ" + bytes(62))
            if name != "missing":
                (game / "OR2006C2C.EXE").write_bytes(original)
            before = {p.name: hashlib.sha256(p.read_bytes()).digest() for p in game.iterdir()}
            result = subprocess.run([exe, "--preflight", str(game)], env=env,
                                    capture_output=True, text=True, timeout=15, check=False)
            if result.returncode != 18 or "phase=exe-image code=18 frames=0" not in result.stdout:
                raise RuntimeError(f"{name}: unexpected result {result.returncode}\n{result.stdout}\n{result.stderr}")
            after = {p.name: hashlib.sha256(p.read_bytes()).digest() for p in game.iterdir()}
            if before != after or "Constructing the shared runtime context" in result.stdout:
                raise RuntimeError(f"{name}: invalid input was mutated or reached context construction")
            if name == "wrong-hashes" and "differs from the supported Steam build" not in result.stdout:
                raise RuntimeError("synthetic PE did not reach the range-hash gate")
        result = subprocess.run([exe], env=env, capture_output=True, text=True, timeout=15, check=False)
        if result.returncode != 2 or "Usage:" not in result.stderr:
            raise RuntimeError("invalid CLI accepted")
    print("Launcher rejection: PASS; missing/malformed/edition/hash failures preserve synthetic inputs")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
