#!/usr/bin/env python3
"""Run the dedicated KMS display and independently replace failed producer processes."""

import argparse
from array import array
from collections import deque
from contextlib import ExitStack
from dataclasses import dataclass, field
import json
import os
from pathlib import Path
import secrets
import selectors
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import time
from typing import Optional


# Private launcher channel. Only the supervisor can request that an active generation be reaped.
PACKET = struct.Struct("=IIIIIIIIQQQII")
MAGIC = 0x524B5902
ATTACH = 0
RESTART = 3
ROLES = ("scene", "instrument", "alert", "gui")
RESTART_WINDOW = 60.0
RESTART_LIMIT = 3
STOP_GRACE = 0.25


@dataclass
class Producer:
    """Track one owned process and its per-role restart budget on the monotonic clock."""

    name: str
    generation: int = 0
    process: Optional[subprocess.Popen] = None
    attempts: deque = field(default_factory=deque)
    due: float = 0.0
    kill_at: Optional[float] = None
    failures: int = 0
    started: float = 0.0
    attempted: bool = False


def panel_environment():
    """Strip inherited panel descriptors and session IDs before assigning each private endpoint."""
    env = os.environ.copy()
    for key in ("ROCKY_PANEL_FD", "ROCKY_PANEL_TRANSPORT", "ROCKY_KMS_CSV", "ROCKY_PANEL_DMABUF",
                "ROCKY_SCENE_FD", "ROCKY_INSTRUMENT_FD", "ROCKY_ALERT_FD", "ROCKY_OVERLAY_FD",
                "ROCKY_HEARTBEAT_FD", "ROCKY_GUI_FD", "ROCKY_X11_PRESENT", "ROCKY_RECOVERY_FD",
                "ROCKY_PANEL_GUI", "ROCKY_COCKPIT_SESSION"):
        env.pop(key, None)
    return env


def start_supervisor(args, env, control, pulse):
    """The launcher closes its DRM file immediately after handing it to the supervisor."""
    panel = os.open(args.device, os.O_RDWR | os.O_CLOEXEC)
    try:
        server = dict(env, ROCKY_PANEL_FD=str(panel), ROCKY_HEARTBEAT_FD=str(pulse),
                      ROCKY_RECOVERY_FD=str(control.fileno()))
        if args.qt_page:
            server["ROCKY_PANEL_GUI"] = "1"
        return subprocess.Popen([args.bin_dir / "rocky_panel_supervisor"],
                                pass_fds=(panel, pulse, control.fileno()), env=server)
    finally:
        os.close(panel)


def start_producer(args, env, control, producer, cockpit_session):
    """Start a new generation and offer the supervisor a dedicated, one-use peer descriptor."""
    with ExitStack() as stack:
        left, right = socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        stack.enter_context(left)
        stack.enter_context(right)
        name = producer.name
        client = env.copy()
        if cockpit_session and name in ("scene", "gui"):
            client["ROCKY_COCKPIT_SESSION"] = cockpit_session
        if name == "scene":
            client.update(ROCKY_PANEL_FD=str(right.fileno()), ROCKY_PANEL_TRANSPORT="supervisor",
                          ROCKY_PANEL_DMABUF="1", ROCKY_PRESENT_LOW_LATENCY="0")
            command = args.command
        else:
            client.update(ROCKY_OVERLAY_FD=str(right.fileno()), ROCKY_B612_FONT=str(args.font))
            if name == "gui":
                client["QT_QPA_PLATFORM"] = "offscreen"
                command = [args.bin_dir / "rocky_panel_qt"]
            else:
                command = [args.bin_dir / "rocky_panel_overlay", name]
        try:
            producer.process = subprocess.Popen(command, pass_fds=(right.fileno(),), env=client)
        except OSError as error:
            print(f"Panel {name} launch failed: {error}", file=sys.stderr)
            return
        producer.generation += 1
        producer.started = time.monotonic()
        record = PACKET.pack(MAGIC, ATTACH, ROLES.index(name), 0, 0, 0, 0, 0,
                             0, producer.generation, 0, 0, 0)
        if control.sendmsg([record], [(socket.SOL_SOCKET, socket.SCM_RIGHTS, array("i", [left.fileno()]))]) != len(record):
            raise RuntimeError("Panel supervisor did not receive a complete producer handoff")
        print(f"Panel {name} generation={producer.generation} pid={producer.process.pid}", file=sys.stderr)


def schedule_retry(producer, now):
    """Avoid repeatedly starting a role that fails immediately after each launch."""
    producer.failures += 1
    producer.due = now + min(0.25 * 2 ** (min(4, producer.failures) - 1), 2.0)


