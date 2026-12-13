#!/usr/bin/env python3
"""Measure display cadence and locate late stages in a bounded KMS benchmark recording."""

import argparse
import csv
import json
import math
from collections import Counter
from pathlib import Path


def percentile(values, fraction):
    """Use a nearest-rank statistic so that the tail is always an observed interval."""
    return sorted(values)[math.ceil(len(values) * fraction) - 1] if values else None


def analyze(application, flips, refresh_hz):
    """Join FIFO events to frame starts and report active motion, excluding stationary setup."""
    if not math.isfinite(refresh_hz) or refresh_hz <= 0:
        raise ValueError("A positive finite display rate is required")
    if len(flips) < 2 or len(application) != len(flips) + 1:
        raise ValueError("Expected one initial modeset followed by one completed flip per application frame")
    period = 1_000_000 / refresh_hz
    totals = Counter()
    late = Counter()
    gaps, to_display, copy_time, render, submit = [], [], [], [], []
    for index, row in enumerate(flips):
        # The first swapchain image sets the mode. It has no page-flip event or sequence number.
        frame = application[index + 1]
        start = int(frame["monotonic_ns"]) // 1000
        queued = row["queued_us"]
        visible = row["vblank_us"]
        if not start <= queued <= start + int(frame["wall_us"]) + 1:
            raise ValueError(f"Unmatched application frame at flip {index + 1}")
        if not (queued <= row["ready_us"] <= row["prepared_us"] <= row["submit_us"] <=
                row["return_us"] <= row["read_us"] and row["submit_us"] <= visible <= row["read_us"]):
            raise ValueError(f"Inconsistent presentation clocks at flip {index + 1}")
        if not index:
            continue
        previous = flips[index - 1]
        intervals = (row["sequence"] - previous["sequence"]) % (1 << 32)
        gap = visible - previous["vblank_us"]
        if not intervals or gap <= 0 or abs(gap - intervals * period) > period * 0.5:
            raise ValueError(f"Invalid vblank sequence or refresh rate at flip {index + 1}")
        if previous["slot"] == row["slot"]:
            raise ValueError(f"Front buffer reused at flip {index + 1}")
        if frame["phase"] == "settle":
            totals["settle_misses"] += intervals - 1
            continue
        totals["misses"] += intervals - 1
        gaps.append(gap)
        to_display.append(visible - start)
        copy_time.append(row["prepared_us"] - row["ready_us"])
        signal = row["signal_us"]
        if signal:
            if signal > row["ready_us"]:
                raise ValueError(f"Fence signal after ready at flip {index + 1}")
            render.append(signal - queued)
        submit.append(row["return_us"] - row["submit_us"])
        if intervals > 1:
            # This identifies the first observed stage past the nominal deadline, not its root cause.
            due = previous["vblank_us"] + period
            for key in ("queued_us", "signal_us", "ready_us", "prepared_us", "submit_us", "return_us"):
                if row[key] > due:
                    late[key] += 1
                    break
            else:
                late["after_ioctl"] += 1
    if not gaps:
        raise ValueError("No motion intervals in the trace")
    return {
        "motion_flips": len(gaps),
        "motion_hz": round(len(gaps) * 1_000_000 / sum(gaps), 3),
        "missed_refreshes": totals["misses"],
        "missed_percent": round(100 * totals["misses"] / (len(gaps) + totals["misses"]), 4),
        "settle_misses": totals["settle_misses"],
        "gap_p99_us": percentile(gaps, 0.99),
        "gap_max_us": max(gaps),
        "frame_start_to_vblank_p50_us": percentile(to_display, 0.5),
        "frame_start_to_vblank_p99_us": percentile(to_display, 0.99),
        "fence_timestamps": len(render),
        "queue_to_signal_p95_us": percentile(render, 0.95),
        "ready_to_prepared_p50_us": percentile(copy_time, 0.5),
        "flip_ioctl_p99_us": percentile(submit, 0.99),
        "late_events_by_first_overdue_stage": dict(late),
    }


def main():
    """Read the paired CSVs after orderly shutdown. Reject truncated or mismatched captures."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("application", type=Path, help="rocky_benchmark --loop --laps N --output CSV")
    parser.add_argument("flips", type=Path, help="ROCKY_KMS_CSV file from the same run")
    parser.add_argument("--refresh-hz", type=float, default=60.07)
    args = parser.parse_args()
    try:
        with args.application.open(newline="") as stream:
            frames = list(csv.DictReader(stream))
        with args.flips.open(newline="") as stream:
            flips = [{k: int(v) for k, v in row.items()} for row in csv.DictReader(stream)]
        print(json.dumps(analyze(frames, flips, args.refresh_hz), indent=2))
    except (OSError, KeyError, TypeError, ValueError, csv.Error) as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
