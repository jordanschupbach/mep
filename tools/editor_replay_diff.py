#!/usr/bin/env python3
"""Replay a scenario on two prebuilt native mep binaries under Xvfb.

Each checkpoint compares state.dump and every listed buffer's lines. It can
also compare written files, workspace session JSON bytes, and decoded PNG
pixels. Relative paths in scenarios resolve in the isolated editor workspace.
Requires Xvfb and, for screenshot checkpoints, Pillow. --screenshot-all
adds a screenshot to every checkpoint (the pixel oracle for drawing-code
refactors). The editor inherits the environment, so MEP_RENDERER=software or
a Mesa GL environment selects the renderer.
"""

import argparse
import difflib
import hashlib
import json
import os
from pathlib import Path
import select
import shutil
import socket
import subprocess
import tempfile
import time


class Rpc:
    def __init__(self, connection):
        self.connection = connection
        self.stream = connection.makefile("rb")
        self.request_id = 0

    def close(self):
        self.stream.close()

    def call(self, method, params=None):
        self.request_id += 1
        payload = json.dumps({
            "jsonrpc": "2.0", "id": self.request_id,
            "method": method, "params": params or {},
        }).encode()
        self.connection.sendall(f"Content-Length: {len(payload)}\r\n\r\n".encode() + payload)
        while True:
            headers = {}
            while (line := self.stream.readline()) != b"\r\n":
                if not line:
                    raise EOFError("editor closed the RPC socket")
                name, value = line.split(b":", 1)
                headers[name.lower()] = value.strip()
            reply = json.loads(self.stream.read(int(headers[b"content-length"])))
            if reply.get("id") != self.request_id:
                continue
            if "error" in reply:
                raise RuntimeError(f"{method}: {reply['error']}")
            return reply["result"]


def await_socket(connection, endpoint, process):
    deadline = time.monotonic() + 30
    while process.poll() is None and time.monotonic() < deadline:
        try:
            connection.connect(str(endpoint))
            return
        except (FileNotFoundError, ConnectionRefusedError):
            time.sleep(0.05)
    raise RuntimeError(f"editor RPC unavailable (exit status {process.poll()})")


def stop(process):
    if process.poll() is None:
        process.terminate()
        try:
            process.wait(timeout=5)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()


def workspace_file(workspace, relative):
    path = (workspace / relative).resolve()
    if path == workspace or not path.is_relative_to(workspace):
        raise ValueError(f"path must be within the scenario workspace: {relative}")
    return path


def capture(rpc, step, workspace, data, output):
    params = {"areas": step["areas"]} if "areas" in step else {}
    state = rpc.call("state.dump", params)
    if "areas" in params and set(state.get("areas", {})) != set(params["areas"]):
        raise RuntimeError("state.dump did not return the requested areas")
    buffers = [rpc.call("buffer.getLines", {"buffer_id": buf["id"]}) for buf in state["buffers"]]
    output.mkdir()
    for name, value in [("state.json", state), ("buffers.json", buffers)]:
        (output / name).write_text(json.dumps(value, indent=2, sort_keys=True) + "\n")
    for relative in step.get("files", []):
        source = workspace_file(workspace, relative)
        destination = output / "files" / source.relative_to(workspace)
        destination.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source, destination)
    if step.get("session"):
        rpc.call("command.run", {"cmd": "wssave"})
        sessions = sorted((data / "workspaces").glob("*.json"))
        if not sessions:
            raise RuntimeError("wssave did not produce workspace session JSON")
        (output / "sessions").mkdir()
        for session in sessions:
            shutil.copyfile(session, output / "sessions" / session.name)
    if step.get("screenshot"):
        result = rpc.call("ui.screenshot")
        shutil.copyfile(result["path"], output / "screenshot.png")


