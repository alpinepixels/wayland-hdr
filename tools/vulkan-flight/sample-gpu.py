import base64
import argparse
import glob
import json
import os
import pathlib
import time

metrics = [
    "gpu_busy_percent",
    "mem_busy_percent",
    "mem_info_vram_used",
    "mem_info_vram_total",
    "mem_info_gtt_used",
    "mem_info_vis_vram_used",
    "pp_dpm_sclk",
    "pp_dpm_mclk",
    "pp_dpm_pcie",
    "current_link_speed",
    "current_link_width",
    "pcie_bw",
    "power_dpm_force_performance_level",
]

def read(path):
    try:
        return pathlib.Path(path).read_text().strip()
    except (OSError, UnicodeError):
        return None

def device_sample(sys_root):
    result = {}

    for card in glob.glob(str(pathlib.Path(sys_root) / "class/drm/card[0-9]*")):
        name = os.path.basename(card)

        if not name[4:].isdigit():
            continue

        dev = pathlib.Path(card) / "device"

        vendor = read(dev / "vendor")
        device = read(dev / "device")
        if vendor is None or device is None:
            continue

        data = {
            "pci_device": os.path.basename(os.path.realpath(dev)),
            "vendor": vendor,
            "device": device,
        }
        if (dev / "driver").exists():
            data["driver"] = os.path.basename(os.path.realpath(dev / "driver"))
        # i915 exposes legacy GT frequency attributes on the DRM card node.
        for metric in ("gt_act_freq_mhz", "gt_cur_freq_mhz", "gt_min_freq_mhz", "gt_max_freq_mhz"):
            value = read(pathlib.Path(card) / metric)
            if value is not None:
                data[metric] = value

        for metric in metrics:
            value = read(dev / metric)
            if value is not None:
                data[metric] = value

        sensors = {}

        for hwmon in dev.glob("hwmon/hwmon*"):
            for item in hwmon.iterdir():
                if item.name.endswith((
                    "_input", "_average", "_label"
                )):
                    value = read(item)
                    if value is not None:
                        sensors[f"{hwmon.name}/{item.name}"] = value

        data["sensors"] = sensors

        try:
            raw = (dev / "gpu_metrics").read_bytes()
            data["gpu_metrics_base64"] = (
                base64.b64encode(raw).decode()
            )
        except OSError:
            pass

        result[name] = data

    return result

def parse_cpu_ticks(stat):
    if not stat:
        return None
    try:
        fields = stat[stat.rfind(")") + 2:].split()
        return int(fields[11]) + int(fields[12]), int(fields[19])
    except (IndexError, ValueError):
        return None

def process_sample(proc_root, monotonic_ns, previous_cpu):
    result = []

    ticks_per_second = os.sysconf("SC_CLK_TCK")
    for proc in pathlib.Path(proc_root).iterdir():
        if not proc.name.isdigit():
            continue

        comm = read(proc / "comm")

        if not comm or not comm.startswith((
            "kodi", "kwin_wayland", "gamescope"
        )):
            continue

        stat = read(proc / "stat")
        cpu = parse_cpu_ticks(stat)
        entry = {
            "pid": int(proc.name),
            "comm": comm,
            "stat": stat,
            "cpu_ticks_total": cpu[0] if cpu else None,
            "status": read(proc / "status"),
            "drm_fdinfo": {},
            "threads": {},
        }
        if cpu:
            key = (entry["pid"], cpu[1])
            previous = previous_cpu.get(key)
            if previous and monotonic_ns > previous[0] and cpu[0] >= previous[1]:
                elapsed = (monotonic_ns - previous[0]) / 1_000_000_000
                entry["cpu_percent_one_core"] = 100.0 * (cpu[0] - previous[1]) / (ticks_per_second * elapsed)
            else:
                entry["cpu_percent_one_core"] = None
            previous_cpu[key] = (monotonic_ns, cpu[0])

        try:
            for fd in (proc / "fdinfo").iterdir():
                value = read(fd)
                if value and "drm-" in value:
                    entry["drm_fdinfo"][fd.name] = value

            for thread in (proc / "task").iterdir():
                entry["threads"][thread.name] = {
                    "comm": read(thread / "comm"),
                    "stat": read(thread / "stat"),
                }
        except OSError:
            pass

        result.append(entry)

    return result

parser = argparse.ArgumentParser(description="Sample DRM hardware and process telemetry")
parser.add_argument("--sysfs-root", default="/sys")
parser.add_argument("--proc-root", default="/proc")
parser.add_argument("--interval", type=float, default=0.25)
parser.add_argument("--max-samples", type=int)
args = parser.parse_args()
sample = 0
previous_cpu = {}

while args.max_samples is None or sample < args.max_samples:
    start = time.monotonic()
    monotonic_ns = time.monotonic_ns()

    record = {
        "sample": sample,
        "realtime_ns": time.time_ns(),
        "monotonic_ns": monotonic_ns,
        "devices": device_sample(args.sysfs_root),
    }

    if sample % 4 == 0:
        record["processes"] = process_sample(args.proc_root, monotonic_ns, previous_cpu)

    print(json.dumps(record), flush=True)

    sample += 1

    time.sleep(max(0, args.interval - (time.monotonic() - start)))