def maintain(args, env, control, producer, cockpit_session, now):
    """Reap or escalate without blocking the other roles, then start a replacement within its budget."""
    if producer.process is not None:
        status = producer.process.poll()
        if status is None:
            if producer.kill_at is not None and now >= producer.kill_at:
                producer.process.kill()
                producer.kill_at = None
            return False
        print(f"Panel {producer.name} generation={producer.generation} exited with status {status}", file=sys.stderr)
        producer.process = None
        producer.kill_at = None
        if now - producer.started >= RESTART_WINDOW:
            producer.failures = 0
        schedule_retry(producer, now)
        return True

    if now < producer.due:
        return False
    while producer.attempts and now - producer.attempts[0] >= RESTART_WINDOW:
        producer.attempts.popleft()
    if len(producer.attempts) >= RESTART_LIMIT:
        producer.due = producer.attempts[0] + RESTART_WINDOW
        print(f"Panel {producer.name} restart budget exhausted until the next window", file=sys.stderr)
        return False

    if producer.attempted:
        producer.attempts.append(now)
    producer.attempted = True
    start_producer(args, env, control, producer, cockpit_session)
    if producer.process is None:
        schedule_retry(producer, now)
        return False
    return True


def handle_restart(control, producers):
    """Honor only restart requests for the active role generation. Late requests are harmless."""
    record = control.recv(PACKET.size + 1)
    if len(record) != PACKET.size:
        raise RuntimeError("Incomplete panel restart request")
    magic, kind, role, slot, width, height, pitch, fmt, size, generation, stamp, vblank, flags = PACKET.unpack(record)
    if (magic != MAGIC or kind != RESTART or role >= len(producers) or not generation or
            any((slot, width, height, pitch, fmt, size, stamp, vblank, flags))):
        raise RuntimeError("Invalid panel restart request")
    producer = producers[ROLES[role]]
    if producer.process is None or producer.generation != generation or producer.kill_at is not None:
        return
    print(f"Panel {producer.name} generation={generation} requested replacement", file=sys.stderr)
    producer.process.terminate()
    producer.kill_at = time.monotonic() + STOP_GRACE


def update_pids(path, supervisor, producers, initial=False):
    """Publish a complete PID map atomically. Never replace a PID map owned by another launcher."""
    if path is None:
        return
    table = {"supervisor": supervisor.pid}
    table.update({p.name: p.process.pid for p in producers.values() if p.process is not None})
    with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", dir=path.parent, delete=False) as handle:
        temporary = Path(handle.name)
        try:
            json.dump(table, handle)
            handle.close()
            if initial:
                os.link(temporary, path)
            else:
                os.replace(temporary, path)
        finally:
            temporary.unlink(missing_ok=True)


def stop(processes):
    """Shut down owned children with a bounded wait even if a driver leaves a child uninterruptible."""
    processes = list(processes)
    for child in reversed(processes):
        if child.poll() is None:
            child.terminate()
    end = time.monotonic() + 1.0
    for child in processes:
        try:
            child.wait(timeout=max(0, end - time.monotonic()))
        except subprocess.TimeoutExpired:
            child.kill()
    end = time.monotonic() + 1.0
    for child in processes:
        try:
            child.wait(timeout=max(0, end - time.monotonic()))
        except subprocess.TimeoutExpired:
            print(f"Panel child {child.pid} could not be reaped", file=sys.stderr)


def run(args):
    """Watch KMS progress and replace producer sessions without delegating recovery to the display service."""
    stopping = False

    def request_stop(*_):
        """Defer shutdown to the process owner outside signal handling."""
        nonlocal stopping
        stopping = True

    signal.signal(signal.SIGTERM, request_stop)
    signal.signal(signal.SIGINT, request_stop)
    env = panel_environment()
    cockpit_session = secrets.token_hex(16) if args.qt_page else None
    producers = {name: Producer(name) for name in ROLES[:4 if args.qt_page else 3]}
    supervisor = None
    published = False
    reader, writer = os.pipe2(os.O_NONBLOCK | os.O_CLOEXEC)
    try:
        with ExitStack() as stack:
            control, peer = socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET)
            stack.enter_context(control)
            stack.enter_context(peer)
            control.setblocking(False)
            try:
                supervisor = start_supervisor(args, env, peer, writer)
            finally:
                os.close(writer)
                writer = -1
                peer.close()
            update_pids(args.pid_file, supervisor, producers, initial=True)
            published = args.pid_file is not None

            with selectors.DefaultSelector() as selector:
                selector.register(reader, selectors.EVENT_READ, "display")
                selector.register(control, selectors.EVENT_READ, "control")
                deadline = time.monotonic() + 5.0
                while not stopping:
                    for key, _ in selector.select(0.05):
                        if key.data == "display":
                            if not os.read(reader, 4096):
                                raise RuntimeError("Panel supervisor stopped")
                            deadline = time.monotonic() + 3.0
                        else:
                            handle_restart(control, producers)
                    now = time.monotonic()
                    if now > deadline:
                        raise RuntimeError("Panel supervisor has stopped confirming flips")
                    changed = False
                    for producer in producers.values():
                        changed |= maintain(args, env, control, producer, cockpit_session, now)
                    if changed:
                        update_pids(args.pid_file, supervisor, producers)
        return 0
    except (OSError, RuntimeError) as error:
        print(f"Panel launcher: {error}", file=sys.stderr)
        return 1
    finally:
        if writer >= 0:
            os.close(writer)
        os.close(reader)
        children = [supervisor] if supervisor is not None else []
        children.extend(p.process for p in producers.values() if p.process is not None)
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
    parser.add_argument("--qt-page", action="store_true", help="Require a fourth plane for the Qt cockpit")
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