def run(executable, scenario, scratch, display, output):
    output.mkdir()
    workspace = scratch / "workspace"
    workspace.mkdir()
    home = scratch / "home"
    home.mkdir()
    env = {**os.environ, "DISPLAY": display, "HOME": str(home)}
    for variable, name in [("XDG_DATA_HOME", "data"), ("XDG_CONFIG_HOME", "config"),
                           ("XDG_CACHE_HOME", "cache"), ("XDG_STATE_HOME", "state")]:
        env[variable] = str(home / name)
    data = home / "data" / "mep"
    for relative, contents in scenario.get("fixtures", {}).items():
        path = workspace_file(workspace, relative)
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(contents)
    args = [str(executable), *scenario.get("args", [])]
    with (output / "editor.log").open("w") as log:
        process = subprocess.Popen(args, cwd=workspace, env=env, stdout=log, stderr=log)
        try:
            with socket.socket(socket.AF_UNIX) as connection:
                connection.settimeout(120)  # math-corpus renders ~2,200 PNGs in one call
                endpoint = data / "agent-sockets" / f"{process.pid}.sock"
                await_socket(connection, endpoint, process)
                rpc = Rpc(connection)
                try:
                    for index, step in enumerate(scenario["steps"], 1):
                        if "method" in step:
                            result = rpc.call(step["method"], step.get("params"))
                            for key, expected in step.get("expect", {}).items():
                                if not isinstance(result, dict) or key not in result or result[key] != expected:
                                    raise RuntimeError(f"step {index}: expected {key}={expected!r}, got {result!r}")
                        time.sleep(step.get("settle_ms", 0) / 1000)
                        if "checkpoint" in step:
                            name = step["checkpoint"]
                            if not name or Path(name).name != name or name in {".", "..", "editor.log"}:
                                raise ValueError(f"invalid checkpoint name: {name!r}")
                            capture(rpc, step, workspace, data, output / name)
                finally:
                    rpc.close()
        finally:
            stop(process)
            shutil.rmtree(workspace)
            shutil.rmtree(home)


def compare(before, after):
    def artifacts(directory):
        return {
            path.relative_to(directory)
            for checkpoint in directory.iterdir() if checkpoint.is_dir()
            for path in checkpoint.rglob("*") if path.is_file()
        }

    left_paths, right_paths = artifacts(before), artifacts(after)
    matched = left_paths == right_paths
    for path in sorted(left_paths ^ right_paths):
        print(f"Only in {'before' if path in left_paths else 'after'}: {path}")
    for path in sorted(left_paths & right_paths):
        left, right = before / path, after / path
        if path.name == "screenshot.png" and len(path.parts) == 2:
            from PIL import Image

            with Image.open(left) as first, Image.open(right) as second:
                equal = first.size == second.size and first.convert("RGBA").tobytes() == second.convert("RGBA").tobytes()
        else:
            equal = left.read_bytes() == right.read_bytes()
        if equal:
            continue
        matched = False
        print(f"Mismatch: {path}")
        if path.suffix == ".json" and "files" not in path.parts[1:-1]:
            print("".join(difflib.unified_diff(
                left.read_text().splitlines(keepends=True), right.read_text().splitlines(keepends=True),
                fromfile=str(left), tofile=str(right),
            )), end="")
        else:
            for file in (left, right):
                print(f"  {hashlib.sha256(file.read_bytes()).hexdigest()}  {file}")
    return matched and bool(left_paths)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--before", required=True, type=Path, help="reference native executable")
    parser.add_argument("--after", required=True, type=Path, help="candidate native executable")
    parser.add_argument("--output", required=True, type=Path, help="new directory for replay artifacts")
    parser.add_argument("--screenshot-all", action="store_true", help="take a screenshot at every checkpoint")
    parser.add_argument("scenario", type=Path)
    options = parser.parse_args()
    scenario = json.loads(options.scenario.read_text())
    if options.screenshot_all:
        for step in scenario["steps"]:
            if "checkpoint" in step:
                step["screenshot"] = True
    for executable in (options.before, options.after):
        if not executable.is_file() or not os.access(executable, os.X_OK):
            parser.error(f"invalid executable: {executable}")
    if any(step.get("screenshot") for step in scenario["steps"]):
        try:
            import PIL  # noqa: F401
        except ImportError:
            parser.error("screenshot checkpoints require Pillow")
    options.output.mkdir(parents=True)
    with tempfile.TemporaryDirectory(prefix="mep-replay-", dir="/tmp") as directory:
        read_fd, write_fd = os.pipe()
        with os.fdopen(read_fd) as ready, os.fdopen(write_fd) as signal, (options.output / "xvfb.log").open("w") as log:
            display = subprocess.Popen(
                ["Xvfb", "-displayfd", str(signal.fileno()), "-screen", "0", "1280x900x24", "-nolisten", "tcp"],
                pass_fds=(signal.fileno(),), stdout=log, stderr=log,
            )
            signal.close()
            try:
                if not select.select([ready], [], [], 15)[0]:
                    raise RuntimeError(f"Xvfb startup timed out; see {log.name}")
                number = ready.readline().strip()
                if not number.isdecimal():
                    raise RuntimeError(f"Xvfb failed to start; see {log.name}")
                for label, executable in [("before", options.before), ("after", options.after)]:
                    run(executable.resolve(), scenario, Path(directory), ":" + number, options.output / label)
            finally:
                stop(display)
    if compare(options.output / "before", options.output / "after"):
        print(f"Replay matched: {options.scenario.name}")
        return 0
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
