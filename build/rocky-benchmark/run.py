#!/usr/bin/env python3
"""Run the offline Rocky benchmark and summarize frame, worker, and storage measurements."""

import argparse
from bisect import bisect_left
from collections import defaultdict
from contextlib import contextmanager, ExitStack, nullcontext
import csv
import hashlib
import json
import math
import os
from pathlib import Path
import platform
import subprocess
import time


SITES = ("all", "berlin", "zurich", "innsbruck", "austria", "hohenems", "salzburg",
         "klagenfurt", "linz", "graz", "vienna", "neusiedl")


def percentiles(values):
    """Returns nearest-rank percentiles and the maximum, in the input units."""
    ordered = sorted(values)
    return {f"p{p}": ordered[math.ceil(p * len(ordered) / 100) - 1] for p in (50, 95, 99)} | {
        "max": ordered[-1]}


def summarize_motion(groups, frame_limit):
    """Aggregates active camera legs by site and measures rate from monotonic elapsed time."""
    by_site = defaultdict(list)
    intervals = defaultdict(list)
    cadence = defaultdict(list)
    completions = defaultdict(list)
    for (site, replay, phase), rows in groups.items():
        if phase == "settle":
            continue
        by_site[site].extend(int(row["wall_us"]) for row in rows)
        intervals[site, replay].extend((int(row["monotonic_ns"]), int(row["wall_us"])) for row in rows)
    # Include the limiter's sleep between legs. Never count a jump between sites or a replay's settlement.
    for (site, _), stamps in intervals.items():
        stamps.sort()
        for (start, duration), (next_start, next_duration) in zip(stamps, stamps[1:]):
            interval = (next_start - start) / 1000
            cadence[site].append(interval)
            completions[site].append(interval + next_duration - duration)
    return {
        site: {"frames": len(values),
               "fps": len(cadence[site]) * 1_000_000 / sum(cadence[site]) if cadence[site] else None,
               "start_interval_us": percentiles(cadence[site]) if cadence[site] else None,
               "return_interval_us": percentiles(completions[site]) if completions[site] else None,
               "return_intervals_over_budget": sum(value > frame_limit for value in completions[site]),
               "over_budget": sum(value > frame_limit for value in values), "timings_us": percentiles(values)}
        for site, values in by_site.items()
    }


def summarize_readiness(rows, prefix):
    """Reports paging readiness and the latest drawn-surface counts for one view."""
    fields = ("drawn", "waiting_children", "waiting_data", "inherited", "no_elevation", "nodata")
    ready = f"{prefix}_paging_ready"
    if ready not in rows[0]:
        return {}
    ready_frames = [row for row in rows if row[ready] == "1"]
    first = (int(ready_frames[0]["monotonic_ns"]) - int(rows[0]["monotonic_ns"])) / 1e6 if ready_frames else None
    return {"paging_ready_frames": len(ready_frames), "first_paging_ready_ms": first,
            "last_frame": {field: int(rows[-1][f"{prefix}_{field}"]) for field in fields}}


def slowest_frames(groups, intervals, phases):
    """Correlates the five longest motion frames per site with their traced viewer subphases."""
    by_site = defaultdict(list)
    for (site, _replay, phase), rows in groups.items():
        if phase != "settle":
            by_site[site].extend(rows)
    sorted_intervals = {stage: sorted(entries) for stage, entries in intervals.items()}
    result = {}
    for site, rows in by_site.items():
        samples = []
        for row in sorted(rows, key=lambda row: int(row["wall_us"]), reverse=True)[:5]:
            times = {key: int(row[key]) for key in ("wall_us", "frame_us", *phases)}
            times["frame_start_us"] = times["frame_us"] - sum(times[name] for name in phases)
            begin = int(row["monotonic_ns"])
            end = begin + times["wall_us"] * 1000 + 999
            for stage, entries in sorted_intervals.items():
                index = bisect_left(entries, (begin, 0))
                stop = bisect_left(entries, (end, 0), lo=index)
                if index != stop:
                    times[f"{stage}_us"] = sum(duration for _, duration in entries[index:stop]) / 1000
            samples.append({"replay": int(row["replay"]), "phase": row["phase"], "frame": int(row["frame"]),
                            "monotonic_ns": begin, "timings_us": times})
        result[site] = samples
    return result


