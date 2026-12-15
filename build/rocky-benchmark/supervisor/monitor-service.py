#!/usr/bin/env python3
"""Sample the dedicated panel service on Linux. Run outside the service as its unprivileged user."""

import argparse
from collections import Counter
import json
import math
from pathlib import Path
import statistics
import subprocess
import sys
import time


SCHEMA = "rocky-panel-residency-1"
SERVICE = "rocky-demo.service"
ROLES = Counter(rocky_benchmark=1, rocky_panel_sup=1, rocky_panel_ove=2, rocky_panel_qt=1)
CGROUP = Path("/sys/fs/cgroup")


def service():
    """Identify the live systemd invocation and its cgroup. Never fall back to sampling the host root."""
    keys = "ActiveState,ControlGroup,InvocationID,MainPID,NRestarts"
    output = subprocess.check_output(["systemctl", "show", SERVICE, "-p", keys], text=True, timeout=5)
    status = dict(line.split("=", 1) for line in output.splitlines())
    group = (CGROUP / status["ControlGroup"].lstrip("/")).resolve(strict=True)
    if status["ActiveState"] != "active" or not status["InvocationID"] or int(status["MainPID"]) <= 1:
        raise ValueError("The panel service is inactive")
    if CGROUP not in group.parents or group.name != SERVICE:
        raise ValueError("Unexpected panel control group")
    return status, group


def kib(path):
    """Read only fields explicitly reported in KiB by procfs."""
    result = {}
    for line in path.read_text().splitlines():
        fields = line.split()
        if len(fields) == 3 and fields[2] == "kB":
            result[fields[0].rstrip(":")] = int(fields[1])
    return result


def process(pid):
    """Reject a disappearing or recycled process instead of pairing measurements across lifetimes."""
    p = Path("/proc") / str(pid)

    def start_ticks():
        """Return field 22 after the parenthesized process name, which may contain spaces."""
        return int((p / "stat").read_text().rsplit(")", 1)[1].split()[19])

    ticks = start_ticks()
    status = kib(p / "status")
    rollup = kib(p / "smaps_rollup")
    data = dict(name=(p / "comm").read_text().strip(), pid=pid, ticks=ticks,
                rss_kib=status["VmRSS"], peak_kib=status["VmHWM"], pss_kib=rollup["Pss"],
                file_pss_kib=rollup["Pss_File"], anon_pss_kib=rollup["Pss_Anon"], swap_kib=rollup["SwapPss"],
                fds=len(list((p / "fd").iterdir())), threads=len(list((p / "task").iterdir())))
    if start_ticks() != ticks:
        raise ValueError("Process restarted during measurement")
    return data


def sample():
    """Collect all producers, shared residency and separate file-cache figures on the cgroup v2 board."""
    state, group = service()
    stats = dict(line.split() for line in (group / "memory.stat").read_text().splitlines())
    procs = [process(pid) for pid in sorted(map(int, (group / "cgroup.procs").read_text().split()))]
    roles = Counter(p["name"] for p in procs)
    if not any(p["pid"] == int(state["MainPID"]) for p in procs) or any(roles[k] != n for k, n in ROLES.items()):
        raise ValueError(f"Unexpected panel processes {roles}")
    scene = next(p for p in procs if p["name"] == "rocky_benchmark")
    metrics = dict(scene_rss=scene["rss_kib"] / 1024, scene_peak=scene["peak_kib"] / 1024,
                   scene_pss=scene["pss_kib"] / 1024, group_pss=sum(p["pss_kib"] for p in procs) / 1024,
                   charged=int((group / "memory.current").read_text()) / 2**20, anon=int(stats["anon"]) / 2**20,
                   file=int(stats["file"]) / 2**20, shmem=int(stats["shmem"]) / 2**20,
                   available=kib(Path("/proc/meminfo"))["MemAvailable"] / 1024,
                   scene_file_pss=scene["file_pss_kib"] / 1024, scene_anon_pss=scene["anon_pss_kib"] / 1024,
                   group_swap_pss=sum(p["swap_kib"] for p in procs) / 1024,
                   scene_fds=scene["fds"], scene_threads=scene["threads"])
    peak = group / "memory.peak"
    if peak.is_file():
        metrics["charged_peak"] = int(peak.read_text()) / 2**20
    zone = Path("/sys/class/thermal/thermal_zone0")
    if (zone / "type").is_file() and (zone / "type").read_text().strip() == "soc-thermal":
        metrics["soc_c"] = int((zone / "temp").read_text()) / 1000
    buffers = Path("/sys/kernel/dmabuf/buffers")
    if buffers.is_dir():
        metrics["system_dmabuf"] = sum(int(p.read_text()) for p in buffers.glob("*/size")) / 2**20
    return dict(service=state, processes=procs, metrics=metrics)


