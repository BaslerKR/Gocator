"""Build and test Gocator standalone core without the Playground adapter or plugin."""

from __future__ import annotations

import argparse
import os
from pathlib import Path
import subprocess
import sys
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[2]
SOURCE_DIR = ROOT / "C++"
DEFAULT_BUILD_DIR = ROOT / "build" / "core"

EXPECTED_TESTS = {
    "GocatorOutputPreparationTests",
    "GocatorSelectionTests",
    "GocatorConnectionStateTests",
}


def run(command: list[str], *, cwd: Path = ROOT, env: dict[str, str] | None = None,
        log_path: Path | None = None) -> None:
    print("+", *command, flush=True)
    if log_path is None:
        subprocess.run(command, cwd=cwd, env=env, check=True)
        return
    log_path.parent.mkdir(parents=True, exist_ok=True)
    result = subprocess.run(
        command,
        cwd=cwd,
        env=env,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
    )
    output = result.stdout or b""
    log_path.write_bytes(output)
    sys.stdout.buffer.write(output)
    sys.stdout.flush()
    if result.returncode != 0:
        raise SystemExit(result.returncode)


def read_cmake_cache(build_dir: Path) -> dict[str, str]:
    cache: dict[str, str] = {}
    for line in (build_dir / "CMakeCache.txt").read_text(encoding="utf-8").splitlines():
        if line and not line.startswith(("#", "//")) and "=" in line:
            key, value = line.split("=", 1)
            cache[key.split(":", 1)[0]] = value
    return cache


def check_configuration(build_dir: Path) -> None:
    cache = read_cmake_cache(build_dir)
    required = {
        "CMAKE_BUILD_TYPE": "Release",
        "GOCATOR_BUILD_TESTS": "ON",
        "GOCATOR_BUILD_PLAYGROUND_ADAPTER": "OFF",
        "GOCATOR_BUILD_PLAYGROUND_PLUGIN": "OFF",
    }
    for key, expected in required.items():
        actual = cache.get(key)
        if actual != expected:
            raise SystemExit(
                f"Unexpected CMake cache entry: {key}={actual!r}, expected {expected!r}"
            )


def check_results(report: Path, expected_tests: set[str]) -> None:
    cases = list(ET.parse(report).iter("testcase"))
    names = {case.get("name") for case in cases}
    if names != expected_tests:
        raise SystemExit(
            "Core test roster mismatch: "
            f"missing={sorted(expected_tests - names)} extra={sorted(names - expected_tests)}"
        )
    if len(cases) != len(names) or None in names:
        raise SystemExit("Core test results contain duplicate or unnamed test cases")
    for case in cases:
        if any(case.find(tag) is not None for tag in ("skipped", "failure", "error")):
            raise SystemExit(f"Core test did not pass: {case.get('name')}")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, default=DEFAULT_BUILD_DIR)
    parser.add_argument("--qt-prefix", default=os.environ.get("CMAKE_PREFIX_PATH", ""))
    args = parser.parse_args()

    build_dir = args.build_dir.resolve()
    configure = [
        "cmake",
        "-S",
        str(SOURCE_DIR),
        "-B",
        str(build_dir),
        "-G",
        "Ninja",
        "-DCMAKE_BUILD_TYPE=Release",
        "-DGOCATOR_BUILD_TESTS=ON",
        "-DGOCATOR_BUILD_PLAYGROUND_ADAPTER=OFF",
        "-DGOCATOR_BUILD_PLAYGROUND_PLUGIN=OFF",
    ]
    if args.qt_prefix:
        configure.append(f"-DCMAKE_PREFIX_PATH={args.qt_prefix}")

    run(configure)
    check_configuration(build_dir)
    run(["cmake", "--build", str(build_dir), "--parallel"])

    report = build_dir / "ctest-junit.xml"
    log = build_dir / "ctest.log"
    test_env = dict(os.environ)
    test_env["QT_QPA_PLATFORM"] = "offscreen"
    run(
        [
            "ctest",
            "--test-dir",
            str(build_dir),
            "--no-tests=error",
            "--output-on-failure",
            "--output-junit",
            str(report),
        ],
        env=test_env,
        log_path=log,
    )

    check_results(report, EXPECTED_TESTS)
    print(f"Verified {len(EXPECTED_TESTS)} Gocator core tests passed.", flush=True)


if __name__ == "__main__":
    main()