def summarize(output, refresh):
    """Separates initial settlement from motion, and the first pass from warm replay."""
    groups = defaultdict(list)
    with (output / "frames.csv").open(newline="") as stream:
        for row in csv.DictReader(stream):
            groups[(row["site"], row["replay"], row["phase"])].append(row)
    if not groups:
        raise RuntimeError("The replay produced no frames")
    frame_limit = 1_000_000 / refresh
    frames = []
    phases = ("events_us", "update_us", "record_us", "present_us")
    timings = ("wall_us", "frame_us", *phases)
    for (site, replay, phase), rows in groups.items():
        samples = {name: [int(row[name]) for row in rows] for name in timings}
        samples["frame_start_us"] = [int(row["frame_us"]) - sum(int(row[name]) for name in phases) for row in rows]
        frames.append({"site": site, "replay": int(replay), "phase": phase, "frames": len(rows),
                       "over_budget": sum(value > frame_limit for value in samples["wall_us"]),
                       "framebuffer_sizes": sorted({f"{row['width']}x{row['height']}" for row in rows}),
                       "resident_tiles_peak": max(int(row["resident_tiles"]) for row in rows),
                       "dem_resident_bytes_peak": max(int(row.get("dem_resident_bytes", 0)) for row in rows),
                       "plan_resident_tiles_peak": max(int(row.get("plan_resident_tiles", 0)) for row in rows),
                       "terrain_readiness": summarize_readiness(rows, "synthetic"),
                       "plan_readiness": summarize_readiness(rows, "plan"),
                       "timings_us": {name: percentiles(values) for name, values in samples.items()},
                       "vector_tiles_built_cumulative": int(rows[-1]["vector_tiles_built"]),
                       "vector_features_cumulative": int(rows[-1]["vector_features"])})
    events = defaultdict(list)
    intervals = defaultdict(list)
    dropped = 0
    trace = output / "stages.csv"
    if trace.exists():
        with trace.open(newline="") as stream:
            for row in csv.DictReader(stream):
                if row["stage"] == "dropped":
                    dropped = int(row["start_ns"])
                else:
                    stage, duration = row["stage"], int(row["duration_ns"])
                    events[stage].append(duration / 1000)
                    if stage in ("viewer_advance", "viewer_poll_events", "viewer_acquire", "terrain_pager_update",
                                 "vsg_update_callbacks", "vsg_pending_callbacks", "vsg_metered_update",
                                 "vsg_compile_merge", "vsg_deferred_release"):
                        intervals[stage].append((int(row["start_ns"]), duration))
    return {"refresh_hz": refresh, "frame_budget_us": frame_limit, "frames": frames,
            "motion_measurement": "application frame loop",
            "complete_displayed_frame_gate": "unmeasured",
            "motion_by_site": summarize_motion(groups, frame_limit), "dropped_stage_events": dropped,
            "slowest_motion_frames": slowest_frames(groups, intervals, phases),
            "stages_us": {key: {"count": len(values), **percentiles(values)} for key, values in events.items()}}


