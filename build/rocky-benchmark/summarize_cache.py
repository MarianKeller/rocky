#!/usr/bin/env python3
"""Validate full cache-tour captures and write timing, paging and cache telemetry as JSON."""

import argparse
import csv
import itertools
import json
import math
from pathlib import Path
import re
import sys


PHASES = ("settle", "leg-1", "leg-2", "leg-3")
VIEWS = {"terrain": "synthetic", "plan": "plan"}
TIMING_THRESHOLD_US = 60_000
COUNTS = {
    "waiting_for_children": "waiting_children", "waiting_for_data": "waiting_data",
    "inherited_elevation": "inherited", "no_elevation": "no_elevation",
    "elevation_with_nodata": "nodata", "failed_loads": "failed", "filled_elevation": "filled",
    "resampled_elevation": "resampled", "requested_elevation": "requested",
    "with_full_native_coverage": "native_covered",
}
CARTOGRAPHY_LOG = re.compile(
    r"^Cartography cache (\d+)/(\d+) bytes, (\d+) tiles, (\d+) hits, (\d+) prefetched, (\d+) used$", re.M)
CARTOGRAPHY_FIELDS = ("charged_bytes", "budget_bytes", "tiles", "foreground_hits", "prefetched", "promotions")


def require(condition, message):
    """Stops before emitting a summary when the evidence is inconsistent."""
    if not condition:
        raise ValueError(message)


def fraction(numerator, denominator):
    """Leaves unused counters unmeasured instead of assigning them a zero rate."""
    return numerator / denominator if denominator else None


def read_log(directory, tracks):
    """Checks lap-completion order and reads independent cartography checkpoint counters."""
    log = (directory / "replay.log").read_text(encoding="utf-8")
    runs = re.findall(r"^Continuous valley flythrough, (\d+(?:\.\d+)?) seconds per replay, (\d+) tracks$", log, re.M)
    require(len(runs) == 1 and int(runs[0][1]) == len(tracks) and float(runs[0][0]) > 0,
            "replay.log does not describe one complete run of the selected workload")
    checkpoints = list(CARTOGRAPHY_LOG.finditer(log))
    laps = list(re.finditer(r"^(.+) completed lap (\d+)$", log, re.M))
    require([lap.groups() for lap in laps] == [
        (track["label"], str(i)) for i, track in enumerate(tracks, 1)
    ], "replay.log has missing, extra or out-of-order completed laps")
    require(len(checkpoints) == len(laps), "replay.log has missing or extra cartography checkpoints")
    snapshots = []
    for i, (lap, checkpoint) in enumerate(zip(laps, checkpoints)):
        require(lap.end() < checkpoint.start() and (i == len(laps) - 1 or checkpoint.end() < laps[i + 1].start()),
                "replay.log cartography checkpoint does not follow its lap")
        sample = dict(zip(CARTOGRAPHY_FIELDS, map(int, checkpoint.groups())))
        require(sample["charged_bytes"] <= sample["budget_bytes"] and (
            not snapshots or all(sample[key] >= snapshots[-1][key] for key in ("foreground_hits", "prefetched", "promotions"))
        ), "replay.log has inconsistent cartography counters")
        snapshots.append(sample)
    return float(runs[0][0]), snapshots


