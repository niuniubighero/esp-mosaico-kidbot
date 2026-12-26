#!/usr/bin/env python3
"""Run the host simulator + story backend with scripted pointer actions.

This is a small verification harness around the pinned ESP-GSP simulator API.
It does not replace the real device tests; it exists so the same portable C
controller can be exercised through real GSP callbacks in CI.

Example scenario file:
  {"actions":[
    {"type":"wait","frames":120},
    {"type":"screenshot","path":"docs/design/sim_idle.png"},
    {"type":"tap","x":240,"y":220,"wait":60}
  ]}
"""

from __future__ import annotations

import argparse
import json
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path


ROOT = Path(__file__).resolve().parent.parent
SIM_BRIDGE = ROOT / "../xiaotuanzi/managed_components" / "espressif__esp-gsp" / "tools" / "sim_bridge"
SPAWN_BRIDGE_DIR = SIM_BRIDGE


def free_loopback_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


def connect_api(port: int, timeout: float = 30.0):
    """Import the pinned sequential client and retry until the API is up."""
    if str(SIM_BRIDGE) not in sys.path:
        sys.path.insert(0, str(SIM_BRIDGE))
    import rpc_client  # type: ignore

    deadline = time.monotonic() + timeout
    last_error: BaseException | None = None
    while time.monotonic() < deadline:
        try:
            ctx = rpc_client.connect(port=port)
            peer = ctx.__enter__()
            return ctx, peer
        except OSError as exc:
            last_error = exc
            time.sleep(0.2)
    raise RuntimeError(f"could not connect to simulator API on {port}: {last_error}")


def read_ready(proc: subprocess.Popen, path: Path, timeout: float = 60.0) -> dict:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if proc.poll() is not None:
            raise RuntimeError(f"simulator exited before ready ({proc.returncode})")
        try:
            info = json.loads(path.read_text(encoding="utf-8"))
        except (FileNotFoundError, json.JSONDecodeError):
            time.sleep(0.08)
            continue
        if isinstance(info, dict) and info.get("version") == 1 and info.get("backend"):
            return info
        raise RuntimeError(f"unexpected simulator readiness metadata: {info!r}")
    raise RuntimeError("timed out waiting for simulator readiness metadata")


def start_process(command: list[str]) -> subprocess.Popen:
    if sys.platform == "win32":
        return subprocess.Popen(command, creationflags=subprocess.CREATE_NEW_PROCESS_GROUP)
    return subprocess.Popen(command, start_new_session=True)


def stop_process(proc: subprocess.Popen | None, *, tree: bool = False) -> None:
    if proc is None or proc.poll() is not None:
        return
    if tree and sys.platform == "win32":
        subprocess.run(
            ["taskkill", "/PID", str(proc.pid), "/T", "/F"],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            check=False,
        )
    else:
        proc.terminate()
    try:
        proc.wait(timeout=8)
    except subprocess.TimeoutExpired:
        proc.kill()
        proc.wait()


