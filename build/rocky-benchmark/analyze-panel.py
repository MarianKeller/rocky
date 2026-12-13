#!/usr/bin/env python3
"""Measure display cadence and locate late stages in a bounded KMS benchmark recording."""

import argparse
import csv
import json
import math
from collections import Counter, defaultdict
from pathlib import Path


def percentile(values, fraction):
    """Use a nearest-rank statistic so that the tail is always an observed interval."""
    return sorted(values)[math.ceil(len(values) * fraction) - 1] if values else None


def check_direct_reuse(application, flips, image_count):
    """Reject observed early reuse of a shared Vulkan/KMS slot, including setup and site transitions."""
    if image_count not in (3, 4):
        raise ValueError("A direct capture requires three or four images")
    released = {}
    counts = [0] * image_count
    front = None
    checked = 0
    shortest = None
    for index, row in enumerate(flips):
        slot = row["slot"]
        if not 0 <= slot < image_count:
            raise ValueError(f"Unexpected direct slot at flip {index + 1}")
        if counts[slot]:
            # The replacement's event retires the prior front. The initial modeset has no recorded slot.
            if slot not in released:
                raise ValueError(f"Direct slot {slot} still in use at flip {index + 1}")
            frame = application[index + 1]
            # Wall time ends after present. Subtract the recorded intervals, rounding outwards.
            # This bounds the latest possible record start. It does not timestamp the first GPU write.
            end = int(frame["monotonic_ns"]) // 1000 + int(frame["wall_us"]) + 2
            latest = end - int(frame["record_us"]) - int(frame["present_us"])
            margin = min(latest, row["queued_us"]) - released.pop(slot)
            if margin < 0:
                raise ValueError(f"Recording before direct slot {slot} release at flip {index + 1}")
            shortest = margin if shortest is None else min(shortest, margin)
            checked += 1
        counts[slot] += 1
        if front is not None:
            released[front] = row["read_us"]
        front = slot
    if not checked or not all(counts):
        raise ValueError("Direct trace must exercise the entire ring and show at least one reuse")
    return {"flips_per_slot": counts, "reuses_checked": checked, "min_record_margin_upper_bound_us": shortest}


def orbit_motion(application, seconds):
    """Measure simulated time advanced per recorded pose for a single unclipped closed track."""
    if not math.isfinite(seconds) or seconds <= 0 or len({row["site"] for row in application}) != 1:
        raise ValueError("Provide the positive period of a single closed orbit")
    previous = None
    repeats = 0
    steps, crossings = [], []
    for row in application:
        if row["phase"] == "settle":
            if previous is not None:
                raise ValueError("Unexpected settlement within a continuous orbit")
            continue
        lap = int(row["replay"])
        position = float(row["pose_fraction"])
        sequence = int(row["record_sequence"])
        if not 0 <= position <= 1:
            raise ValueError("Invalid orbit position")
        if previous is not None:
            last_lap, last_position, last_sequence = previous
            change = lap - last_lap
            advance = change + position - last_position
            if sequence != last_sequence + 1 or change not in (0, 1) or not 0 <= advance <= 1:
                raise ValueError("Discontinuous record sequence or reversed orbit progress")
            delta = advance * seconds * 1_000_000
            steps.append(delta)
            repeats += advance == 0
            if change:
                crossings.append(delta)
        previous = lap, position, sequence
    if not crossings:
        raise ValueError("Include at least two orbits to measure lap transitions")
    return {
        "period_s": seconds,
        "steps": len(steps),
        "repeated_positions": repeats,
        "step_p01_us": round(percentile(steps, 0.01), 1),
        "step_p99_us": round(percentile(steps, 0.99), 1),
        "crossings": len(crossings),
        "crossing_min_us": round(min(crossings), 1),
        "crossing_max_us": round(max(crossings), 1),
    }


