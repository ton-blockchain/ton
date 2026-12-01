"""Check exit codes and error recovery when Fift reads a script from stdin."""

import subprocess
import sys


def run_fift(source: str, *flags: str) -> subprocess.CompletedProcess:
    return subprocess.run(
        [sys.argv[1], "-n", *flags], input=source, capture_output=True, text=True, timeout=10
    )


valid_source = "2 3 + .\n"
invalid_source = "unknown_demo_word\n" + valid_source

for flags in [("-s",), ("-s", "-")]:
    failed = run_fift(invalid_source, *flags)
    assert failed.returncode == 2, (flags, failed.returncode, failed.stdout, failed.stderr)
    assert failed.stdout == "", failed.stdout
    assert "unknown_demo_word" in failed.stderr, failed.stderr

valid = run_fift(valid_source, "-s")
assert valid.returncode == 0 and valid.stdout.strip() == "5", valid

interactive = run_fift(invalid_source, "-i", "-s")
assert interactive.returncode == 0 and interactive.stdout.split() == ["5", "ok"], interactive
assert "unknown_demo_word" in interactive.stderr, interactive.stderr
