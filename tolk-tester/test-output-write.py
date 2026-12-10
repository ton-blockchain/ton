"""Verify the Tolk CLI reports errors writing compiled artifacts."""

import json
import os
from pathlib import Path
import resource
import signal
import subprocess
import sys
import tempfile


def deny_file_writes() -> None:
    """Make writes to regular files return EFBIG in the child process."""
    signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
    resource.setrlimit(resource.RLIMIT_FSIZE, (0, 0))


def main() -> None:
    """Compile the same source with and without a file size limit."""
    tolk, stdlib = sys.argv[1:]
    env = dict(os.environ, TOLK_STDLIB=stdlib)
    args = [
        tolk, "--json-errors", "--no-compiled-boc", "--no-contract-abi",
        "--no-symbol-types", "-o",
    ]
    with tempfile.TemporaryDirectory() as tmp:
        directory = Path(tmp)
        (directory / "main.tolk").write_text(
            "fun main(): int { return 7; }\n", encoding="utf-8"
        )
        success = subprocess.run(
            [*args, "normal.fif", "main.tolk"],
            cwd=directory, env=env, capture_output=True, text=True, check=True,
        )
        assert json.loads(success.stderr) == {"status": "ok"}, success.stderr
        assert (directory / "normal.fif").stat().st_size > 0

        failure = subprocess.run(
            [*args, "limited.fif", "main.tolk"],
            cwd=directory, env=env, capture_output=True, text=True, check=False,
            preexec_fn=deny_file_writes, restore_signals=False,
        )
        assert failure.returncode == 2, (failure.returncode, failure.stderr)
        assert "Failed to write output file limited.fif" in failure.stderr, failure.stderr
        assert '{"status":"ok"}' not in failure.stderr, failure.stderr

        stdout_args = [tolk, "--json-errors", "main.tolk"]
        success = subprocess.run(
            stdout_args, cwd=directory, env=env, capture_output=True,
            text=True, check=True,
        )
        assert success.stdout, "Expected Fift output on stdout"
        assert json.loads(success.stderr) == {"status": "ok"}, success.stderr

        with (directory / "stdout.fif").open("wb") as stream:
            failure = subprocess.run(
                stdout_args, cwd=directory, env=env, stdout=stream,
                stderr=subprocess.PIPE, text=True, check=False,
                preexec_fn=deny_file_writes, restore_signals=False,
            )
        assert failure.returncode == 2, (failure.returncode, failure.stderr)
        assert "Failed to write compiler output to stdout" in failure.stderr, failure.stderr
        assert '{"status":"ok"}' not in failure.stderr, failure.stderr


if __name__ == "__main__":
    main()
