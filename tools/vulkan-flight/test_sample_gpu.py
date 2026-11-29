import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


SCRIPT = Path(__file__).with_name("sample-gpu.py")


class GpuSamplerTests(unittest.TestCase):
    def test_sample_keeps_exact_pci_identity_and_monotonic_timestamp(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            sys_root = root / "sys"
            proc_root = root / "proc"
            device = sys_root / "bus/pci/devices/0000:03:00.0"
            device.mkdir(parents=True)
            (sys_root / "class/drm/card0").mkdir(parents=True)
            (sys_root / "class/drm/card0/device").symlink_to(device)
            (device / "gpu_busy_percent").write_text("37\n")
            (device / "vendor").write_text("0x1002\n")
            (device / "device").write_text("0x747e\n")
            process = proc_root / "123"
            process.mkdir(parents=True)
            (process / "comm").write_text("kodi.bin\n")
            # Linux /proc stat fields 14, 15 and 22 are utime, stime and starttime.
            fields = ["S"] + ["0"] * 21
            fields[11] = "50"
            fields[12] = "10"
            fields[19] = "987"
            (process / "stat").write_text(f"123 (kodi.bin) {' '.join(fields)}\n")
            (process / "status").write_text("Name:\tkodi.bin\n")
            (process / "fdinfo").mkdir()
            (process / "task/123").mkdir(parents=True)
            (process / "task/123/comm").write_text("kodi.bin\n")
            (process / "task/123/stat").write_text(f"123 (kodi.bin) {' '.join(fields)}\n")

            result = subprocess.run(
                [sys.executable, str(SCRIPT), "--sysfs-root", str(sys_root),
                 "--proc-root", str(proc_root), "--interval", "0", "--max-samples", "1"],
                check=True, capture_output=True, text=True)
            record = json.loads(result.stdout)
            self.assertGreater(record["monotonic_ns"], 0)
            self.assertEqual(record["devices"]["card0"]["pci_device"], "0000:03:00.0")
            self.assertEqual(record["devices"]["card0"]["vendor"], "0x1002")
            self.assertEqual(record["devices"]["card0"]["gpu_busy_percent"], "37")
            self.assertEqual(record["processes"][0]["pid"], 123)
            self.assertEqual(record["processes"][0]["cpu_ticks_total"], 60)
            self.assertIsNone(record["processes"][0]["cpu_percent_one_core"])


if __name__ == "__main__":
    unittest.main()