def resolve_path(value: str) -> Path:
    path = Path(value).expanduser()
    if not path.is_absolute():
        path = ROOT / path
    return path.resolve()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--manifest", default=str(ROOT / "build-sim" / "kid_backend-.json"))
    parser.add_argument("--scenario", required=True,
                        help="JSON file containing an 'actions' array")
    parser.add_argument("--font", default=str(ROOT / "components/app_kid/ui/fonts/NotoSansSC-Medium.ttf"))
    parser.add_argument("--log", default=str(ROOT / "build-sim" / "sim-session.log"))
    args = parser.parse_args()

    manifest = json.loads(Path(args.manifest).read_text(encoding="utf-8"))
    scenario_path = resolve_path(args.scenario)
    scenario = json.loads(scenario_path.read_text(encoding="utf-8"))
    actions = scenario.get("actions", [])
    # The simulator executable is resolved by the caller via env, matching the
    # tool's normal cache contract. Fall back to the pinned cache path.
    sim_exe = Path(
        __import__("os").environ.get(
            "GSP_SIM_EXECUTABLE",
            str(Path.home() / ".cache" / "esp-mosaico" / "sim" / "1.5.1" / "sim.exe"),
        )
    )
    if not sim_exe.is_file():
        raise SystemExit(f"simulator not found: {sim_exe}")

    api_port = free_loopback_port()
    log_path = resolve_path(args.log)
    log_path.parent.mkdir(parents=True, exist_ok=True)
    temp_dir = tempfile.TemporaryDirectory(prefix="xiaotuanzi-sim-session-")
    ready_path = Path(temp_dir.name) / "ready.json"
    sim: subprocess.Popen | None = None
    backend: subprocess.Popen | None = None
    ctx = None
    try:
        with log_path.open("w", encoding="utf-8") as log_stream:
            sim = start_process([
                str(sim_exe),
                "--bundle", manifest["bundle"],
                "--dynamic-font", str(resolve_path(args.font)),
                "--headless",
                "--frames", "0",
                "--backend-enable",
                "--backend-required",
                "--backend-idle-timeout", "30",
                "--api-listen", f"tcp://127.0.0.1:{api_port}",
                "--ready-file", str(ready_path),
                "--log-level", "info",
            ])
            # Redirect is easier after spawn on Windows; the simulator only
            # writes a handful of lines, so leave the inherited console.
            info = read_ready(sim, ready_path)
            backend = start_process([manifest["executable"], "--endpoint", info["backend"]])
            ctx, api = connect_api(api_port)
            caps = api.call("capabilities")
            if "error" in caps:
                raise RuntimeError(f"capabilities failed: {caps['error']}")
            api.call("wait", {"frames": 30})
            results = []
            for action in actions:
                kind = action["type"]
                if kind == "wait":
                    response = api.call("wait", {"frames": int(action["frames"])})
                elif kind == "tap":
                    response = api.call("tap", {"x": int(action["x"]), "y": int(action["y"])})
                    api.call("wait", {"frames": int(action.get("wait", 20))})
                elif kind == "press":
                    x, y = int(action["x"]), int(action["y"])
                    api.call("feed_pointer", {"x": x, "y": y, "pressed": True})
                    api.call("wait", {"frames": int(action.get("hold_frames", 30))})
                    response = api.call("feed_pointer", {"x": x, "y": y, "pressed": False})
                    api.call("wait", {"frames": int(action.get("wait", 20))})
                elif kind == "down":
                    response = api.call("feed_pointer", {
                        "x": int(action["x"]), "y": int(action["y"]), "pressed": True,
                    })
                elif kind == "up":
                    response = api.call("feed_pointer", {
                        "x": int(action["x"]), "y": int(action["y"]), "pressed": False,
                    })
                    api.call("wait", {"frames": int(action.get("wait", 20))})
                elif kind == "drag":
                    response = api.call("drag", {
                        "x1": int(action["x1"]), "y1": int(action["y1"]),
                        "x2": int(action["x2"]), "y2": int(action["y2"]),
                    })
                    api.call("wait", {"frames": int(action.get("wait", 20))})
                elif kind == "screenshot":
                    path = resolve_path(action["path"])
                    path.parent.mkdir(parents=True, exist_ok=True)
                    response = api.call("screenshot", {"path": str(path), "format": "png"})
                    print(f"SCREENSHOT {path}")
                elif kind == "sleep":
                    time.sleep(float(action["seconds"]))
                    response = None
                else:
                    raise ValueError(f"unknown action: {kind}")
                if isinstance(response, dict) and "error" in response:
                    raise RuntimeError(f"action {action} failed: {response['error']}")
                results.append({"type": kind, "ok": True})
            print(json.dumps({"actions": results, "backend_alive": backend.poll() is None},
                             ensure_ascii=False))
            try:
                api.call("quit")
            except Exception:
                pass
            return 0
    finally:
        if ctx is not None:
            try:
                ctx.__exit__(None, None, None)
            except Exception:
                pass
        stop_process(backend, tree=True)
        stop_process(sim, tree=True)
        temp_dir.cleanup()


if __name__ == "__main__":
    raise SystemExit(main())

