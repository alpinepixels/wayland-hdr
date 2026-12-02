#!/usr/bin/env python3
# Copyright (C) 2026 Team Kodi
# SPDX-License-Identifier: GPL-2.0-or-later

"""Qualify explicitly selected Linux development-runtime binary add-ons."""

import argparse
import re
import subprocess
import sys
import tempfile
import unittest
import xml.etree.ElementTree as ET

from pathlib import Path


class QualificationError(Exception):
    pass


def require(condition, message):
    if not condition:
        raise QualificationError(message)


def version(value):
    require(
        bool(value and re.fullmatch(r"\d+(?:\.\d+)*", value)),
        f"Invalid API version: {value!r}",
    )

    parts = [int(part) for part in value.split(".")]

    while len(parts) > 1 and parts[-1] == 0:
        parts.pop()

    return tuple(parts)


def contained_file(root, path):
    try:
        resolved = path.resolve(strict=True)
    except (OSError, RuntimeError) as exc:
        raise QualificationError(
            f"Missing or unresolved file: {path}"
        ) from exc

    require(
        resolved.is_relative_to(root.resolve()),
        f"File escapes runtime directory: {path}",
    )

    require(resolved.is_file(), f"Not a regular file: {path}")

    return resolved


def read_manifest(root, path):
    path = contained_file(root, path)

    try:
        manifest = ET.parse(path).getroot()
    except (OSError, ET.ParseError) as exc:
        raise QualificationError(
            f"Invalid manifest: {path}: {exc}"
        ) from exc

    require(manifest.tag == "addon", f"Invalid manifest root: {path}")

    return manifest


def inspect_binary(binary):
    result = subprocess.run(
        ["ldd", str(binary)],
        capture_output=True,
        text=True,
    )

    output = result.stdout + result.stderr

    require(
        result.returncode == 0 and "not found" not in output,
        f"Unresolved runtime linkage: {binary}\n{output}",
    )

    result = subprocess.run(
        ["nm", "-D", "--defined-only", str(binary)],
        capture_output=True,
        text=True,
    )

    require(
        result.returncode == 0,
        f"Cannot inspect binary exports: {binary}",
    )

    symbols = {
        line.split()[-1]
        for line in result.stdout.splitlines()
        if line.strip()
    }

    for symbol in (
        "ADDON_Create",
        "ADDON_GetTypeVersion",
        "ADDON_GetTypeMinVersion",
    ):
        require(
            symbol in symbols,
            f"Missing required export: {symbol}",
        )

    print(f"  Runtime linkage: PASS")
    print(f"  Required exports: PASS")


def qualify(root, addon_id, inspector=inspect_binary):
    require(
        bool(re.fullmatch(r"[A-Za-z0-9_.-]+", addon_id))
        and addon_id not in (".", ".."),
        f"Invalid add-on ID: {addon_id}",
    )

    directory = root / addon_id

    require(
        not directory.is_symlink(),
        f"Add-on directory must not be a symlink: {directory}",
    )

    require(
        directory.is_dir(),
        f"Missing required add-on: {addon_id}",
    )

    manifest = read_manifest(
        directory, directory / "addon.xml"
    )

    require(
        manifest.get("id") == addon_id,
        f"Add-on manifest identity mismatch: {directory}",
    )

    print(f"{addon_id} version={manifest.get('version')}")

    libraries = set()

    for extension in manifest.findall("extension"):
        library = extension.get("library_linux")

        if library:
            libraries.add(
                contained_file(directory, directory / library)
            )

    require(
        bool(libraries),
        f"No declared Linux binary: {addon_id}",
    )

    dependencies = [
        dep
        for dep in manifest.findall("./requires/import")
        if dep.get("addon", "").startswith("kodi.binary.")
    ]

    require(
        bool(dependencies),
        f"No declared Kodi binary API dependencies: {addon_id}",
    )

    for dependency in dependencies:
        api_id = dependency.attrib["addon"]

        require(
            bool(re.fullmatch(r"kodi\.binary\.[A-Za-z0-9_.-]+", api_id)),
            f"Invalid API identity: {api_id}",
        )

        api_manifest = read_manifest(
            root, root / api_id / "addon.xml"
        )

        require(
            api_manifest.get("id") == api_id,
            f"Host API identity mismatch: {api_id}",
        )

        declared = dependency.get("version")
        minimum = dependency.get("minversion", declared)
        host = api_manifest.get("version")

        require(
            version(minimum) <= version(declared),
            f"Invalid minimum API version: {api_id}",
        )

        # This is a strict development SDK matching policy,
        # not a replacement for Kodi's runtime ABI negotiation.
        require(
            version(declared) == version(host),
            f"SDK version mismatch: {api_id}: "
            f"addon={declared}, host={host}",
        )

        print(f"  {api_id}: {host} PASS")

    for binary in sorted(libraries):
        print(f"  Binary: {binary}")
        inspector(binary)

    print(f"PASS: {addon_id}")


