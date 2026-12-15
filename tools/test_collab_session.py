#!/usr/bin/env python3
"""Run the collaboration integration test against an isolated local relay."""

import http.client
import json
import os
from pathlib import Path
from queue import Queue
import re
import secrets
import subprocess
import sys
from threading import Thread


def main(build_dir):
    token = secrets.token_hex(32)
    relay = subprocess.Popen(
        [str(build_dir / "mep-collabd"), "--loopback", "--port", "0"],
        env={**os.environ, "MEP_COLLAB_ADMIN_TOKEN": token},
        stdout=subprocess.PIPE,
        text=True,
    )
    try:
        startup = Queue()
        Thread(target=lambda: startup.put(relay.stdout.readline()), daemon=True).start()
        line = startup.get(timeout=10)
        match = re.fullmatch(r"mep-collabd listening on 127\.0\.0\.1:(\d+)\s*", line)
        if not match:
            raise RuntimeError(f"relay did not start on loopback: {line!r}")
        port = int(match[1])
        connection = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
        try:
            connection.request("POST", "/v1/sessions", headers={"Authorization": f"Bearer {token}"})
            response = connection.getresponse()
            if response.status != 201:
                raise RuntimeError(f"could not create collaboration test room: HTTP {response.status}")
            room = json.load(response)
        finally:
            connection.close()
        uri = f"ws://127.0.0.1:{port}{room['path']}?secret={room['secret']}"
        subprocess.run([str(build_dir / "mep-collab-session-test"), uri], check=True, timeout=30)
    finally:
        if relay.poll() is None:
            relay.terminate()
            try:
                relay.wait(timeout=5)
            except subprocess.TimeoutExpired:
                relay.kill()
                relay.wait()
        relay.stdout.close()


if __name__ == "__main__":
    main(Path(sys.argv[1]))
