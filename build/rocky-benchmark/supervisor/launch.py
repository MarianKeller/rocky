#!/usr/bin/env python3
"""Run the dedicated KMS display in service or bounded benchmark mode."""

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
    for key in ("DISPLAY", "XAUTHORITY", "WAYLAND_DISPLAY"):
        env.pop(key, None)
    for key in ("ROCKY_PANEL_FD", "ROCKY_PANEL_TRANSPORT", "ROCKY_KMS_CSV", "ROCKY_PANEL_DMABUF",
                "ROCKY_SCENE_FD", "ROCKY_INSTRUMENT_FD", "ROCKY_ALERT_FD", "ROCKY_OVERLAY_FD",
                "ROCKY_HEARTBEAT_FD", "ROCKY_GUI_FD", "ROCKY_X11_PRESENT", "ROCKY_RECOVERY_FD",
                "ROCKY_PANEL_GUI", "ROCKY_COCKPIT_SESSION", "ROCKY_STARTUP_CHART",
                "ROCKY_STARTUP_CHART_CONFIG", "ROCKY_STARTUP_CHART_WORKLOAD"):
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
        if args.startup_chart:
            chart, config, workload = args.startup_chart
            server.update(ROCKY_STARTUP_CHART=str(chart), ROCKY_STARTUP_CHART_CONFIG=str(config),
                          ROCKY_STARTUP_CHART_WORKLOAD=str(workload))
        with ExitStack() as stack:
            log = None
            if args.benchmark_report:
                log = stack.enter_context((args.benchmark_report / "kms.log").open("xb"))
                log.write(f"Panel launcher start_us={args.started_us}\n".encode("ascii"))
                log.flush()
            return subprocess.Popen([args.bin_dir / "rocky_panel_supervisor"],
                                    pass_fds=(panel, pulse, control.fileno()), env=server, stderr=log)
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
                          ROCKY_PANEL_DMABUF="1", ROCKY_PRESENT_LOW_LATENCY="1" if args.scene_buffers == 3 else "0")
            if args.benchmark_report:
                client["ROCKY_KMS_CSV"] = str(args.benchmark_report / "flips.csv")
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


def handle_restart(control, producers, bounded=False):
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
    if bounded:
        if producer.name != "scene":
            raise RuntimeError(f"Panel {producer.name} lost its benchmark session")
        # A normal scene shutdown closes its socket before process exit. Wait for the scene's status and trace.
        return
    print(f"Panel {producer.name} generation={generation} requested replacement", file=sys.stderr)
    producer.process.terminate()
    producer.kill_at = time.monotonic() + STOP_GRACE


def poll_benchmark(args, producers):
    """Treat loss of an overlay as failure and reap the scene with its own Linux peak RSS."""
    for name, producer in producers.items():
        if name != "scene" and (status := producer.process.poll()) is not None:
            raise RuntimeError(f"Panel {name} exited during the benchmark (status {status})")
    scene = producers["scene"]
    pid, status, usage = os.wait4(scene.process.pid, os.WNOHANG)
    if not pid:
        return None
    status = os.waitstatus_to_exitcode(status)
    # Popen also owns this PID. Tell it the status before shutdown can try to reap or signal it.
    scene.process.returncode = status
    with (args.benchmark_report / "peak-rss-kib.txt").open("x", encoding="ascii") as stream:
        stream.write(f"{usage.ru_maxrss}\n")
    if status < 0:
        print(f"Panel scene was terminated by signal {-status}", file=sys.stderr)
        return 128 - status
    if status:
        print(f"Panel scene exited with status {status}", file=sys.stderr)
        return status
    if not (args.benchmark_report / "flips.csv").stat().st_size:
        raise RuntimeError("Panel scene exited without a KMS trace")
    print("Panel scene completed the benchmark", file=sys.stderr)
    return 0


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
    args.started_us = time.monotonic_ns() // 1000
    stopping = None

    def request_stop(signum, _):
        """Defer shutdown to the process owner outside signal handling."""
        nonlocal stopping
        stopping = signum

    signal.signal(signal.SIGTERM, request_stop)
    signal.signal(signal.SIGINT, request_stop)
    if args.benchmark_report:
        signal.signal(signal.SIGHUP, request_stop)
    env = panel_environment()
    cockpit_session = secrets.token_hex(16) if args.qt_page else None
    producers = {name: Producer(name) for name in ROLES[:4 if args.qt_page else 3]}
    supervisor = None
    published = False
    result = 0
    reader, writer = os.pipe2(os.O_NONBLOCK | os.O_CLOEXEC)
    stack = ExitStack()
    try:
        control, peer = socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        stack.enter_context(control)
        stack.enter_context(peer)
        control.setblocking(False)
        supervisor = start_supervisor(args, env, peer, writer)
        os.close(writer)
        writer = -1
        peer.close()
        update_pids(args.pid_file, supervisor, producers, initial=True)
        published = args.pid_file is not None
        if args.benchmark_report:
            for producer in producers.values():
                start_producer(args, env, control, producer, cockpit_session)
                if producer.process is None:
                    raise RuntimeError(f"Panel {producer.name} could not start the benchmark")
            update_pids(args.pid_file, supervisor, producers)

        with selectors.DefaultSelector() as selector:
            selector.register(reader, selectors.EVENT_READ, "display")
            selector.register(control, selectors.EVENT_READ, "control")
            deadline = time.monotonic() + 5.0
            while stopping is None:
                for key, _ in selector.select(0.05):
                    if key.data == "display":
                        if not os.read(reader, 4096):
                            raise RuntimeError(f"Panel supervisor stopped (status {supervisor.poll()})")
                        deadline = time.monotonic() + 3.0
                    else:
                        handle_restart(control, producers, bounded=args.benchmark_report is not None)
                now = time.monotonic()
                if now > deadline:
                    raise RuntimeError("Panel supervisor has stopped confirming flips")
                if args.benchmark_report:
                    result = poll_benchmark(args, producers)
                    if result is not None:
                        break
                else:
                    changed = False
                    for producer in producers.values():
                        changed |= maintain(args, env, control, producer, cockpit_session, now)
                    if changed:
                        update_pids(args.pid_file, supervisor, producers)
    except (OSError, RuntimeError) as error:
        print(f"Panel launcher: {error}", file=sys.stderr)
        return 1
    finally:
        if writer >= 0:
            os.close(writer)
        children = [p.process for p in producers.values() if p.process is not None]
        if supervisor is not None:
            children.append(supervisor)
        try:
            stop(children)
        finally:
            # Keep control and heartbeat open while the supervisor drains its last event.
            stack.close()
            os.close(reader)
            if published:
                args.pid_file.unlink(missing_ok=True)
    if args.benchmark_report:
        if stopping is not None:
            print(f"Panel launcher: benchmark aborted by signal {stopping}", file=sys.stderr)
            return 128 + stopping
        if result:
            return result
        if supervisor.returncode != 0:
            print(f"Panel launcher: supervisor shutdown status {supervisor.returncode}", file=sys.stderr)
            return 1
    return 0


