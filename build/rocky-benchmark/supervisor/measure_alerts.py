#!/usr/bin/env python3
"""Measure the supervised simulated alert plane. No filesystem or console traffic between pulses."""

import argparse
import csv
import json
import os
import signal
import sys
import time
from contextlib import contextmanager
from pathlib import Path


@contextmanager
def alert_session(pid_file):
    """Pin only this installation's alert simulator. Never follow a replacement during a capture."""
    table = json.loads(pid_file.read_text())
    pid = table["alert"]
    process = Path("/proc") / str(pid)
    binary = Path(__file__).resolve().with_name("rocky_panel_overlay")
    fd = os.pidfd_open(pid)
    try:
        if (pid <= 1 or not (process / "exe").samefile(binary) or
                (process / "cmdline").read_bytes().split(b"\0")[1:] != [b"alert", b""] or
                json.loads(pid_file.read_text()).get("alert") != pid):
            raise ValueError("The launcher does not identify this installation's active alert simulator")
        yield fd, pid, table["supervisor"]
    finally:
        os.close(fd)


def pulse(fd):
    """Bracket only the kernel handoff on the KMS monotonic clock. The caller retains the pidfd."""
    before = time.monotonic_ns()
    signal.pidfd_send_signal(fd, signal.SIGUSR1)
    after = time.monotonic_ns()
    return before, after


def capture(pid_file, pairs, interval_ms):
    """Preallocate the burst and emit observations after the last clear. Never catch up with back-to-back toggles."""
    samples = [None] * (pairs * 2)
    interval = interval_ms * 1_000_000
    with alert_session(pid_file) as (fd, pid, supervisor):
        due = time.monotonic_ns()
        for index in range(len(samples)):
            remaining = due - time.monotonic_ns()
            if remaining > 0:
                time.sleep(remaining / 1e9)
            before, after = pulse(fd)
            samples[index] = (supervisor, pid, due, before, after)
            due = after + interval
        # Allow the final clear to latch before the caller collects the journal.
        time.sleep(interval / 1e9)
    writer = csv.writer(sys.stdout, lineterminator="\n")
    writer.writerow(("supervisor", "alert", "due_ns", "before_ns", "after_ns"))
    writer.writerows(samples)


def summarize(capture_file, journal):
    """Match one launcher's isolated KMS transitions in order. Never use the journal's arrival clock."""
    with capture_file.open(newline="") as stream:
        samples = [{key: int(value) for key, value in row.items()} for row in csv.DictReader(stream)]
    if not samples or len(samples) % 2:
        raise ValueError("Expected complete simulated alert pairs")
    events = []
    with journal.open() as stream:
        for line in stream:
            if line.startswith("KMS slot role=Alert "):
                events.append(dict(field.split("=", 1) for field in line.split()[2:]))
    if len(events) != len(samples):
        raise ValueError(f"{len(samples)} requests but {len(events)} transitions. Check log scope and coalescing")

    columns = ("state", "due_us", "before_us", "after_us", "sample_us", "flip_us", "wake_late_us",
               "send_us", "to_sample_us", "sample_to_flip_us", "send_to_flip_us", "due_to_flip_us")
    rows = []
    previous_flip = previous_seq = 0
    for index, (sample, event) in enumerate(zip(samples, events)):
        due, before, after = (sample[key] // 1000 for key in ("due_ns", "before_ns", "after_ns"))
        observed, flip, seq = (int(event[key]) for key in ("time_us", "vblank_us", "seq"))
        expected = "inactive" if index % 2 else "active"
        if (event["state"] != expected or seq <= previous_seq or not previous_flip < due <= before <= after or
                not before <= observed <= flip or any(sample[k] != samples[0][k] for k in ("alert", "supervisor"))):
            raise ValueError(f"Unmatched transition {index + 1}. Do not pair across restarts or overlapping changes")
        rows.append((expected, due, before, after, observed, flip, before - due, after - before,
                     observed - before, flip - observed, flip - before, flip - due))
        previous_flip, previous_seq = flip, seq
    writer = csv.writer(sys.stdout, lineterminator="\n")
    writer.writerow(columns)
    writer.writerows(rows)


def main():
    """Run only on an idle, initially inactive simulator or analyze a bounded capture offline."""
    parser = argparse.ArgumentParser(description=__doc__)
    modes = parser.add_subparsers(dest="mode", required=True)
    send = modes.add_parser("capture", help="Toggle only the test display's inactive simulated warning")
    send.add_argument("--pid-file", type=Path, required=True)
    send.add_argument("--pairs", type=int, default=10)
    send.add_argument("--interval-ms", type=int, default=320)
    report = modes.add_parser("report", help="Check all transitions against a scoped journalctl -o cat log")
    report.add_argument("samples", type=Path)
    report.add_argument("journal", type=Path)
    args = parser.parse_args()
    try:
        if args.mode == "capture":
            if not 1 <= args.pairs <= 10000 or not 100 <= args.interval_ms <= 60000:
                parser.error("Use 1 to 10000 pairs at intervals of 100 to 60000 ms")
            capture(args.pid_file, args.pairs, args.interval_ms)
        else:
            summarize(args.samples, args.journal)
    except (OSError, KeyError, TypeError, ValueError, csv.Error) as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