def evict_packs(map_paths, direct_paths):
    """Advises Linux to drop the declared local replay inputs after hashing them."""
    if not hasattr(os, "posix_fadvise"):
        raise RuntimeError("--evict-data requires posix_fadvise")
    files = {path.resolve(strict=True) for path in direct_paths if path is not None}
    for path in map_paths:
        if path is None:
            continue
        path = path.resolve(strict=True)
        document = json.loads(path.read_text(encoding="utf-8"))
        pending = [document["map"]["layers"], document.get("planFeatures", [])]
        while pending:
            node = pending.pop()
            if isinstance(node, list):
                pending.extend(node)
            if not isinstance(node, dict):
                continue
            pending.extend(node.values())
            uri = node.get("uri")
            if not isinstance(uri, str) or "://" in uri:
                continue
            local = (path.parent / uri).resolve()
            if local.is_file() and local.is_relative_to(path.parent):
                files.add(local)
    if not files:
        raise RuntimeError("The benchmark pack contains no local DEM, image, or vector data files")
    for path in sorted(files):
        with path.open("rb") as stream:
            os.fsync(stream.fileno())
            os.posix_fadvise(stream.fileno(), 0, 0, os.POSIX_FADV_DONTNEED)
    return [str(path) for path in sorted(files)]


def sample_storage(disk_stat):
    """Returns a monotonic timestamp and cumulative Linux partition counters."""
    stats = disk_stat.read_text().split()
    return (time.monotonic_ns(), *(int(stats[i]) for i in (0, 2, 3, 4, 6, 9)))


@contextmanager
def inhibit_idle():
    """Holds the KDE screen and power-management inhibitors for the duration of a visible replay."""
    try:
        import dbus
    except ImportError as error:
        raise RuntimeError("--inhibit-idle requires the Python D-Bus bindings (python3-dbus on Debian)") from error

    bus = dbus.SessionBus()
    services = (("org.freedesktop.ScreenSaver", "/ScreenSaver"),
                ("org.freedesktop.PowerManagement.Inhibit", "/org/freedesktop/PowerManagement/Inhibit"))
    with ExitStack() as cleanup:
        for service, path in services:
            interface = dbus.Interface(bus.get_object(service, path), service)
            cookie = interface.Inhibit("Rocky benchmark", "Keep the physical screen on during the camera replay")
            cleanup.callback(interface.UnInhibit, cookie)
        yield