def terrain_audit(application, flips):
    """Report surviving terrain signatures on matched visible scene receipts, never extrapolating across frames."""
    sites = {}
    for frame, row in zip(application, flips, strict=True):
        if row["hidden"]:
            if row["audit"]:
                raise ValueError("A hidden receipt cannot establish terrain coverage")
            continue
        site = sites.setdefault(frame["site"], dict(visible=0, masked_texture=0, inherited_texture=0,
                                load_errors=0, native_covered=0, native_attributed=0,
                                audited=0, unknown_frames=0, inherited_frames=0, direct_px=0,
                                inherited_px=0, unknown_px=0, max_unknown_px=0, worst_record=None, bounds=None))
        site["visible"] += 1
        site["masked_texture"] += int(frame["synthetic_nodata"]) > 0
        site["inherited_texture"] += int(frame["synthetic_inherited"]) > 0
        site["load_errors"] += int(frame["synthetic_failed"]) > 0
        for key in ("native_covered", "native_attributed"):
            site[key] += int(frame["synthetic_" + key]) == int(frame["synthetic_drawn"]) > 0
        if row["serial"] % 60:
            if row["audit"]:
                raise ValueError("Unexpected terrain audit cadence")
            continue
        counts = [row[k] for k in ("direct_px", "inherited_px", "unknown_px")]
        if row["audit"] != 1 or min(counts) < 0 or not 0 < sum(counts) <= 1200 * 960:
            raise ValueError(f"Invalid or missing terrain tags at receipt {row['serial']}")
        site["audited"] += 1
        site["unknown_frames"] += row["unknown_px"] > 0
        site["inherited_frames"] += row["inherited_px"] > 0
        for key in ("direct_px", "inherited_px", "unknown_px"):
            site[key] += row[key]
        if row["unknown_px"]:
            x, y, right, bottom = (row["unknown_" + k] for k in ("x0", "y0", "x1", "y1"))
            if not (0 <= x <= right < 1200 and 0 <= y <= bottom < 960 and
                    row["unknown_px"] <= (right - x + 1) * (bottom - y + 1)):
                raise ValueError("Impossible unknown terrain bounds")
            if row["unknown_px"] > site["max_unknown_px"]:
                site.update(max_unknown_px=row["unknown_px"], worst_record=row["record"], bounds=[x, y, right, bottom])
    if not sites or not all(site["audited"] for site in sites.values()):
        raise ValueError("No visible terrain samples for one or more sites")
    return sites


