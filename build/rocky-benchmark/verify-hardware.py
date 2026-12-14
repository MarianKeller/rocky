#!/usr/bin/env python3
"""Verify that a complete Radxa map replay meets the local CI timing and process RSS budgets."""

import argparse
import csv
import json
from pathlib import Path

from run import summarize


PHASES = ("settle", "pan", "zoom", "return")


def verify_frames(args):
    """Checks the requested route, framebuffer and terrain evidence before interpreting timings."""
    expected_frames = args.replays * len(PHASES) * args.frames_per_leg
    expected_replays = set(range(args.replays))
    replays_with_terrain = set()
    peak_tiles = 0
    motion_ready = 0
    previous_start = -1
    previous_return = -1
    previous_sequence = -1
    count = 0
    with (args.report / "frames.csv").open(newline="", encoding="utf-8") as stream:
        for index, row in enumerate(csv.DictReader(stream, strict=True)):
            count += 1
            if None in row or None in row.values():
                raise ValueError(f"Incomplete or malformed CSV row at frame {count}")
            replay, leg_frame = divmod(index, len(PHASES) * args.frames_per_leg)
            leg, frame = divmod(leg_frame, args.frames_per_leg)
            phase = PHASES[leg]
            if count > expected_frames or row["site"] != args.site or row["phase"] != phase \
                    or int(row["replay"]) != replay or int(row["frame"]) != frame:
                raise ValueError(f"Unexpected replay or camera leg at frame {count}")
            if (int(row["width"]), int(row["height"])) != (args.width, args.height):
                raise ValueError(f"Unexpected framebuffer dimensions at frame {count}")
            start = int(row["monotonic_ns"])
            wall_us = int(row["wall_us"])
            returned = start + wall_us * 1000
            sequence = int(row["record_sequence"])
            if wall_us <= 0 or start <= previous_start or returned <= previous_return or sequence <= previous_sequence:
                raise ValueError(f"Missing or non-monotonic render timings at frame {count}")
            previous_start, previous_return, previous_sequence = start, returned, sequence
            tiles = int(row["resident_tiles"])
            ready = int(row["synthetic_paging_ready"])
            if tiles < 0 or ready not in (0, 1):
                raise ValueError(f"Invalid paging telemetry at frame {count}")
            peak_tiles = max(peak_tiles, tiles)
            if phase != "settle":
                motion_ready += ready
            if phase != "settle" and int(row["synthetic_drawn"]) > (
                int(row["synthetic_no_elevation"]) + int(row["synthetic_nodata"])
            ):
                replays_with_terrain.add(replay)
    if count != expected_frames:
        raise ValueError(f"Expected {expected_frames} frames, found {count}")
    if replays_with_terrain != expected_replays:
        missing = sorted(expected_replays - replays_with_terrain)
        raise ValueError(f"No rendered terrain tiles with elevation during motion in replays {missing}")
    return peak_tiles, motion_ready


def verify_budgets(args):
    """Applies the CI limits to moving application frames and the benchmark process high-water mark."""
    peak_tiles, motion_ready = verify_frames(args)
    rss_kib = int((args.report / "peak-rss-kib.txt").read_text(encoding="ascii"))
    if rss_kib <= 0:
        raise ValueError("Missing or invalid benchmark peak RSS")

    summary = summarize(args.report, refresh=60)
    motion = summary["motion_by_site"][args.site]
    wall_ms = motion["timings_us"]["max"] / 1000
    return_ms = motion["return_interval_us"]["max"] / 1000
    rss_mib = rss_kib / 1024
    summary["local_ci"] = {
        "max_motion_frame_wall_ms": wall_ms,
        "max_motion_frame_return_interval_ms": return_ms,
        "max_motion_frame_budget_ms": args.max_frame_ms,
        "peak_resident_tiles": peak_tiles,
        "moving_frames_paging_ready": motion_ready,
        "moving_frames_awaiting_paging": motion["frames"] - motion_ready,
        "peak_process_rss_mib": rss_mib,
        "peak_process_rss_budget_mib": args.max_rss_mib,
        "timing_passed": max(wall_ms, return_ms) <= args.max_frame_ms,
        "memory_passed": rss_kib <= args.max_rss_mib * 1024,
    }
    (args.report / "summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    print(f"Worst moving frame {wall_ms:.3f} ms, longest moving return interval {return_ms:.3f} ms "
          f"(budget {args.max_frame_ms} ms)")
    print(f"Peak resident tiles {peak_tiles}, paging ready on {motion_ready}/{motion['frames']} moving frames")
    print(f"Peak benchmark process RSS {rss_mib:.1f} MiB ({rss_kib} KiB, budget {args.max_rss_mib} MiB)")
    return summary["local_ci"]["timing_passed"] and summary["local_ci"]["memory_passed"]


def main():
    """Receives the recorded workload configuration and returns a failing CI status for incomplete or over-budget runs."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("report", type=Path)
    parser.add_argument("site")
    parser.add_argument("width", type=int)
    parser.add_argument("height", type=int)
    parser.add_argument("frames_per_leg", type=int)
    parser.add_argument("replays", type=int)
    parser.add_argument("max_frame_ms", type=int)
    parser.add_argument("max_rss_mib", type=int)
    args = parser.parse_args()
    if not 1 <= args.max_rss_mib <= 3584:
        parser.error("The standalone RSS limit must be within 1 to 3584 MiB")
    try:
        return 0 if verify_budgets(args) else 1
    except (OSError, ValueError, TypeError, KeyError, IndexError, csv.Error) as error:
        parser.exit(1, f"Error: invalid Radxa benchmark evidence: {error}\n")


if __name__ == "__main__":
    raise SystemExit(main())