def capture(path, seconds, interval):
    """Use absolute monotonic deadlines. Record failed observations and skip missed slots without bursts."""
    with path.open("x", encoding="utf-8") as stream:
        start = time.monotonic()
        tick = 0
        while tick <= seconds:
            time.sleep(max(0, start + tick - time.monotonic()))
            before = time.monotonic()
            row = dict(schema=SCHEMA, seconds=seconds, interval=interval, tick=tick,
                       elapsed=before - start, utc_ns=time.time_ns())
            try:
                row.update(sample())
            except (OSError, KeyError, ValueError, IndexError, subprocess.SubprocessError) as exc:
                row["error"] = str(exc)
            row["cost_ms"] = (time.monotonic() - before) * 1000
            print(json.dumps(row, separators=(",", ":"), allow_nan=False), file=stream, flush=True)
            tick = max(tick + interval, math.ceil((time.monotonic() - start) / interval) * interval)


def summarize(path):
    """Report partial runs as incomplete and distinguish process turnover from allocator or cache growth."""
    with path.open(encoding="utf-8") as stream:
        rows = [json.loads(line) for line in stream]
    if not rows or any(row["schema"] != SCHEMA for row in rows):
        raise ValueError("Missing or unrecognized samples")
    seconds, interval = rows[0]["seconds"], rows[0]["interval"]
    valid = [r for r in rows if "error" not in r]
    identities = {(r["service"]["InvocationID"], r["service"]["MainPID"],
                   tuple((p["pid"], p["ticks"], p["name"]) for p in r["processes"])) for r in valid}
    complete = (len(valid) == len(rows) == seconds // interval + 1 and
                all(r["seconds"] == seconds and r["interval"] == interval and r["tick"] == i * interval and
                    0 <= r["elapsed"] - r["tick"] < interval for i, r in enumerate(rows)))
    report = dict(complete=complete, samples=len(rows), errors=len(rows) - len(valid), process_sets=len(identities),
                  duration_s=rows[-1]["elapsed"] - rows[0]["elapsed"],
                  max_probe_ms=max(r["cost_ms"] for r in rows),
                  max_restarts=max((int(r["service"]["NRestarts"]) for r in valid), default=None))
    # Exclude the first five minutes when comparing early and final ten-minute windows.
    if valid:
        report["metrics"] = {}
        for key in sorted(set.intersection(*(set(r["metrics"]) for r in valid))):
            values = [r["metrics"][key] for r in valid]
            stats = dict(first=values[0], maximum=max(values), minimum=min(values), last=values[-1])
            early = [r["metrics"][key] for r in valid if 300 <= r["tick"] < 900]
            late = [r["metrics"][key] for r in valid if r["tick"] > seconds - 600]
            if complete and seconds >= 1500 and early and late:
                stats.update(early_median=statistics.median(early), late_median=statistics.median(late))
            report["metrics"][key] = stats
    print(json.dumps(report, indent=2))
    return 0 if complete and len(identities) == 1 and report["max_restarts"] == 0 else 1


def main():
    """Capture a new bounded trace or review an existing one without changing any service settings."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mode", choices=["capture", "report"])
    parser.add_argument("trace", type=Path)
    parser.add_argument("--seconds", type=int, default=7200)
    parser.add_argument("--interval", type=int, default=15)
    args = parser.parse_args()
    if args.mode == "capture":
        if not (5 <= args.interval <= args.seconds <= 86400) or args.seconds % args.interval:
            parser.error("Choose an interval of at least five seconds dividing a duration of at most one day")
        capture(args.trace, args.seconds, args.interval)
    return summarize(args.trace)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError, KeyError, TypeError, IndexError, ZeroDivisionError) as error:
        sys.exit(f"Panel monitor failed: {error}")
