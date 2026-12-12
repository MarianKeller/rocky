#!/usr/bin/env python3
"""Evaluate the 30 Hz complete-composite gate from independent scanout observations."""

import argparse
import csv
import json
from pathlib import Path
import sys


def inventory(items):
    """Checks the identity list before converting it to a comparison set."""
    if not isinstance(items, list) or not all(isinstance(item, str) and item for item in items):
        raise ValueError("Content identities must be nonempty strings")
    values = set(items)
    if len(values) != len(items):
        raise ValueError("Duplicate content identity")
    return values


def evaluate(capture, frames):
    """Uses the requested motion bounds and complete displayed frames on a common monotonic clock."""
    start = capture["motion_start_ns"]
    end = capture["motion_end_ns"]
    error = capture["timestamp_uncertainty_ns"]
    if any(type(value) is not int for value in (start, end, error)) or not 0 <= start < end or error < 0:
        raise ValueError("Invalid motion observation window or timestamp uncertainty")
    expected = {pose: inventory(items) for pose, items in capture["required_by_pose"].items()}
    if not expected or any(not pose or not items for pose, items in expected.items()):
        raise ValueError("Every expected pose needs an independently prepared content inventory")
    result = {"status": "inconclusive", "reason": "Independent capture has missing observations",
              "unique_complete": 0, "observed_incomplete": 0, "intervals_over_limit": 0, "worst_interval_ns": None}
    if capture.get("dropped_observations") != 0 or capture.get("validated_scanout_clock") is not True:
        return result

    intervals = []
    seen_poses = set()
    first_timestamp = None
    previous_timestamp = -1
    previous_sequence = None
    last_id = None
    prior_content = None
    last_complete = start
    for row in frames:
        timestamp = int(row["visible_ns"])
        sequence = int(row["observation"])
        if timestamp <= previous_timestamp or previous_sequence is not None and sequence != previous_sequence + 1:
            return result
        if first_timestamp is None:
            first_timestamp = timestamp
        previous_timestamp = timestamp
        previous_sequence = sequence
        if not start <= timestamp <= end:
            continue
        frame_id = int(row["frame"])
        pose = row["pose"]
        if frame_id < 0 or pose not in expected:
            return dict(result, reason="Unmatched frame or pose")
        observed = inventory(json.loads(row["visible_content"]))
        state = (pose, observed)
        if last_id is not None and frame_id < last_id:
            return dict(result, reason="Out-of-order frame evidence")
        if frame_id == last_id:
            if state != prior_content:
                return dict(result, reason="One frame ID refers to different display content")
            continue
        last_id, prior_content = frame_id, state
        seen_poses.add(pose)
        if expected[pose] <= observed:
            result["unique_complete"] += 1
            intervals.append(timestamp - last_complete)
            last_complete = timestamp
        else:
            result["observed_incomplete"] += 1

    if first_timestamp is None or first_timestamp > start or previous_timestamp < end:
        return dict(result, reason="Capture does not bracket the motion interval")
    if not result["unique_complete"] or seen_poses != expected.keys():
        return dict(result, reason="Missing a complete frame or an expected motion pose")
    intervals.append(end - last_complete)
    # Apply uncertainty to both ends. Integer arithmetic avoids rounding 59.94 Hz into a pass.
    bounds = [interval + 2 * error for interval in intervals]
    result["worst_interval_ns"] = max(bounds)
    result["intervals_over_limit"] = sum(interval * 30 > 1_000_000_000 for interval in bounds)
    passed = result["intervals_over_limit"] == result["observed_incomplete"] == 0
    result.update(status="pass" if passed else "fail", reason=None if passed else "Incomplete or late composite")
    return result


def main():
    """Reads one capture manifest and observation CSV, then returns a machine-readable verdict."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("manifest", type=Path)
    parser.add_argument("observations", type=Path)
    args = parser.parse_args()
    capture = json.loads(args.manifest.read_text(encoding="utf-8"))
    with args.observations.open(encoding="utf-8", newline="") as stream:
        result = evaluate(capture, csv.DictReader(stream))
    print(json.dumps(result, indent=2))
    return {"pass": 0, "fail": 1, "inconclusive": 2}[result["status"]]


if __name__ == "__main__":
    sys.exit(main())
