"""Run the repository suite on a hosted Linux runner with all fixtures present."""

import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

MIN_TESTS = 644


def run_suite(script: str, work: Path) -> None:
    # The storage tests only stat a block node. Their mount and flush commands
    # are fakes. Never replace a runner device or run the tests as root.
    node = Path("/dev/sdz")
    created = not any(p.is_block_device() for p in Path("/dev").glob("sd?"))
    if created:
        if os.getenv("GITHUB_ACTIONS") != "true":
            sys.exit("Missing block fixture outside GitHub Actions")
        subprocess.run(["sudo", "-n", "mknod", "-m", "000", node, "b", "0", "0"], check=True)
    try:
        result = subprocess.run(
            ["sh", script], env=dict(os.environ, SP16_WORK_DIR=str(work)),
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
        )
    finally:
        if created:
            subprocess.run(["sudo", "-n", "unlink", node], check=True)

    print(result.stdout, end="")
    if result.returncode:
        sys.exit(f"::error::Repository suite exited with {result.returncode}")
    # unittest also exits zero for skips (including skipped setUpClass).
    # Accept the plain OK footer only, and let discovery grow beyond the floor.
    match = re.search(r"^Ran (\d+) tests in .+\n\nOK\s*\Z", result.stdout, re.MULTILINE)
    if not match or int(match[1]) < MIN_TESTS:
        sys.exit(f"::error::Expected at least {MIN_TESTS} tests and no skips")
    if "GITHUB_STEP_SUMMARY" in os.environ:
        with open(os.environ["GITHUB_STEP_SUMMARY"], "a", encoding="utf-8") as out:
            print(f"**{match[1]} repository tests passed, 0 skipped.**", file=out)


def main() -> None:
    if os.geteuid() == 0:
        sys.exit("::error::The storage tests require an unprivileged runner")
    with tempfile.TemporaryDirectory(prefix="kernel-tests-") as directory:
        work = Path(directory)
        # Reuse the pinned tarball, verify and patch it via the kernel builder.
        # Test DTBs must never overwrite the artifacts under certification.
        subprocess.run(
            ["sh", "kernel/build.sh", "--dtb-only"], check=True,
            env=dict(os.environ, WORK_DIR=directory, CACHE_DIR=str(Path.cwd() / "work/cache"),
                     OUT_DIR=str(work / "out"), SP16_SDMA_FW="none"),
        )
        run_suite(sys.argv[1], work)


if __name__ == "__main__":
    main()
