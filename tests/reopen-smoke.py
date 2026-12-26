"""Check that a clean shutdown preserves a useful read cache across processes."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def run(program: Path, directory: str, option: str, marker: str) -> None:
    result = subprocess.run(
        [program, option], cwd=directory, stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT, text=True, errors="replace", timeout=25
    )
    print(result.stdout)
    if result.returncode or marker not in result.stdout:
        raise SystemExit(f"{option}: required success marker missing or exit {result.returncode}")


program = Path(sys.argv[1]).resolve()
with tempfile.TemporaryDirectory(prefix="starleap-attach-error-", dir=os.getcwd()) as fixture:
    (Path(fixture) / "cache.slc-fixture").mkdir()
    result = subprocess.run(
        [program, "--create"], cwd=fixture, stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT, text=True, errors="replace", timeout=25
    )
    if (not result.returncode or result.returncode == 0xC0000005
            or "Error: Unable to start cache" not in result.stdout):
        raise SystemExit(f"cache open failure did not stop cleanly: {result.returncode}\n{result.stdout}")
    print("PASS: failed cache initialization stopped cleanly.")

with tempfile.TemporaryDirectory(prefix="starleap-reopen-", dir=os.getcwd()) as fixture:
    run(program, fixture, "--create", "PASS: fixture populated.")
    run(program, fixture, "--reload", "PASS: first read after process restart hit the retained cache.")
    run(program, fixture, "--reattach", "PASS: first read after process restart hit the retained cache.")
