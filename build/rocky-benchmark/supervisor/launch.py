#!/usr/bin/env python3
"""Run the single-panel bench with independent KMS, Rocky, instrument and simulated alert processes."""

import argparse
from contextlib import ExitStack
import json
import os
from pathlib import Path
import selectors
import signal
import socket
import subprocess
import sys
import time


def launch(args, processes):
    """Pass only each role's own endpoint. Only the supervisor inherits the primary DRM file."""
    env = os.environ.copy()
    for key in ("ROCKY_PANEL_FD", "ROCKY_PANEL_TRANSPORT", "ROCKY_KMS_CSV", "ROCKY_PANEL_DMABUF",
                "ROCKY_SCENE_FD", "ROCKY_INSTRUMENT_FD", "ROCKY_ALERT_FD", "ROCKY_OVERLAY_FD",
                "ROCKY_HEARTBEAT_FD", "ROCKY_GUI_FD", "ROCKY_X11_PRESENT"):
        env.pop(key, None)
    with ExitStack() as stack:
        panel = os.open(args.device, os.O_RDWR | os.O_CLOEXEC)
        stack.callback(os.close, panel)
        server = dict(env, ROCKY_PANEL_FD=str(panel))
        handles = [panel, args.pulse]
        server["ROCKY_HEARTBEAT_FD"] = str(args.pulse)
        roles = {}
        sessions = ["scene", "instrument", "alert"]
        if args.qt_page:
            sessions.append("gui")
        for role in sessions:
            left, right = socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET)
            stack.enter_context(left)
            stack.enter_context(right)
            handles.append(left.fileno())
            server[f"ROCKY_{role.upper()}_FD"] = str(left.fileno())
            roles[role] = right.fileno()
        processes["supervisor"] = subprocess.Popen([args.bin_dir / "rocky_panel_supervisor"],
                                                   pass_fds=handles, env=server)
        for role in ("instrument", "alert"):
            overlay = dict(env, ROCKY_OVERLAY_FD=str(roles[role]), ROCKY_B612_FONT=str(args.font))
            processes[role] = subprocess.Popen([args.bin_dir / "rocky_panel_overlay", role],
                                               pass_fds=(roles[role],), env=overlay)
        if args.qt_page:
            gui = dict(env, ROCKY_OVERLAY_FD=str(roles["gui"]), ROCKY_B612_FONT=str(args.font),
                       QT_QPA_PLATFORM="offscreen")
            processes["gui"] = subprocess.Popen([args.bin_dir / "rocky_panel_qt"], pass_fds=(roles["gui"],), env=gui)
        scene = dict(env, ROCKY_PANEL_FD=str(roles["scene"]), ROCKY_PANEL_TRANSPORT="supervisor",
                     ROCKY_PANEL_DMABUF="1", ROCKY_PRESENT_LOW_LATENCY="0")
        processes["scene"] = subprocess.Popen(args.command, pass_fds=(roles["scene"],), env=scene)


def stop(processes):
    """Stop only owned children. A frozen client cannot hold up teardown indefinitely."""
    for child in reversed(list(processes.values())):
        if child.poll() is None:
            child.terminate()
    end = time.monotonic() + 1
    for child in processes.values():
        try:
            child.wait(timeout=max(0, end - time.monotonic()))
        except subprocess.TimeoutExpired:
            child.kill()
            child.wait(timeout=1)


def run(args):
    """Keep healthy producers alive on client failure. Let the service manager restart lost scanout."""
    stopping = False

    def request_stop(*_):
        """Defer shutdown to the process owner outside signal handling."""
        nonlocal stopping
        stopping = True

    signal.signal(signal.SIGTERM, request_stop)
    signal.signal(signal.SIGINT, request_stop)
    children = {}
    reported = set()
    reader, args.pulse = os.pipe2(os.O_NONBLOCK | os.O_CLOEXEC)
    published = False
    try:
        try:
            launch(args, children)
        finally:
            os.close(args.pulse)
        if args.pid_file:
            with args.pid_file.open("x", encoding="utf-8") as file:
                published = True
                json.dump({role: proc.pid for role, proc in children.items()}, file)
        with selectors.DefaultSelector() as selector:
            selector.register(reader, selectors.EVENT_READ)
            deadline = time.monotonic() + 5.0
            while not stopping:
                if selector.select(0.25):
                    if not os.read(reader, 4096):
                        print("Panel supervisor stopped", file=sys.stderr)
                        return 1
                    deadline = time.monotonic() + 3.0
                if time.monotonic() > deadline:
                    print("Panel supervisor has stopped confirming flips", file=sys.stderr)
                    return 1
                for role, proc in children.items():
                    if role not in reported and proc.poll() is not None:
                        reported.add(role)
                        print(f"Panel {role} exited with status {proc.returncode}", file=sys.stderr)
                        if role == "supervisor":
                            return 1
        return 0
    finally:
        os.close(reader)
        try:
            stop(children)
        finally:
            if published:
                args.pid_file.unlink(missing_ok=True)


def main():
    """Require an explicit scene command and the B612 font before taking the dedicated display."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--device", default="/dev/dri/card0")
    parser.add_argument("--bin-dir", type=Path, default=Path(__file__).resolve().parent)
    parser.add_argument("--qt-page", action="store_true", help="Require a fourth plane for the full-screen Qt bench page")
    parser.add_argument("--font", type=Path, required=True)
    parser.add_argument("--pid-file", type=Path, help="Optional fresh path in a private bench directory")
    parser.add_argument("command", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    if args.command[:1] == ["--"]:
        args.command.pop(0)
    if not args.command or not args.font.is_file():
        parser.error("Provide a readable --font and the Rocky command after --")
    programs = ["rocky_panel_supervisor", "rocky_panel_overlay"]
    if args.qt_page:
        programs.append("rocky_panel_qt")
    for program in programs:
        if not os.access(args.bin_dir / program, os.X_OK):
            parser.error(f"Cannot execute {args.bin_dir / program}")
    return run(args)


if __name__ == "__main__":
    sys.exit(main())