def supervised_summary(application, flips, refresh_hz):
    """Match supervised FIFO receipts to VSG records. Hidden flips retire slots but never count as visible content."""
    if len(application) != len(flips) or len(flips) < 2:
        raise ValueError("Expected one supervised receipt per recorded frame including startup")
    if not math.isfinite(refresh_hz) or refresh_hz <= 0:
        raise ValueError("A positive finite display rate is required")
    period = 1_000_000 / refresh_hz
    ages, gaps = [], []
    withdrawals = misses = settled = holds = 0
    last_visible = previous = None
    changed = {}
    view_mask = None
    for serial, (frame, row) in enumerate(zip(application, flips), 1):
        start = int(frame["monotonic_ns"]) // 1000
        record = int(frame["record_sequence"]) + 1
        latch = row["vblank_us"]
        if row["serial"] != serial or not 0 <= row["slot"] < 4 or row["hidden"] not in (0, 1):
            raise ValueError(f"Invalid supervised receipt {serial}")
        if not (start <= row["queued_us"] <= start + int(frame["wall_us"]) + 1 and
                row["queued_us"] <= row["ready_us"] <= row["sent_us"] <= latch <= row["read_us"]):
            raise ValueError(f"Unmatched supervised clocks at receipt {serial}")
        if row["signal_us"] and not row["queued_us"] <= row["signal_us"] <= row["ready_us"]:
            raise ValueError(f"Invalid fence clock at receipt {serial}")
        if previous:
            ticks = (row["sequence"] - previous["sequence"]) % (1 << 32)
            gap = latch - previous["vblank_us"]
            if not ticks or gap <= 0 or abs(gap - ticks * period) > period * 0.5 or previous["slot"] == row["slot"]:
                raise ValueError(f"Invalid supervised flip sequence or slot at receipt {serial}")
            if row["hidden"] and not previous["hidden"]:
                withdrawals += 1
            if not row["hidden"] and not previous["hidden"]:
                gaps.append(gap)
                misses += ticks - 1
        previous = row
        # A missing traversal can only produce an empty, hidden evidence record.
        if not row["record"] and row["hidden"] and not any(
                row[key] for key in ("sample_us", "pose", "views", "complete", "chart_pose")):
            changed.clear()
            continue
        ready = int(frame["synthetic_paging_ready"]) | (int(frame["plan_paging_ready"]) << 1)
        if view_mask is None:
            view_mask = row["views"] & 3
        if (row["record"] != record or row["sample_us"] != start or not row["pose"] or
                (row["views"] & 3) != view_mask or bool(view_mask & 2) != bool(int(frame["plan_drawn"])) or
                row["views"] not in (1, 3, 5, 7) or bool(row["views"] & 2) != bool(row["chart_pose"]) or
                row["complete"] != ready):
            raise ValueError(f"Content evidence differs from recorded frame at receipt {serial}")
        if row["hidden"]:
            changed.clear()
            continue
        for key in ("pose", "chart_pose"):
            if not row[key]:
                continue
            if row["views"] & 4 or key not in changed or row[key] != changed[key][0]:
                changed[key] = row[key], latch
            elif latch - changed[key][1] >= 100_000:
                raise ValueError(f"Unchanged moving {key} at receipt {serial}")
        if latch - start >= 100_000 or (last_visible and record <= last_visible):
            raise ValueError(f"Expired or repeated visible record at receipt {serial}")
        last_visible = record
        ages.append(latch - start)
        settled += ready == (row["views"] & 3)
        holds += bool(row["views"] & 4)
    if not gaps:
        raise ValueError("No consecutive visible receipts")
    return {
        "receipts": len(flips), "visible": len(ages), "hidden": len(flips) - len(ages),
        "withdrawals": withdrawals, "intentional_holds_visible": holds, "paging_settled_visible": settled,
        "missed_visible_refreshes": misses, "max_consecutive_visible_gap_us": max(gaps),
        "sample_to_flip_p50_us": percentile(ages, 0.50), "sample_to_flip_p99_us": percentile(ages, 0.99),
        "sample_to_flip_max_us": max(ages),
    }


def analyze(application, flips, refresh_hz, by_site=False, direct_buffers=None, orbit_seconds=None):
    """Join FIFO events to frame starts and report active motion, excluding stationary setup."""
    if not math.isfinite(refresh_hz) or refresh_hz <= 0:
        raise ValueError("A positive finite display rate is required")
    if len(flips) < 2 or len(application) != len(flips) + 1:
        raise ValueError("Expected one initial modeset followed by one completed flip per application frame")
    period = 1_000_000 / refresh_hz
    intervals_by_site = defaultdict(list)
    paired = []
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
        if row["signal_us"] and not queued <= row["signal_us"] <= row["ready_us"]:
            raise ValueError(f"Invalid fence clock at flip {index + 1}")
        if not index:
            continue
        previous = flips[index - 1]
        intervals = (row["sequence"] - previous["sequence"]) % (1 << 32)
        gap = visible - previous["vblank_us"]
        if not intervals or gap <= 0 or abs(gap - intervals * period) > period * 0.5:
            raise ValueError(f"Invalid vblank sequence or refresh rate at flip {index + 1}")
        if previous["slot"] == row["slot"]:
            raise ValueError(f"Front buffer reused at flip {index + 1}")
        entry = (frame, previous, row, intervals, gap)
        paired.append(entry)
        if by_site:
            intervals_by_site[frame["site"]].append(entry)
    result = summarize(paired, period)
    if not result["motion_flips"]:
        raise ValueError("No motion intervals in the trace")
    if orbit_seconds is not None:
        result["orbit"] = orbit_motion(application, orbit_seconds)
    if direct_buffers is not None:
        result["direct_reuse"] = check_direct_reuse(application, flips, direct_buffers)
    if by_site:
        result["sites"] = {name: summarize(group, period) for name, group in intervals_by_site.items()}
    return result