def read_frames(directory, tracks, duration):
    """Validates continuous capture numbering, ordered route coverage and readiness evidence."""
    fields = {"replay", "frame", "record_sequence", "monotonic_ns", "width", "height", "frame_us",
              "wall_us", "resident_tiles", "plan_resident_tiles", "dem_generation", "dem_resident_bytes"}
    for prefix in VIEWS.values():
        fields.update(f"{prefix}_{name}" for name in (*COUNTS.values(), "drawn", "paging_ready", "native_attributed"))
    groups = [[] for _ in tracks]
    previous = None
    with (directory / "frames.csv").open(newline="", encoding="utf-8") as stream:
        reader = csv.DictReader(stream, strict=True)
        header = reader.fieldnames or []
        require(len(set(header)) == len(header) and fields | {"site", "phase", "pose_fraction"} <= set(header),
                "frames.csv is missing required columns or contains duplicates")
        for raw in reader:
            where = f"frames.csv line {reader.line_num}"
            require(None not in raw and None not in raw.values(), f"{where}: incomplete or malformed row")
            row = {field: int(raw[field]) for field in fields}
            row.update(site=raw["site"], phase=raw["phase"], pose=float(raw["pose_fraction"]))
            require(all(row[field] >= 0 for field in fields), f"{where}: negative counter or timing")
            lap, frame = row["replay"], row["frame"]
            require(lap < len(tracks) and row["site"] == tracks[lap]["id"], f"{where}: lap and site disagree")
            require(frame == len(groups[lap]) and (lap == 0 if previous is None else lap - previous["replay"] in (0, 1)),
                    f"{where}: missing, duplicate or out-of-order frame or lap")
            if previous is not None:
                require(row["monotonic_ns"] > previous["monotonic_ns"] and
                        row["record_sequence"] == previous["record_sequence"] + 1 and
                        row["dem_generation"] >= previous["dem_generation"], f"{where}: nonconsecutive or stale capture")
            require(row["monotonic_ns"] > 0 and 0 < row["frame_us"] <= row["wall_us"] and
                    (row["width"], row["height"]) == (1200, 1920), f"{where}: invalid timing or framebuffer")
            require(row["phase"] in PHASES and 0 <= row["pose"] <= 1, f"{where}: invalid phase or route progress")
            phase = 0 if row["phase"] == "settle" else 1 + min(2, int(row["pose"] * 3))
            require(PHASES[phase] == row["phase"] and (phase != 0 or row["pose"] == 0) and
                    (not groups[lap] or row["pose"] >= groups[lap][-1]["pose"]), f"{where}: inconsistent route progress")
            for name, prefix in VIEWS.items():
                drawn = row[f"{prefix}_drawn"]
                wait = row[f"{prefix}_waiting_children"] or row[f"{prefix}_waiting_data"]
                require(all(row[f"{prefix}_{field}"] <= drawn for field in COUNTS.values()) and
                        row[f"{prefix}_native_attributed"] <= row[f"{prefix}_native_covered"] and
                        row[f"{prefix}_paging_ready"] == bool(drawn and not wait),
                        f"{where}: inconsistent {name} paging or coverage telemetry")
            groups[lap].append(row)
            previous = row
    for track, rows in zip(tracks, groups):
        require(tuple(phase for phase, _ in itertools.groupby(r["phase"] for r in rows)) == PHASES,
                f"frames.csv lacks complete phase order for {track['id']}")
        first_motion = next(row for row in rows if row["phase"] != "settle")
        end = rows[-1]
        # Completion is tested at the next iteration. Include one refresh or the last measured frame,
        # whichever is longer, with a small allowance for the replay clock filter.
        tail_slack = (max(end["wall_us"] / 1e6, 1 / 60) + 0.002) / duration
        require(first_motion["pose"] <= 0.02 and end["pose"] + tail_slack >= 1.0,
                f"frames.csv does not span the full motion lap for {track['id']}")
    return groups