def main():
    """Require an explicit scene command and the B612 font before taking the dedicated display."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--device", default="/dev/dri/card0")
    parser.add_argument("--bin-dir", type=Path, default=Path(__file__).resolve().parent)
    parser.add_argument("--qt-page", action="store_true", help="Require a fourth plane for the Qt cockpit")
    parser.add_argument("--font", type=Path, required=True)
    parser.add_argument("--scene-buffers", type=int, choices=(3, 4), default=4,
                        help="Imported scene buffers from the fixed four-slot supervisor pool")
    parser.add_argument("--startup-chart", type=Path, nargs=3, metavar=("IMAGE", "CONFIG", "WORKLOAD"),
                        help="Use a prepared static chart while the paired Rocky scene initializes")
    parser.add_argument("--pid-file", type=Path, help="Optional fresh path in a private bench directory")
    parser.add_argument("--benchmark-report", type=Path,
                        help="Run each producer once and save the KMS trace, supervisor log and scene peak RSS here")
    parser.add_argument("command", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    if args.command[:1] == ["--"]:
        args.command.pop(0)
    if not args.command or not args.font.is_file():
        parser.error("Provide a readable --font and the Rocky command after --")
    if args.startup_chart:
        # The supervisor checks the file contents. Also bind that pair to the actual scene command.
        _, config, workload = args.startup_chart
        pairs = (("--side-map", config), ("--valley-tour", workload))
        paired = all(args.command.count(flag) == 1 and
                     args.command.index(flag) + 1 < len(args.command) and
                     Path(args.command[args.command.index(flag) + 1]) == path for flag, path in pairs)
        overrides = {"--lap-window", "--site", "--alternate-sites", "--map-ranges", "--plan-replay", "--inset-map"}
        if not paired or overrides.intersection(args.command):
            print("Panel startup chart disabled for an unpaired opening view", file=sys.stderr)
            args.startup_chart = None
    if args.benchmark_report:
        args.benchmark_report = args.benchmark_report.resolve()
        if not args.benchmark_report.is_dir():
            parser.error("--benchmark-report must name an existing directory")
        for name in ("flips.csv", "kms.log", "peak-rss-kib.txt"):
            if (args.benchmark_report / name).exists():
                parser.error(f"Benchmark evidence already exists: {args.benchmark_report / name}")
    programs = ["rocky_panel_supervisor", "rocky_panel_overlay"]
    if args.qt_page:
        programs.append("rocky_panel_qt")
    for program in programs:
        if not os.access(args.bin_dir / program, os.X_OK):
            parser.error(f"Cannot execute {args.bin_dir / program}")
    return run(args)


if __name__ == "__main__":
    sys.exit(main())