def summarize(paired, period):
    """Count motion intervals by their ending frame, preserving the physical predecessor across site changes."""
    totals = Counter()
    late = Counter()
    gaps, to_display, copy_time, render, submit, record = [], [], [], [], [], []
    loop_fields = ("loop_transition_us", "loop_camera_us")
    # These are whole-tile indicators. The chart and terrain can finish paging despite source gaps.
    tile_fields = ("synthetic_paging_ready", "plan_paging_ready", "synthetic_inherited",
                   "synthetic_no_elevation", "synthetic_nodata")
    maxima = {}
    for frame, previous, row, intervals, gap in paired:
        if frame["phase"] == "settle":
            totals["settle_misses"] += intervals - 1
            continue
        totals["misses"] += intervals - 1
        gaps.append(gap)
        to_display.append(row["vblank_us"] - int(frame["monotonic_ns"]) // 1000)
        record.append(int(frame["record_us"]))
        for field in loop_fields:
            if field in frame:
                maxima[field] = max(maxima.get(field, 0), int(frame[field]))
        for field in tile_fields:
            totals[field] += int(frame[field]) > 0
        if previous.get("cpu_us") and row.get("cpu_us"):
            elapsed = row["read_us"] - previous["read_us"]
            used = row["cpu_us"] - previous["cpu_us"]
            if elapsed <= 0 or used < 0:
                raise ValueError("Nonmonotonic CPU or event sample")
            totals["elapsed"] += elapsed
            totals["used"] += used
            totals["cpu_samples"] += 1
        copy_time.append(row["prepared_us"] - row["ready_us"])
        signal = row["signal_us"]
        if signal:
            render.append(signal - row["queued_us"])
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
        return {"motion_flips": 0, "settle_misses": totals["settle_misses"]}
    return {
        "motion_flips": len(gaps),
        "motion_hz": round(len(gaps) * 1_000_000 / sum(gaps), 3),
        "missed_refreshes": totals["misses"],
        "missed_percent": round(100 * totals["misses"] / (len(gaps) + totals["misses"]), 4),
        "settle_misses": totals["settle_misses"],
        "process_cores": round(totals["used"] / totals["elapsed"], 4) if totals["cpu_samples"] == len(gaps) else None,
        **{f"{field}_flips": totals[field] for field in tile_fields},
        "loop_transition_max_us": maxima.get("loop_transition_us"),
        "loop_camera_max_us": maxima.get("loop_camera_us"),
        "record_p99_us": percentile(record, 0.99),
        "gap_p99_us": percentile(gaps, 0.99),
        "gap_max_us": max(gaps),
        "frame_start_to_vblank_p50_us": percentile(to_display, 0.5),
        "frame_start_to_vblank_p99_us": percentile(to_display, 0.99),
        "frame_start_to_vblank_max_us": max(to_display),
        "frame_start_to_vblank_over_60ms": sum(t > 60_000 for t in to_display),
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
    parser.add_argument("--supervised", action="store_true", help="Validate the scene supervisor's paired evidence trace")
    parser.add_argument("--terrain-audit", action="store_true", help="Require supervised terrain signatures by site")
    parser.add_argument("--by-site", action="store_true", help="Also report each route separately")
    parser.add_argument("--direct-buffers", type=int, choices=(3, 4),
                        help="Check direct DMA-BUF reuse with this many images. Omit for the copy control.")
    parser.add_argument("--orbit-seconds", type=float, help="Period of one full turn for a single unclipped orbit")
    args = parser.parse_args()
    try:
        with args.application.open(newline="") as stream:
            frames = list(csv.DictReader(stream))
        with args.flips.open(newline="") as stream:
            flips = [{k: int(v) for k, v in row.items()} for row in csv.DictReader(stream)]
        if args.terrain_audit and not args.supervised:
            parser.error("--terrain-audit requires --supervised")
        if args.supervised:
            if args.by_site or args.direct_buffers or args.orbit_seconds is not None:
                parser.error("--supervised uses the whole four-slot session without standalone analysis options")
            result = supervised_summary(frames, flips, args.refresh_hz)
            if args.terrain_audit:
                result["terrain_audit"] = terrain_audit(frames, flips)
        else:
            result = analyze(frames, flips, args.refresh_hz, args.by_site, args.direct_buffers, args.orbit_seconds)
        print(json.dumps(result, indent=2))
    except (OSError, KeyError, TypeError, ValueError, csv.Error) as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