def read_cache(directory, rows, cart_final):
    """Reconciles cumulative cache counters with the final frame and log checkpoint."""
    cache = json.loads((directory / "cache.json").read_text(encoding="utf-8"))
    require(cache["schema"] == "rocky-cache-1" and cache["policy"] in ("off", "camera", "aircraft"),
            "cache.json has an unsupported schema or policy")
    snapshots = []

    def counters(data, *names):
        """Validate required whole-number cache counters while allowing additive fields."""
        for name in names:
            require(type(data[name]) is int and data[name] >= 0, f"cache.json has invalid counter {name}")

    def rate(data, rate_key, hits, misses):
        """Check a published rate against the reported hit and miss counts."""
        expected = fraction(data[hits], data[hits] + data[misses])
        actual = data[rate_key]
        require(actual is None if expected is None else
                type(actual) in (float, int) and math.isclose(actual, expected, rel_tol=1e-8, abs_tol=1e-12),
                f"cache.json has an inconsistent {rate_key}")

    if "raster_pools" in cache:
        pools = cache["raster_pools"]
        counters(pools, "reserved_bytes", "unsupported", "decode_failures")
        require(pools["unsupported"] == pools["decode_failures"] == 0, "Raster pool request or PNG decode failed")
        classes = pools["classes"]
        require(set(classes) == {"gdal_byte", "gdal_float", "rgba_256", "rgba_512", "png_input", "png_scratch"},
                "Incomplete raster pool accounting")
        reserved = 0
        for key, data in classes.items():
            counters(data, "payload_bytes", "stride_bytes", "slots", "live", "peak", "acquired", "reused",
                     "exhausted", "invalid_releases")
            require(data["exhausted"] == data["invalid_releases"] == 0, f"Raster pool failure in {key}")
            require(0 < data["payload_bytes"] <= data["stride_bytes"] and data["slots"] > 0 and
                    data["live"] <= data["peak"] <= data["slots"] and data["acquired"] - data["peak"] == data["reused"],
                    f"Inconsistent raster pool accounting for {key}")
            reserved += data["stride_bytes"] * data["slots"]
        require(reserved <= pools["reserved_bytes"], "Raster storage exceeds its reported reservation")
        require(all(classes[key]["acquired"] for key in ("gdal_float", "png_input", "png_scratch")) and
                (classes["rgba_256"]["acquired"] or classes["rgba_512"]["acquired"]),
                "Cache replay did not exercise both raster paths")

    identity = {"frames": len(rows)}
    for name, row in (("first", rows[0]), ("last", rows[-1])):
        for field in ("monotonic_ns", "record_sequence"):
            identity[f"{name}_{field}"] = row[field]
    bound_to_frames = "capture" in cache
    if bound_to_frames:
        counters(cache["capture"], *identity)
        require(all(cache["capture"][key] == value for key, value in identity.items()),
                "cache.json capture identity does not match frames.csv")

    for name, frame_key in (("terrain", "resident_tiles"), ("chart", "plan_resident_tiles")):
        view = cache[name]
        counters(view, "tiles", "retired_tiles", "predicted_quads", "deferred_quad_requests",
                 "first_use_hits", "first_use_misses", "prefetched_first_use_hits")
        rate(view, "first_use_rate", "first_use_hits", "first_use_misses")
        require(view["tiles"] == rows[-1][frame_key] and view["prefetched_first_use_hits"] <= view["first_use_hits"],
                f"cache.json {name} counters disagree with the final capture")
        geometry = view["geometry"]
        counters(geometry, "hits", "misses", "evictions", "creations", "build_ns", "max_build_ns",
                 "retained_payload_bytes", "sum_of_profile_peak_payload_bytes")
        rate(geometry, "hit_rate", "hits", "misses")
        require(geometry["evictions"] <= geometry["creations"] <= geometry["misses"] and
                geometry["retained_payload_bytes"] <= geometry["sum_of_profile_peak_payload_bytes"],
                f"cache.json has inconsistent {name} geometry reuse")
        snapshots.append((geometry, "creations"))

    dem, cart, airspace = (cache[name] for name in ("dem", "cartography", "airspace"))
    counters(dem, "budget_bytes", "reserved_bytes", "resident_bytes", "peak_resident_bytes", "metadata_bytes",
             "generations", "loaded_blocks", "reused_blocks", "evictions", "resident_hits", "mapped_misses",
             "prefetch_hits", "prefetch_misses", "deferred", "build_ns", "max_build_ns")
    rate(dem, "selector_hit_rate", "resident_hits", "mapped_misses")
    generation_difference = dem["generations"] - rows[-1]["dem_generation"]
    require((generation_difference >= 0 if bound_to_frames else generation_difference == 0) and
            max(row["dem_resident_bytes"] for row in rows) <= dem["peak_resident_bytes"] and
            dem["resident_bytes"] <= dem["peak_resident_bytes"] <= dem["reserved_bytes"] <= dem["budget_bytes"],
            "cache.json DEM generations or byte counters disagree with the capture")
    counters(cart, *CARTOGRAPHY_FIELDS, "foreground_misses", "peak_charged_bytes", "evictions", "builds",
             "rejected", "speculative_hits", "speculative_misses", "build_ns", "max_build_ns")
    rate(cart, "hit_rate", "foreground_hits", "foreground_misses")
    if bound_to_frames:
        # A worker may finish between the log checkpoint and the final identity-bound cache snapshot.
        checkpoint_matches = cart["budget_bytes"] == cart_final["budget_bytes"] and all(
            cart[key] >= cart_final[key] for key in ("foreground_hits", "prefetched", "promotions"))
    else:
        checkpoint_matches = all(cart[key] == cart_final[key] for key in CARTOGRAPHY_FIELDS)
    require(checkpoint_matches and
            cart["charged_bytes"] <= cart["peak_charged_bytes"] <= cart["budget_bytes"],
            "cache.json cartography counters disagree with the final log checkpoint")
    counters(airspace, "meshes", "retained_payload_bytes", "build_ns")
    # These groups were added after the initial capture schema. Validate each when present.
    for key in ("prediction", "chart_prediction"):
        if key in cache:
            forecast = cache[key]
            counters(forecast, "fixes", "nonzero_forecasts", "motion_resets")
            require(forecast["nonzero_forecasts"] + forecast["motion_resets"] <= forecast["fixes"],
                    f"cache.json has inconsistent {key} totals")
            forecast["moving_fraction"] = fraction(forecast["nonzero_forecasts"], forecast["fixes"])
    if "chart_airspace" in cache:
        chart = cache["chart_airspace"]
        counters(chart, "hits", "builds", "evictions", "upload_bytes", "retained_gpu_bytes",
                 "peak_retained_gpu_bytes", "preparation_ns", "max_preparation_ns")
        if "dynamic_frames" in chart or "hit_rate" in chart:
            counters(chart, "dynamic_frames")
            rate(chart, "hit_rate", "hits", "dynamic_frames")
            require(chart["hits"] + chart["dynamic_frames"] <= len(rows) and
                    chart["builds"] <= chart["dynamic_frames"], "cache.json has inconsistent chart frame totals")
        require(chart["hits"] + chart["builds"] <= len(rows) and chart["evictions"] <= chart["builds"] and
                chart["max_preparation_ns"] <= chart["preparation_ns"] and
                chart["retained_gpu_bytes"] <= chart["peak_retained_gpu_bytes"] <= 16 * 1024 * 1024,
                "cache.json has inconsistent chart buffer accounting")
        chart["mean_preparation_ns"] = fraction(chart["preparation_ns"], chart["builds"])
    if "glide" in cache:
        glide = cache["glide"]
        counters(glide, "offered", "missed", "missing_snapshot", "workspace_bytes")
        if "region_publications" in glide or "publication_misses" in glide:
            counters(glide, "region_publications", "publication_misses")
            require(glide["region_publications"] + glide["publication_misses"] == glide["region"]["complete"],
                    "cache.json has inconsistent glide publications")
        require(glide["scope"] == "terrain-preview" and glide["landing_advice_enabled"] is False and
                glide["safety_height_m"] == cache["inset_safety_height_m"],
                "cache.json has inconsistent glide scope or safety height")
        counts = {}
        for key in ("region", "mc_zero", "selected"):
            job = glide[key]
            outcomes = ("complete", "unknown", "invalid", "incomplete", "no_route")
            counters(job, *outcomes, "total_delay_ns", "max_delay_ns", "queries", "reused_queries")
            counts[key] = sum(job[name] for name in outcomes)
            require(job["max_delay_ns"] <= job["total_delay_ns"] and (counts[key] or not job["total_delay_ns"]),
                    f"cache.json has inconsistent {key} delays")
            job["mean_delay_ns"] = fraction(job["total_delay_ns"], counts[key])
        if "delay_origin" in glide:
            counters(glide, "scheduled", "skipped_periods", "busy", "motion_misses")
            require(glide["delay_origin"] == "scheduled_release" and
                    glide["scheduled"] == glide["offered"] + glide["skipped_periods"] and
                    glide["missed"] == glide["skipped_periods"] + glide["busy"] and
                    glide["motion_misses"] <= glide["missed"] and
                    counts["region"] + glide["missing_snapshot"] + glide["busy"] == glide["offered"] and
                    counts["selected"] <= glide["scheduled"] // 4, "cache.json has inconsistent release timing")
            for key, count in counts.items():
                job = glide[key]
                counters(job, "max_motion_delay_ns", "max_since_capture_ns", "past_deadline", "motion_past_deadline")
                require(max(job["max_motion_delay_ns"], job["max_since_capture_ns"]) <= job["max_delay_ns"] and
                        job["motion_past_deadline"] <= job["past_deadline"] <= count,
                        f"cache.json has inconsistent {key} motion timing")
        require(counts["mc_zero"] == counts["selected"] <= counts["region"] and
                counts["region"] + glide["missing_snapshot"] <= glide["offered"],
                "cache.json has inconsistent glide release counters")
    counters(cache, "process_peak_rss_kib")
    require(cache["process_peak_rss_kib"] > 0, "cache.json is missing process peak RSS")

    for data, count in (*snapshots, (dem, "generations"), (cart, "builds")):
        require(data["max_build_ns"] <= data["build_ns"] and (data[count] or not data["build_ns"]),
                "cache.json has inconsistent preparation costs")
        data["mean_build_ns"] = fraction(data["build_ns"], data[count])
    dem["block_reuse_rate"] = fraction(dem["reused_blocks"], dem["reused_blocks"] + dem["loaded_blocks"])
    dem["prefetch_hit_rate"] = fraction(dem["prefetch_hits"], dem["prefetch_hits"] + dem["prefetch_misses"])
    return cache, identity


def summarize_frames(rows):
    """Reports nearest-rank timing tails and tile observations without mixing the two views."""
    counts = len(rows)
    result = {"frames": counts, "timing_us": {}, "views": {}}
    for field in ("frame_us", "wall_us"):
        values = sorted(row[field] for row in rows)
        result["timing_us"][field] = {
            "p99": values[(99 * counts + 99) // 100 - 1],
            "max": values[-1], "frames_over_60ms": sum(value > TIMING_THRESHOLD_US for value in values),
        }
    for name, prefix in VIEWS.items():
        result["views"][name] = {
            "paging_ready_frames": sum(row[f"{prefix}_paging_ready"] for row in rows),
            "no_draw_frames": sum(row[f"{prefix}_drawn"] == 0 for row in rows),
            "waiting_for_children_frames": sum(row[f"{prefix}_waiting_children"] > 0 for row in rows),
            "waiting_for_data_frames": sum(row[f"{prefix}_waiting_data"] > 0 for row in rows),
            "tiles": {label: sum(row[f"{prefix}_{field}"] for row in rows) for label, field in COUNTS.items()},
        }
        observation_counts = result["views"][name]["tiles"]
        observation_counts["drawn"] = sum(row[f"{prefix}_drawn"] for row in rows)
        observation_counts["without_full_native_coverage"] = (
            observation_counts["drawn"] - observation_counts["with_full_native_coverage"])
    result["both_views_paging_ready_frames"] = sum(
        row["synthetic_paging_ready"] and row["plan_paging_ready"] for row in rows)
    return result


def summarize_run(directory, tracks):
    """Produces run, site, and leg aggregates for one validated campaign."""
    duration, checkpoints = read_log(directory, tracks)
    groups = read_frames(directory, tracks, duration)
    rows = list(itertools.chain.from_iterable(groups))
    cache, identity = read_cache(directory, rows, checkpoints[-1])

    def phases(samples):
        """Keeps stationary settlement separate from active camera motion."""
        return {
            "settle": summarize_frames([row for row in samples if row["phase"] == "settle"]),
            "motion": summarize_frames([row for row in samples if row["phase"] != "settle"]),
        }

    def legs(samples):
        """Summarizes each active third of the replay."""
        return {phase: summarize_frames([row for row in samples if row["phase"] == phase]) for phase in PHASES[1:]}

    return {
        "directory": str(directory), "policy": cache["policy"], "lap_duration_s": duration,
        "capture": identity, "cache_capture_identity_verified": "capture" in cache,
        "aggregate": phases(rows), "legs": legs(rows), "cache": cache,
        "sites": [{"site": track["id"], "label": track["label"], "lap": lap,
                   **phases(group), "legs": legs(group), "cartography_at_lap_end": checkpoint}
                  for lap, (track, group, checkpoint) in enumerate(zip(tracks, groups, checkpoints), 1)],
    }


def main():
    """Writes one JSON document after every specified result directory passes validation."""
    parser = argparse.ArgumentParser(description=__doc__)
    track_counts = {"tour": 9, "cruise": 1, "stress": 5}
    parser.add_argument("--workload", choices=track_counts, default="tour")
    parser.add_argument("runs", type=Path, nargs="+", help="directories containing frames.csv, cache.json and replay.log")
    args = parser.parse_args()
    try:
        manifest = Path(__file__).with_name(f"cache-{args.workload}.json")
        tracks = json.loads(manifest.read_text(encoding="utf-8"))["tracks"]
        expected = track_counts[args.workload]
        require(len(tracks) == len({track["id"] for track in tracks}) == expected, "invalid campaign manifest")
        results = []
        for directory in args.runs:
            try:
                results.append(summarize_run(directory, tracks))
            except (OSError, ValueError, KeyError, TypeError, csv.Error) as error:
                raise ValueError(f"{directory}: {error}") from error
        report = {"schema": "rocky-cache-summary-1", "tile_count_units": "sum of tile observations across frames",
                  "timing_scope": "application frame loop", "timing_percentile_method": "nearest rank",
                  "timing_threshold_us": TIMING_THRESHOLD_US, "process_peak_rss_units": "KiB", "runs": results}
        print(json.dumps(report, indent=2, allow_nan=False))
    except (OSError, ValueError, KeyError, TypeError) as error:
        print(f"Error: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