class ValidatorTests(unittest.TestCase):

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)

        self.root = Path(self.temp.name)
        self.addon_id = "test.binary"
        self.directory = self.root / self.addon_id
        self.directory.mkdir()

        self.manifest = self.directory / "addon.xml"
        self.binary = self.directory / "test.so"
        self.binary.write_bytes(b"test fixture")

        self.manifest.write_text(
            '<addon id="test.binary" version="1.0.0">'
            '<requires>'
            '<import addon="kodi.binary.test" '
            'version="2.0.0" minversion="1.0.0"/>'
            '</requires>'
            '<extension library_linux="test.so"/>'
            '</addon>'
        )

        api = self.root / "kodi.binary.test"
        api.mkdir()

        self.api_manifest = api / "addon.xml"
        self.api_manifest.write_text(
            '<addon id="kodi.binary.test" version="2.0.0"/>'
        )

    def run_validator(self):
        qualify(
            self.root,
            self.addon_id,
            inspector=lambda binary: None,
        )

    def test_complete_addon(self):
        self.run_validator()

    def test_missing_addon(self):
        with self.assertRaises(QualificationError):
            qualify(self.root, "missing.binary")

    def test_missing_manifest(self):
        self.manifest.unlink()

        with self.assertRaises(QualificationError):
            self.run_validator()

    def test_invalid_manifest(self):
        self.manifest.write_text("<invalid")

        with self.assertRaises(QualificationError):
            self.run_validator()

    def test_wrong_identity(self):
        self.manifest.write_text(
            self.manifest.read_text().replace(
                'id="test.binary"', 'id="wrong.binary"'
            )
        )

        with self.assertRaises(QualificationError):
            self.run_validator()

    def test_missing_binary(self):
        self.binary.unlink()

        with self.assertRaises(QualificationError):
            self.run_validator()

    def test_broken_symlink(self):
        self.binary.unlink()
        self.binary.symlink_to("missing.so")

        with self.assertRaises(QualificationError):
            self.run_validator()

    def test_external_symlink(self):
        external = self.root / "external.so"
        external.write_bytes(b"external fixture")

        self.binary.unlink()
        self.binary.symlink_to(external)

        with self.assertRaises(QualificationError):
            self.run_validator()

    def test_internal_symlink(self):
        real_binary = self.directory / "real.so"
        self.binary.rename(real_binary)
        self.binary.symlink_to("real.so")

        self.run_validator()

    def test_missing_host_api(self):
        self.api_manifest.unlink()

        with self.assertRaises(QualificationError):
            self.run_validator()

    def test_stale_sdk(self):
        self.api_manifest.write_text(
            '<addon id="kodi.binary.test" version="2.1.0"/>'
        )

        with self.assertRaises(QualificationError):
            self.run_validator()

    def test_binary_only_directory(self):
        target = self.root / "binary-only"
        target.mkdir()
        (target / "test.so").write_bytes(b"fixture")

        with self.assertRaises(QualificationError):
            qualify(self.root, "binary-only")

    def test_binary_directory_symlink(self):
        target = self.root / "linked.binary"
        target.symlink_to(self.directory)

        with self.assertRaises(QualificationError):
            qualify(self.root, "linked.binary")


def main():
    parser = argparse.ArgumentParser(description=__doc__)

    parser.add_argument("--root", type=Path)
    parser.add_argument("--self-test", action="store_true")
    parser.add_argument("addons", nargs="*")

    args = parser.parse_args()

    if args.self_test:
        suite = unittest.defaultTestLoader.loadTestsFromTestCase(
            ValidatorTests
        )
        result = unittest.TextTestRunner(verbosity=2).run(suite)

        return 0 if result.wasSuccessful() else 1

    if args.root is None or not args.addons:
        parser.error("--root and at least one add-on ID are required")

    try:
        root = args.root.resolve(strict=True)

        for addon in args.addons:
            qualify(root, addon)

    except (QualificationError, OSError, RuntimeError) as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        return 1

    print("BINARY ADDON RUNTIME QUALIFICATION: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
