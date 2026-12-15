#!/usr/bin/env python3
"""Measure display cadence and locate late stages in a bounded KMS benchmark recording."""

import argparse
import csv
import json
import math
import re
from bisect import bisect_right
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
                                inherited_px=0, unknown_px=0, max_unknown_px=0, worst_record=None, bounds=None,
                                by_footprint={}))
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
        drawn = int(frame["synthetic_drawn"])
        covered = int(frame["synthetic_native_covered"])
        if not 0 <= covered <= drawn or not drawn:
            raise ValueError(f"Missing terrain draw evidence at receipt {row['serial']}")
        # A patch can cross a package boundary well outside the surviving fragments. Compare the same receipt.
        phase = "settling" if row["views"] & 4 else "moving"
        category = phase + ("_complete" if drawn == covered else "_partial")
        group = site["by_footprint"].setdefault(category, dict(samples=0, unknown_frames=0, inherited_frames=0,
                                                               direct_px=0, inherited_px=0, unknown_px=0))
        group["samples"] += 1
        group["unknown_frames"] += row["unknown_px"] > 0
        group["inherited_frames"] += row["inherited_px"] > 0
        site["audited"] += 1
        site["unknown_frames"] += row["unknown_px"] > 0
        site["inherited_frames"] += row["inherited_px"] > 0
        for key in ("direct_px", "inherited_px", "unknown_px"):
            site[key] += row[key]
            group[key] += row[key]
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