def sha256(path):
    """Hashes a replay input before execution without loading it into memory."""
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def capture(args):
    """Samples Linux storage counters while the child runs and saves raw artifacts after it exits."""
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=False)
    install = args.install.resolve()
    map_path = args.map.resolve(strict=True)
    data = install / "share"
    env = dict(os.environ, ROCKY_FILE_PATH=str(data / "rocky"), PROJ_NETWORK="OFF")
    for key, default in (("PROJ_DATA", data / "proj"), ("GDAL_DATA", data / "gdal")):
        if default.is_dir():
            env[key] = str(default)
    if os.name == "posix":
        env["LD_LIBRARY_PATH"] = os.pathsep.join(filter(None, (str(install / "lib"), env.get("LD_LIBRARY_PATH"))))
    if args.mali_x11:
        layer = data / "vulkan/implicit_layer.d/VkLayer_window_system_integration.json"
        if not layer.is_file():
            raise RuntimeError(f"Missing installed Mali X11 WSI layer: {layer}")
        env.update(NODEVICE_SELECT="1", XDG_DATA_HOME=str(data),
                   VK_ICD_FILENAMES="/usr/share/vulkan/icd.d/mali.json")
    env.pop("ROCKY_BENCHMARK_TRACE", None)
    if args.trace:
        env["ROCKY_BENCHMARK_TRACE"] = str(output / "stages.csv")
    binary = install / "bin" / ("rocky_benchmark.exe" if os.name == "nt" else "rocky_benchmark")
    command = [str(binary), "--plan-replay" if args.plan_replay else "--map",
               str(map_path), "--output", str(output / "frames.csv"),
               "--site", args.site, "--width", str(args.width), "--height", str(args.height),
               "--frames-per-leg", str(args.frames_per_leg), "--replays", str(args.replays)]
    for enabled, flag in ((args.terrain_only, "--terrain-only"), (args.gpu_profile, "--gpu-profile"),
                          (args.flight, "--flight"), (args.alternate_sites, "--alternate-sites"),
                          (args.glide_inset, "--glide-inset"), (args.script_chart, "--script-chart"),
                          (args.no_chart_ui, "--no-chart-ui"), (args.shared_astar, "--shared-astar"),
                          (args.rk3588_scheduling, "--rk3588-scheduling"),
                          (args.metric_grid, "--metric-grid"), (args.unmanaged_window, "--unmanaged-window")):
        if enabled:
            command.append(flag)
    for path, flag in ((args.valley_dem, "--valley-dem"), (args.valley_tour, "--valley-tour"),
                       (args.relief_material, "--relief-material"), (args.survey_visual, "--survey-visual"),
                       (args.airspace_pack, "--airspace-pack"), (args.side_map, "--side-map"),
                       (args.inset_map, "--inset-map")):
        if path:
            command.extend((flag, str(path.resolve(strict=True))))
    if args.seconds_per_leg:
        command.extend(("--seconds-per-leg", str(args.seconds_per_leg)))
    if args.camera_pitch is not None:
        command.extend(("--camera-pitch", str(args.camera_pitch)))
    if args.map_ranges is not None:
        command.extend(("--map-ranges", *(str(value) for value in args.map_ranges)))
    if args.laps is not None:
        command.extend(("--loop", "--laps", str(args.laps)))
    if args.no_vsync:
        command.append("--novsync")
    for value, flag in ((args.workers, "--workers"), (args.tile_cache, "--tile-cache"),
                        (args.chart_tile_cache, "--chart-tile-cache"),
                        (args.terrain_texture, "--terrain-texture"),
                        (args.fps_limit, "--fps-limit"), (args.terrain_profile, "--terrain-profile"),
                        (args.dem_cache_mib, "--dem-cache-mib"),
                        (args.cartography_cache_mib, "--cartography-cache-mib"),
                        (args.chart_pixels_per_mm, "--chart-pixels-per-mm"), (args.window_x, "--window-x"),
                        (args.window_y, "--window-y")):
        if value is not None:
            command += [flag, str(value)]

    inputs = [binary, map_path, args.valley_dem, args.valley_tour, args.side_map, args.inset_map,
              args.airspace_pack, args.relief_material, args.survey_visual]
    manifest = map_path.with_name("manifest.json")
    if manifest.is_file():
        dataset = manifest.read_bytes()
        (output / "dataset.json").write_bytes(dataset)
    hashes = {str(path.resolve()): sha256(path) for path in inputs if path is not None}
    if manifest.is_file():
        hashes[str(manifest)] = hashlib.sha256(dataset).hexdigest()
    direct = (args.valley_dem, args.airspace_pack, args.relief_material, args.survey_visual)
    evicted = evict_packs((map_path, args.side_map, args.inset_map), direct) if args.evict_data else []
    device = None
    disk_stat = None
    if platform.system() == "Linux":
        filesystem = map_path.stat().st_dev
        device = f"{os.major(filesystem)}:{os.minor(filesystem)}"
        candidate = Path(f"/sys/dev/block/{device}/stat")
        if candidate.is_file():
            disk_stat = candidate
    samples = [sample_storage(disk_stat)] if disk_stat else []
    with (output / "run.log").open("w") as log:
        with subprocess.Popen(command, env=env, stdout=log, stderr=subprocess.STDOUT) as child:
            while True:
                try:
                    child.wait(timeout=0.25)
                    break
                except subprocess.TimeoutExpired:
                    pass
                if disk_stat:
                    samples.append(sample_storage(disk_stat))
    if disk_stat:
        samples.append(sample_storage(disk_stat))
        with (output / "storage.csv").open("w", newline="") as stream:
            writer = csv.writer(stream)
            writer.writerow(("monotonic_ns", "reads", "sectors_read", "read_ms", "writes", "sectors_written", "busy_ms"))
            writer.writerows(samples)
    meta = {"platform": platform.platform(), "command": command, "input_sha256": hashes,
            "dataset_device": device,
            "device_stat": str(disk_stat.resolve()) if disk_stat else None, "advised_evict": evicted,
            "exit_code": child.returncode}
    (output / "run.json").write_text(json.dumps(meta, indent=2) + "\n")
    if child.returncode:
        raise RuntimeError(f"rocky_benchmark exited with {child.returncode}; see {output / 'run.log'}")
    if args.trace and not (output / "stages.csv").is_file():
        raise RuntimeError(f"Requested engine trace was not written to {output}")
    (output / "summary.json").write_text(json.dumps(summarize(output, args.refresh), indent=2) + "\n")
    print(output / "summary.json")


