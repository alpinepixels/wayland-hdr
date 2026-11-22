#!/usr/bin/env python3
"""Create a per-process implicit-layer overlay that preserves existing layers."""

import hashlib
import json
import shutil
import sys
from pathlib import Path


if len(sys.argv) != 4:
    raise SystemExit("usage: prepare-implicit-layers.py OUTPUT_DIR PRIVATE_MANIFEST DIRS")

output = Path(sys.argv[1])
private_manifest = Path(sys.argv[2]).resolve()
directories = [Path(item) for item in sys.argv[3].split(":") if item]
output.mkdir(parents=True, exist_ok=True)

seen_names = set()
copied = 0
skipped_frog = 0

for directory in directories:
    if not directory.is_dir():
        continue
    for source in sorted(directory.glob("*.json")):
        try:
            document = json.loads(source.read_text())
        except (OSError, json.JSONDecodeError):
            # Keep invalid manifests visible to the loader, which reports the
            # same parse failure it would have reported in the original path.
            name = ""
        else:
            if not isinstance(document, dict):
                document = None
                name = ""
            else:
                layer = document.get("layer", {})
                name = layer.get("name", "") if isinstance(layer, dict) else ""
                if not isinstance(name, str):
                    name = ""
                if name == "VK_LAYER_FROG_gamescope_wsi" or name.startswith(
                    "VK_LAYER_FROG_gamescope_wsi_"
                ):
                    skipped_frog += 1
                    continue
                if name and name in seen_names:
                    continue
                if name:
                    seen_names.add(name)
                library = layer.get("library_path") if isinstance(layer, dict) else None
                if isinstance(library, str) and library:
                    manifest_directory = source.resolve().parent
                    if "$ORIGIN" in library:
                        layer["library_path"] = library.replace("$ORIGIN", str(manifest_directory))
                    else:
                        library_path = Path(library)
                        if not library_path.is_absolute() and "/" in library:
                            layer["library_path"] = str((manifest_directory / library_path).resolve())

        digest = hashlib.sha256(str(source.resolve()).encode()).hexdigest()[:12]
        destination = output / f"{copied:04d}-{digest}-{source.name}"
        if name and document is not None:
            destination.write_text(json.dumps(document, indent=2) + "\n")
        else:
            shutil.copyfile(source, destination)
        copied += 1

private = json.loads(private_manifest.read_text())
private_name = private["layer"]["name"]
if private_name in seen_names:
    raise SystemExit(f"private FROG layer conflicts with retained manifest: {private_name}")
shutil.copyfile(private_manifest, output / private_manifest.name)

print(
    f"Vulkan implicit layer overlay: retained {copied} manifests, "
    f"excluded {skipped_frog} existing FROG manifest(s), added {private_name}"
)
