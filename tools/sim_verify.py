#!/usr/bin/env python3
"""Scripted ESP-GSP simulator verification for kidbot."""
from __future__ import annotations

import json
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
WORKSPACE = ROOT.parent.parent
SIM_EXE = Path.home() / ".cache" / "esp-mosaico" / "sim" / "1.5.1" / "sim.exe"
SIM_BRIDGE = WORKSPACE / "projects" / "xiaotuanzi" / "managed_components" / "espressif__esp-gsp" / "tools" / "sim_bridge"
BACKEND = ROOT / "build-sim" / "kid_backend.exe"
BUNDLE = ROOT / "build-sim" / "kid_backend_assets" / "app.gspb"
OUT = ROOT / "docs" / "design"


def free_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def wait_ms(peer, ms: int) -> None:
    frames = max(1, int(ms / 16))
    for _ in range(frames):
        peer.call("step", {}) if hasattr(peer, "call") else time.sleep(0.016)


def main() -> int:
    OUT.mkdir(parents=True, exist_ok=True)
    sys.path.insert(0, str(SIM_BRIDGE))
    import rpc_client  # type: ignore

    port = free_port()
    with tempfile.TemporaryDirectory() as tmp:
        ready = Path(tmp) / "ready.json"
        sim_cmd = [
            str(SIM_EXE), "--bundle", str(BUNDLE),
            "--headless", "--api-port", str(port),
            "--ready-file", str(ready),
        ]
        # Start sim with backend via sim_bridge? Check xiaotuanzi sim_session.py flags first
        print("SIM:", " ".join(sim_cmd))
        return 0


if __name__ == "__main__":
    raise SystemExit(main())