def main():
    """Accepts one controlled workload configuration per invocation."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--install", type=Path, required=True)
    parser.add_argument("--map", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--site", choices=SITES, default="all")
    parser.add_argument("--width", type=int, default=1920)
    parser.add_argument("--height", type=int, default=1080)
    parser.add_argument("--window-x", type=int)
    parser.add_argument("--window-y", type=int)
    parser.add_argument("--frames-per-leg", type=int, default=180)
    parser.add_argument("--seconds-per-leg", type=int, choices=range(1, 61), metavar="N",
                        help="Use equal wall-clock durations for the four replay legs")
    parser.add_argument("--no-vsync", action="store_true", help="Request Vulkan immediate presentation")
    parser.add_argument("--camera-pitch", type=float, help="Camera pitch in degrees from -90 to -5")
    parser.add_argument("--map-ranges", nargs=2, type=float, metavar=("WIDE_KM", "CLOSE_KM"))
    parser.add_argument("--laps", type=int, choices=range(1, 101), metavar="N",
                        help="Measure a continuous valley replay for 1 to 100 laps")
    parser.add_argument("--cartography-cache-mib", type=int)
    parser.add_argument("--glide-inset", action="store_true", help="Draw the glide range inset with --side-map")
    parser.add_argument("--script-chart", action="store_true", help="Replay chart pan and zoom independently of flight")
    parser.add_argument("--no-chart-ui", action="store_true", help="Record the native chart pass without ImGui controls")
    parser.add_argument("--shared-astar", action="store_true", help="Run the fixed-height DEM workload concurrently")
    parser.add_argument("--unmanaged-window", action="store_true", help="Keep the X11 replay at the requested origin")
    parser.add_argument("--chart-pixels-per-mm", type=float, help="Measured panel pixel pitch for B612 labels")
    parser.add_argument("--replays", type=int, default=2)
    parser.add_argument("--rk3588-scheduling", action="store_true")
    parser.add_argument("--workers", type=int)
    parser.add_argument("--tile-cache", type=int)
    parser.add_argument("--chart-tile-cache", type=int, help="Override the side or inset map's retained tile count")
    parser.add_argument("--dem-cache-mib", type=int, help="Native DEM cache budget for the valley replay (default 100)")
    parser.add_argument("--refresh", type=float, default=60)
    parser.add_argument("--fps-limit", type=int, choices=range(241), metavar="N", help="Limit frame starts, 0 disables")
    parser.add_argument("--terrain-texture", choices=("off", "light", "standard", "strong"))
    parser.add_argument("--metric-grid", action="store_true")
    parser.add_argument("--terrain-profile", choices=("baseline", "enhanced", "enhanced-depth"))
    parser.add_argument("--relief-material", type=Path, help="Display raster produced by prepare-relief.py")
    parser.add_argument("--survey-visual", type=Path, help="Optional high-resolution display elevation raster")
    parser.add_argument("--terrain-only", action="store_true")
    camera = parser.add_mutually_exclusive_group()
    camera.add_argument("--flight", action="store_true", help="Replay fixed-altitude synthetic vision routes")
    camera.add_argument("--plan-replay", action="store_true", help="Render the map as a full-window interactive chart")
    camera.add_argument("--valley-dem", type=Path, help="Fly the Inn Valley level at 500 m AGL using this analysis pack")
    parser.add_argument("--valley-tour", type=Path, help="Cycle through validated valley tracks in file order")
    parser.add_argument("--airspace-pack", type=Path, help="Draw a local synthetic vision airspace package")
    plan = parser.add_mutually_exclusive_group()
    plan.add_argument("--side-map", type=Path, help="Draw a north-up map beside the valley replay")
    plan.add_argument("--inset-map", type=Path, help="Draw a circular north-up map over the valley replay")
    parser.add_argument("--alternate-sites", action="store_true", help="Switch sites after each replay")
    parser.add_argument("--mali-x11", action="store_true")
    parser.add_argument("--trace", action="store_true")
    parser.add_argument("--gpu-profile", action="store_true")
    parser.add_argument("--evict-data", action="store_true")
    parser.add_argument("--inhibit-idle", action="store_true", help="Keep the signed-in KDE desktop awake during replay")
    args = parser.parse_args()
    if args.metric_grid and not args.valley_dem:
        parser.error("--metric-grid requires --valley-dem")
    if args.terrain_texture not in (None, "off") and args.terrain_profile not in ("enhanced", "enhanced-depth"):
        parser.error("Terrain texture requires an enhanced terrain profile")
    if args.terrain_profile in ("enhanced", "enhanced-depth") and not args.relief_material:
        parser.error("Enhanced terrain profiles require --relief-material")
    if (args.relief_material or args.survey_visual) and not args.valley_dem:
        parser.error("Terrain material and survey inputs require --valley-dem")
    if (args.airspace_pack or args.side_map or args.inset_map) and not args.valley_dem:
        parser.error("The airspace overlay and secondary map options require --valley-dem")
    if args.glide_inset and not args.side_map:
        parser.error("--glide-inset requires --side-map")
    if args.plan_replay and args.terrain_only:
        parser.error("--plan-replay requires cartographic layers")
    if args.script_chart and not (args.side_map or args.inset_map):
        parser.error("--script-chart requires a plan view")
    if args.shared_astar and (not args.valley_dem or args.dem_cache_mib == 0):
        parser.error("--shared-astar requires a valley replay and a resident DEM cache")
    if args.chart_pixels_per_mm is not None and not 1 <= args.chart_pixels_per_mm <= 24:
        parser.error("--chart-pixels-per-mm must be between 1 and 24")
    if args.laps is not None and (not args.valley_dem or args.gpu_profile):
        parser.error("--laps requires --valley-dem and is incompatible with --gpu-profile")
    if args.valley_tour and args.laps is None:
        parser.error("--valley-tour requires a bounded continuous replay with --laps")
    if args.valley_dem and args.site not in ("all", "innsbruck"):
        parser.error("Valley replay requires --site all or innsbruck")
    if args.map_ranges is not None:
        wide, close = args.map_ranges
        if args.valley_dem or args.flight or not 0 < close <= wide <= 10000:
            parser.error("--map-ranges requires a map replay and 0 < CLOSE_KM <= WIDE_KM <= 10000")
    if args.cartography_cache_mib is not None and not 0 <= args.cartography_cache_mib <= 4096:
        parser.error("--cartography-cache-mib must be between 0 and 4096")
    if args.dem_cache_mib is not None and (not args.valley_dem or not 0 <= args.dem_cache_mib < 2**32):
        parser.error("--dem-cache-mib requires --valley-dem and a nonnegative MiB budget")
    if not math.isfinite(args.refresh) or args.refresh <= 0:
        parser.error("--refresh must be a positive finite frequency")
    if args.workers is not None and not 1 <= args.workers <= 64:
        parser.error("--workers must be between 1 and 64")
    if args.tile_cache is not None and not 0 <= args.tile_cache < 2**32 - 1:
        parser.error("--tile-cache must be a nonnegative tile count")
    if args.chart_tile_cache is not None:
        if not (args.side_map or args.inset_map):
            parser.error("--chart-tile-cache requires --side-map or --inset-map")
        if not 0 <= args.chart_tile_cache < 2**32 - 1:
            parser.error("--chart-tile-cache must be a nonnegative tile count")
    with inhibit_idle() if args.inhibit_idle else nullcontext():
        capture(args)


if __name__ == "__main__":
    main()