def supervised_summary(application, flips, refresh_hz, scene_buffers=4):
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
        sampled = (int(frame.get("sample_ns") or 0) or int(frame["monotonic_ns"])) // 1000
        record = int(frame["record_sequence"]) + 1
        latch = row["vblank_us"]
        if row["serial"] != serial or not 0 <= row["slot"] < scene_buffers or row["hidden"] not in (0, 1):
            raise ValueError(f"Invalid supervised receipt {serial}")
        if not (start <= sampled <= row["queued_us"] <= start + int(frame["wall_us"]) + 1 and
                row["queued_us"] <= row["ready_us"] <= row["sent_us"] <= latch <= row["read_us"]):
            raise ValueError(f"Unmatched supervised clocks at receipt {serial}")
        signal = row.get("signal_us", 0)
        if signal and not row["queued_us"] <= signal <= row["ready_us"]:
            raise ValueError(f"Invalid fence clock at receipt {serial}")
        if previous:
            ticks = (row["sequence"] - previous["sequence"]) % (1 << 32)
            gap = latch - previous["vblank_us"]
            if (not ticks or gap <= 0 or abs(gap - ticks * period) > period * 0.5 or previous["slot"] == row["slot"] or
                    previous["queued_us"] > row["queued_us"]):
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
        if (row["record"] != record or row["sample_us"] != sampled or not row["pose"] or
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
        if latch - sampled >= 100_000 or (last_visible and record <= last_visible):
            raise ValueError(f"Expired or repeated visible record at receipt {serial}")
        last_visible = record
        ages.append(latch - sampled)
        settled += ready == (row["views"] & 3)
        holds += bool(row["views"] & 4)
    if not gaps:
        raise ValueError("No consecutive visible receipts")
    return {
        "receipts": len(flips), "visible": len(ages), "hidden": len(flips) - len(ages),
        "withdrawals": withdrawals, "intentional_holds_visible": holds, "paging_settled_visible": settled,
        "missed_visible_refreshes": misses, "max_consecutive_visible_gap_us": max(gaps),
        "sample_to_flip_p50_us": percentile(ages, 0.50), "sample_to_flip_p95_us": percentile(ages, 0.95),
        "sample_to_flip_p99_us": percentile(ages, 0.99),
        "sample_to_flip_max_us": max(ages),
    }


def describe_timing(values):
    """Report observed nearest-rank percentiles, retaining the sample count for optional intervals."""
    ordered = sorted(values)
    if not ordered:
        return {"samples": 0, "p50_us": None, "p95_us": None, "p99_us": None, "max_us": None}
    size = len(ordered)
    return {"samples": size, "p50_us": ordered[math.ceil(0.50 * size) - 1],
            "p95_us": ordered[math.ceil(0.95 * size) - 1],
            "p99_us": ordered[math.ceil(0.99 * size) - 1], "max_us": ordered[-1]}


def describe_timing_group(rows):
    """Summarize visible stages, cadence and sample age by observed FIFO depth for one phase."""
    stages, ages, overdue = defaultdict(list), defaultdict(list), Counter()
    gaps = []
    misses = 0
    for intervals, depth, gap, missing, late_stage in rows:
        for key, value in intervals.items():
            stages[key].append(value)
        ages[depth].append(intervals["sample_to_vblank"])
        if gap is not None:
            gaps.append(gap)
        misses += missing
        if late_stage:
            overdue[late_stage] += 1
    stages.setdefault("queued_to_signal", [])
    stages.setdefault("signal_to_ready", [])
    return {
        "visible_frames": len(rows),
        "stages": {key: describe_timing(samples) for key, samples in stages.items()},
        "sample_to_vblank_by_fifo_depth_at_queue": {
            depth: describe_timing(values) for depth, values in sorted(ages.items())
        },
        "consecutive_visible_gap": describe_timing(gaps),
        "missed_visible_refreshes": misses,
        "late_visible_frames_by_first_overdue_stage": dict(overdue),
    }


def supervised_timing(application, flips, period, by_site):
    """Summarize validated receipts without treating a hidden flip as visible content or inferring unobserved stages."""
    stamps = [row["vblank_us"] for row in flips]
    phases = {"moving": [], "settling": []}
    sites = {}
    boundaries = Counter()
    for index, (frame, row) in enumerate(zip(application, flips, strict=True)):
        if row["hidden"]:
            continue
        start = int(frame["monotonic_ns"]) // 1000
        sample, queued, ready, sent, latch = (row[key] for key in
                                              ("sample_us", "queued_us", "ready_us", "sent_us", "vblank_us"))
        durations = {
            "frame_start_to_sample": sample - start,
            "sample_to_queued": queued - sample,
            "queued_to_ready": ready - queued,
            "ready_to_sent": sent - ready,
            "sent_to_vblank": latch - sent,
            "vblank_to_receipt": row["read_us"] - latch,
            "sample_to_vblank": latch - sample,
        }
        signal = row.get("signal_us", 0)
        if signal:
            durations.update(queued_to_signal=signal - queued, signal_to_ready=ready - signal)
        for column, stage in (("loop_transition_us", "replay_transition"), ("loop_camera_us", "state_and_camera_update")):
            if frame.get(column) not in (None, ""):
                duration = int(frame[column])
                if not 0 <= duration <= int(frame["wall_us"]) + 1:
                    raise ValueError(f"Invalid {column} duration at receipt {row['serial']}")
                durations[stage] = duration
        acquired = int(frame.get("glide_acquire_us") or 0)
        if acquired:
            if not sample <= acquired <= queued:
                raise ValueError(f"Glide acquisition outside the sampled frame at receipt {row['serial']}")
            durations.update(sample_to_glide_acquisition=acquired - sample, glide_acquisition_to_queued=queued - acquired)
        # Quantization leaves ties ambiguous. Count the earlier latch as retired when both share one microsecond.
        depth = index + 1 - bisect_right(stamps, queued, hi=index)
        last_latched = bisect_right(stamps, sample, hi=index) - 1
        if last_latched >= 0:
            durations["last_observed_vblank_to_sample"] = sample - stamps[last_latched]
        phase = "settling" if row["views"] & 4 else "moving"
        site = frame["site"]
        gap, misses, late_stage = None, 0, None
        if index and not flips[index - 1]["hidden"]:
            prior = flips[index - 1]
            ticks = (row["sequence"] - prior["sequence"]) % (1 << 32)
            if frame["site"] == application[index - 1]["site"] and not ((row["views"] ^ prior["views"]) & 4):
                gap = latch - prior["vblank_us"]
                misses = ticks - 1
                if misses:
                    due = prior["vblank_us"] + period
                    late_stage = next((name for name, stamp in
                                       (("sample", sample), ("queued", queued), ("signal", signal),
                                        ("ready", ready), ("sent", sent)) if stamp > due), "vblank")
            else:
                boundaries["intervals"] += 1
                boundaries["missed_visible_refreshes"] += ticks - 1
        entry = (durations, depth, gap, misses, late_stage)
        phases[phase].append(entry)
        if by_site:
            sites.setdefault(site, {"moving": [], "settling": []})[phase].append(entry)
    explicit = sum(bool(int(frame.get("sample_ns") or 0)) for frame in application)
    sample_clock = "sample_ns" if explicit == len(application) else "monotonic_ns"
    if explicit and explicit != len(application):
        sample_clock = "sample_ns with monotonic_ns fallback"
    result = {
        "sample_clock": sample_clock,
        "explicit_state_samples": explicit,
        "fifo_depth_at_queue": "submissions awaiting vblank, including this submission and pending hidden receipts",
        "moving": describe_timing_group(phases["moving"]),
        "settling": describe_timing_group(phases["settling"]),
        "visible_phase_or_site_boundaries": {key: boundaries[key] for key in ("intervals", "missed_visible_refreshes")},
    }
    if by_site:
        result["sites"] = {site: {phase: describe_timing_group(rows) for phase, rows in groups.items()}
                           for site, groups in sites.items()}
    return result


def motion_continuity(application, flips, check_region):
    """Count gaps in visible motion without bridging holds, hidden frames or site changes."""
    sites = {}
    last_site, last_ready, last_preview = None, None, None
    missing = unpaged = 0
    for frame, flip in zip(application, flips, strict=True):
        site = frame["site"]
        if site != last_site or flip["hidden"] or flip["views"] & 4:
            last_ready = last_preview = None
            missing = unpaged = 0
        last_site = site
        if flip["views"] & 4:
            continue
        if site not in sites:
            sites[site] = {"hidden": 0, "visible": 0, "paged": 0, "max_paged_interval_us": None,
                           "max_unpaged_run": 0, "synthetic_unpaged": 0, "chart_unpaged": 0}
            if "synthetic_native_covered" in frame:
                sites[site].update(native_draws=0, native_covered_draws=0, paged_without_full_native=0,
                                   frames_with_load_failure=0, frames_with_inheritance=0)
            if check_region:
                sites[site].update(preview_missing=0, preview_runs=0, max_missing_run=0,
                                   max_preview_interval_us=None, preview_missing_with_relief=0)
        stats = sites[site]
        if flip["hidden"]:
            stats["hidden"] += 1
            continue
        stats["visible"] += 1
        stamp = flip["vblank_us"]
        pending = (flip["views"] & 3) & ~flip["complete"]
        if "native_draws" in stats:
            # A whole footprint can extend beyond the pack or lack native evidence even on a paged
            # frame. These counts describe draw records. Only the pixel audit tests surviving fragments.
            drawn = int(frame["synthetic_drawn"])
            covered = int(frame["synthetic_native_covered"])
            failed = int(frame["synthetic_failed"])
            inherited = int(frame["synthetic_inherited"])
            if drawn <= 0 or any(n < 0 or n > drawn for n in (covered, failed, inherited)):
                raise ValueError(f"Invalid moving terrain evidence at receipt {flip['serial']}")
            stats["native_draws"] += drawn
            stats["native_covered_draws"] += covered
            stats["paged_without_full_native"] += not pending and covered != drawn
            stats["frames_with_load_failure"] += failed > 0
            stats["frames_with_inheritance"] += inherited > 0
        if pending:
            # Consecutive counts include leading and trailing outages with no pair of bounding flips.
            unpaged += 1
            stats["max_unpaged_run"] = max(stats["max_unpaged_run"], unpaged)
            stats["synthetic_unpaged"] += bool(pending & 1)
            stats["chart_unpaged"] += bool(pending & 2)
        else:
            unpaged = 0
            stats["paged"] += 1
            if last_ready is not None:
                stats["max_paged_interval_us"] = max(stats["max_paged_interval_us"] or 0, stamp - last_ready)
            last_ready = stamp
        if check_region:
            # A valid empty region is evidence. It need not contain any marks.
            if int(frame["glide_state"]):
                if last_preview is not None:
                    stats["max_preview_interval_us"] = max(stats["max_preview_interval_us"] or 0, stamp - last_preview)
                last_preview, missing = stamp, 0
            else:
                stats["preview_runs"] += int(missing == 0)
                missing += 1
                stats["preview_missing"] += 1
                stats["preview_missing_with_relief"] += int(frame["glide_relief"]) == 1
                stats["max_missing_run"] = max(stats["max_missing_run"], missing)
    return sites


def startup_and_region(application, flips, log, check_region, activation_marker=None):
    """Match launcher and preview clocks to visible receipts. Report recorded geometry, not pixel visibility."""
    text = log.read_text(encoding="utf-8")
    starts = re.findall(r"^Panel launcher start_us=(\d+)$", text, re.M)
    if len(starts) > 1:
        raise ValueError("Multiple launches in one KMS log")
    start = int(starts[0]) if starts else None
    first_frame = int(application[0]["monotonic_ns"]) // 1000
    if start is not None and not 0 < start <= first_frame:
        raise ValueError("Launcher and first sample do not share an ordered clock")
    external = None
    if activation_marker:
        marker = activation_marker.read_text(encoding="ascii").strip()
        if not re.fullmatch(r"[0-9]+", marker) or not 0 < int(marker) <= (start or first_frame):
            raise ValueError("Activation marker must be an earlier positive monotonic timestamp in microseconds")
        external = int(marker)
    origin = external if external is not None else start
    chart_events = {}
    for line in text.splitlines():
        if not line.startswith("KMS startup_chart ") or line == "KMS startup_chart state=rejected":
            continue
        match = re.fullmatch(r"KMS startup_chart state=(visible|retired) vblank_us=(\d+) vsync=(\d+)", line)
        if not match:
            raise ValueError("Invalid startup chart event")
        state = match[1]
        stamp, sequence = int(match[2]), int(match[3])
        if state in chart_events or stamp < (start or origin or 1) or sequence >= (1 << 32):
            raise ValueError("Repeated or out-of-order startup chart event")
        chart_events[state] = stamp, sequence
    first = ready = complete_preview = None
    ages, marks = [], []
    motion = Counter()
    seen = set()
    prior_region = None
    for frame, flip in zip(application, flips):
        if flip["hidden"]:
            continue
        stamp = flip["vblank_us"]
        first = first or stamp
        complete = flip["complete"] == (flip["views"] & 3)
        if check_region:
            site = frame["site"]
            moving = not flip["views"] & 4
            if moving:
                seen.add(site)
            state, generation, capture, count, relief = (int(frame["glide_" + key]) for key in
                ("state", "generation", "capture_us", "marks", "relief"))
            if not state:
                if generation or capture or count:
                    raise ValueError("Glide marks or lineage without a current region")
                continue
            age = stamp - capture
            if not (state > 0 and generation > 0 and 0 <= age < 500_000 and 0 <= count <= 7213 and relief == 1):
                raise ValueError(f"Invalid region evidence at receipt {flip['serial']}")
            # A change in clipping can change mark count. The capture and DEM for a publication
            # must stay fixed, and a geometry rebuild must never roll back to an older solution.
            if prior_region is not None:
                old_state, old_capture, old_generation = prior_region
                if state < old_state or capture < old_capture or (
                        state == old_state and (capture, generation) != (old_capture, old_generation)):
                    raise ValueError(f"Regressed or inconsistent preview lineage at receipt {flip['serial']}")
            prior_region = state, capture, generation
            ages.append(age)
            marks.append(count)
            if moving and count:
                motion[site] += 1
        if complete and ready is None:
            ready = stamp
        if check_region and complete and (flip["views"] & 3) == 3 and complete_preview is None:
            complete_preview = stamp
    result = {"motion_continuity": motion_continuity(application, flips, check_region)}
    if start is not None:
        # These internal milestones include hidden buffers. They cannot establish pilot-visible readiness.
        for bit, view in ((1, "synthetic"), (2, "chart")):
            stamp = next((f["vblank_us"] for f in flips if f["complete"] & bit), None)
            result[f"launch_to_first_{view}_paged_buffer_us"] = None if stamp is None else stamp - start
        result["launch_to_first_visible_us"] = first - start
        result["launch_to_first_paged_us" if not check_region else "launch_to_first_paged_with_preview_us"] = (
            None if ready is None else ready - start)
    chart_visible = chart_events.get("visible", (None, None))[0]
    chart_retired = chart_events.get("retired", (None, None))[0]
    if chart_visible is not None and (chart_visible >= first or
                                      (chart_retired is not None and chart_retired <= chart_visible)):
        raise ValueError("Startup chart visible outside its permitted interval before the scene")
    if chart_retired is not None and not any(
            (row["vblank_us"], row["sequence"]) == chart_events["retired"] for row in flips):
        raise ValueError("No matching scene receipt for startup chart retirement")
    activation_source = "external_marker" if external is not None else "launcher_entry"
    result["startup"] = {
        "activation_source": None if origin is None else activation_source,
        "activation_us": origin,
        "launcher_entry_us": start,
        "chart_visible_vblank_us": chart_visible,
        "chart_retired_vblank_us": chart_retired,
        "first_scene_visible_vblank_us": first,
        "first_paged_composite_with_preview_vblank_us": complete_preview,
        **{f"activation_to_{key}_us": None if stamp is None or origin is None else stamp - origin
           for key, stamp in (("launcher_entry", start), ("chart_visible", chart_visible), ("first_scene_visible", first),
                              ("first_paged_composite_with_preview", complete_preview))},
    }
    if check_region:
        if not motion or set(motion) != seen:
            raise ValueError("No visible moving records with settled glide marks at one or more sites")
        result["region"] = {"visible_records": len(ages), "motion_with_marks": dict(motion),
                            "max_age_at_flip_us": max(ages), "peak_recorded_marks": max(marks)}
    return result


def glide_handoff(application, flips, cache_path):
    """Join capture, worker and lease evidence to the already checked, ordered supervisor receipts."""
    glide = json.loads(cache_path.read_text(encoding="utf-8"))["glide"]
    rows = glide["request_trace"]
    if not rows or glide["trace_drops"] or len(rows) != glide["offered"] - glide["busy"] - glide["missing_snapshot"]:
        raise ValueError("Incomplete glide request trace")
    requests = {}
    for row in rows:
        state = row["state"]
        if (state <= 0 or state in requests or not row["snapshot"] or not row["generation"] or
                not 0 < row["capture_us"] <= row["start_us"] <= row["return_us"]):
            raise ValueError(f"Invalid glide worker trace for state {state}")
        if row["check_us"] and (not row["handoff"] or row["check_us"] < row["capture_us"]):
            raise ValueError(f"Invalid chart completion for state {state}")
        if row["prior"]:
            old = requests.get(state - 1)
            if (not old or old["state"] != row["prior"] or old["snapshot"] != row["snapshot"] or
                    old["generation"] != row["generation"] or
                    not 0 <= row["capture_us"] - old["capture_us"] <= 283_000):
                raise ValueError(f"Discontinuous glide handoff for state {state}")
            cutoff = old["capture_us"] + 500_000
            if not row["same_pose"]:
                cutoff = min(cutoff, row["capture_us"] + 33_000)
            if row["prior_until_us"] != cutoff:
                raise ValueError(f"Invalid handoff cutoff for state {state}")
        requests[state] = row

    decisions = {"moving": Counter(), "settling": Counter()}
    changed, swaps, after_check, prior_age, worker_after_read = 0, 0, 0, [], []
    gaps = {"moving": Counter(), "settling": Counter()}
    for frame, flip in zip(application, flips):
        if flip["hidden"]:
            continue
        decision = frame["glide_decision"]
        requested, shown, published, acquired = (int(frame["glide_" + key]) for key in
                                                 ("requested", "state", "published", "acquire_us"))
        phase = "settling" if flip["views"] & 4 else "moving"
        decisions[phase][decision] += 1
        if bool(shown) != (decision in ("accepted", "prior", "empty")):
            raise ValueError(f"Inconsistent admission at receipt {flip['serial']}")
        if not requested:
            gaps[phase][decision] += 1
            if shown or acquired or published:
                raise ValueError(f"Lease without request at receipt {flip['serial']}")
            continue
        request = requests[requested]
        if not request["capture_us"] <= acquired <= flip["queued_us"]:
            raise ValueError(f"Unmatched acquisition at receipt {flip['serial']}")
        if not shown:
            reason = decision
            if decision == "mismatch" and published and request["return_us"] > acquired:
                worker_after_read.append(request["return_us"] - acquired)
                reason = "changed_snapshot" if requests[published]["snapshot"] != request["snapshot"] else "pending"
            gaps[phase][reason] += 1
            continue
        source = requests[shown]
        first = int(frame["glide_first_published"])
        if first != published:
            if not first or first != request["prior"] or published != requested:
                raise ValueError(f"Unexpected publication transition at receipt {flip['serial']}")
            swaps += 1
        if (not source["complete"] or source["start_us"] > acquired or shown != published or
                source["capture_us"] != int(frame["glide_capture_us"]) or
                source["generation"] != int(frame["glide_generation"])):
            raise ValueError(f"Unmatched glide result at receipt {flip['serial']}")
        if shown != requested:
            # Timestamps are truncated independently. Equality to the cutoff can differ by less than one microsecond.
            if (shown != request["prior"] or shown != int(frame["glide_prior"]) or
                    acquired > request["prior_until_us"] or acquired > request["return_us"]):
                raise ValueError(f"Invalid predecessor at receipt {flip['serial']}")
            if not request["same_pose"]:
                changed += 1
                after_check += 0 < request["check_us"] < acquired
                prior_age.append(acquired - request["capture_us"])
    return {"requests": len(rows), "decisions": decisions, "absent": gaps, "changed_pose_predecessors": changed,
            "publication_swaps": swaps, "changed_pose_after_chart_check": after_check,
            "max_changed_pose_handoff_us": max(prior_age, default=None),
            "max_capture_to_return_us": max(row["return_us"] - row["capture_us"] for row in rows),
            "mismatch_before_worker_return": len(worker_after_read),
            "max_worker_return_after_mismatch_us": max(worker_after_read, default=None)}


def read_supervisor_log(path):
    """Recover the physical mode, plane assignment and kernel flip observations from one supervisor."""
    mode = None
    planes, observations = [], []
    for line in path.read_text(encoding="utf-8").splitlines():
        if line.startswith("Display supervisor "):
            match = re.fullmatch(r"Display supervisor (\d+)x(\d+), period_us=(\d+), planes=(\d+)(?: .*)?", line)
            if not match or mode is not None:
                raise ValueError("Invalid or repeated supervisor display mode")
            mode = tuple(map(int, match.groups()))
        elif line.startswith("KMS plane="):
            match = re.fullmatch(r"KMS plane=(\d+) z=(\d+) rect=(\d+),(\d+) (\d+)x(\d+)", line)
            if not match:
                raise ValueError("Invalid KMS plane assignment")
            planes.append(tuple(map(int, match.groups())))
        elif line.startswith("KMS state "):
            fields = {key: int(value) for key, value in (part.split("=", 1) for part in line.split()[2:])}
            observations.append(fields)
    if mode is None:
        raise ValueError("Missing hardware display mode")
    width, height, period, count = mode
    scene = (0, 0, width, height)
    expected = [scene, (0, 0, 1200, 144), (122, 172, 956, 98)]
    if count == 4:
        expected.insert(1, scene)
    if (width, height) != (1200, 1920) or not period or len(planes) != count or len({p[0] for p in planes}) != count \
            or [p[2:] for p in planes] != expected or any(a[1] >= b[1] for a, b in zip(planes, planes[1:])):
        raise ValueError("Unexpected supervised HDMI mode or physical plane layout")
    return period, planes, observations


def verify_supervisor(application, flips, period, planes, observations):
    """Corroborate scene receipts and prove live overlay planes on sampled moving hardware flips."""
    by_latch = {row["vblank_us"]: (frame, row) for frame, row in zip(application, flips, strict=True)}
    first, last = flips[0]["vblank_us"], flips[-1]["vblank_us"]
    all_visible = (1 << len(planes)) - 1
    overlay_counters = ("instrument_flips", "alert_flips") + (("gui",) if len(planes) == 4 else ())
    previous = None
    joint = []
    motion = Counter()
    expected = {frame["replay"] for frame in application if frame["phase"] != "settle"}
    for frame, row in by_latch.values():
        if frame["phase"] != "settle" and not row["hidden"]:
            motion[frame["replay"]] += 1
    if motion.keys() != expected:
        raise ValueError("At least one replay has no physically latched moving scene frames")

    for state in observations:
        stamp = state["time_us"]
        if not first <= stamp <= last:
            continue
        sequence = state["vsync"]
        if previous:
            ticks = (sequence - previous["vsync"]) % (1 << 32)
            delta = stamp - previous["time_us"]
            if not ticks or delta <= 0 or abs(delta - ticks * period) > period * 0.5:
                raise ValueError("Inconsistent supervisor hardware flip observations")
        previous = state
        if stamp not in by_latch:
            continue
        frame, row = by_latch[stamp]
        if row["sequence"] != sequence:
            raise ValueError("Supervisor and scene disagree on the kernel vblank sequence")
        if row["hidden"]:
            continue
        if (state["scene"], state["record"], state["sample_us"]) != (row["serial"], row["record"], row["sample_us"]):
            raise ValueError("Supervisor and scene disagree on the latched scene record")
        if frame["phase"] != "settle" and state["visible"] == all_visible:
            if any(state[key] <= 0 for key in overlay_counters):
                raise ValueError("Visible overlay planes have no confirmed producer flips")
            joint.append(state)
    if not joint:
        raise ValueError("No sampled moving scene flip corroborated by the supervisor with every overlay available")
    return {
        "mode": "1200x1920", "period_us": period, "refresh_hz": 1_000_000 / period,
        "planes": [{"id": p[0], "z": p[1], "rect": list(p[2:])} for p in planes],
        "visible_motion_by_replay": dict(motion), "sampled_joint_motion_flips": len(joint),
        "last_joint_motion_flip": joint[-1],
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
    parser.add_argument("application", type=Path, help="CSV produced by rocky_benchmark --output")
    parser.add_argument("flips", type=Path, help="ROCKY_KMS_CSV file from the same run")
    parser.add_argument("--refresh-hz", type=float, help="Default 60.07 Hz or the measured-by-mode period from --kms-log")
    parser.add_argument("--supervised", action="store_true", help="Validate the scene supervisor's paired evidence trace")
    parser.add_argument("--kms-log", type=Path, help="Also corroborate scene and overlay scanout with the supervisor log")
    parser.add_argument("--scene-buffers", type=int, choices=(3, 4), help="Imported images for this supervised replay")
    parser.add_argument("--activation-marker", type=Path,
                        help="External launcher timestamp in microseconds on the KMS monotonic clock")
    parser.add_argument("--terrain-audit", action="store_true", help="Require supervised terrain signatures by site")
    parser.add_argument("--verify-region", action="store_true", help="Check terrain-preview geometry and age at latch")
    parser.add_argument("--glide-trace", type=Path, help="Check bounded request lineage in the matching cache.json")
    parser.add_argument("--by-site", action="store_true", help="Also report each route separately")
    parser.add_argument("--direct-buffers", type=int, choices=(3, 4),
                        help="Check direct DMA-BUF reuse with this many images. Omit for the copy control.")
    parser.add_argument("--orbit-seconds", type=float, help="Period of one full turn for a single unclipped orbit")
    args = parser.parse_args()
    if args.glide_trace and not args.verify_region:
        parser.error("--glide-trace requires --verify-region")
    if args.verify_region and not (args.supervised and args.kms_log):
        parser.error("--verify-region requires --supervised and --kms-log")
    if args.activation_marker and not (args.supervised and args.kms_log):
        parser.error("--activation-marker requires --supervised and --kms-log")
    try:
        with args.application.open(newline="", encoding="utf-8") as stream:
            frames = list(csv.DictReader(stream, strict=True))
        with args.flips.open(newline="", encoding="utf-8") as stream:
            flips = [{k: int(v) for k, v in row.items()
                      if not (args.supervised and k == "signal_us" and v == "")}
                     for row in csv.DictReader(stream, strict=True)]
        if (args.terrain_audit or args.kms_log or args.scene_buffers) and not args.supervised:
            parser.error("--terrain-audit, --scene-buffers and --kms-log require --supervised")
        if args.kms_log and args.refresh_hz is not None:
            parser.error("--kms-log uses the actual output mode period")
        refresh_hz = args.refresh_hz if args.refresh_hz is not None else 60.07
        if args.supervised:
            if args.direct_buffers or args.orbit_seconds is not None:
                parser.error("--supervised uses the whole session without standalone analysis options")
            if args.kms_log:
                period, planes, observations = read_supervisor_log(args.kms_log)
                refresh_hz = 1_000_000 / period
            result = supervised_summary(frames, flips, refresh_hz, args.scene_buffers or 4)
            if args.scene_buffers:
                result["receipts_per_slot"] = [sum(row["slot"] == slot for row in flips)
                                               for slot in range(args.scene_buffers)]
            result["timing"] = supervised_timing(frames, flips, 1_000_000 / refresh_hz, args.by_site)
            if args.kms_log:
                result.update(startup_and_region(frames, flips, args.kms_log, args.verify_region, args.activation_marker))
            if args.kms_log:
                result["hardware"] = verify_supervisor(frames, flips, period, planes, observations)
            if args.glide_trace:
                result["glide_handoff"] = glide_handoff(frames, flips, args.glide_trace)
            if args.terrain_audit:
                result["terrain_audit"] = terrain_audit(frames, flips)
        else:
            result = analyze(frames, flips, refresh_hz, args.by_site, args.direct_buffers, args.orbit_seconds)
        print(json.dumps(result, indent=2))
    except (OSError, KeyError, TypeError, ValueError, csv.Error) as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
