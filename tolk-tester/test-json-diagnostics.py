"""Check Tolk's JSON response when the input file cannot be opened."""

import json
from pathlib import Path
import subprocess
import sys
import tempfile


with tempfile.TemporaryDirectory() as directory:
    missing_path = str(Path(directory) / "missing.tolk")
    command = [sys.argv[1], "--check-only"]
    structured = subprocess.run(
        [*command, "--json-errors", missing_path], capture_output=True, text=True, timeout=10
    )

    assert structured.returncode == 2 and not structured.stdout, structured
    assert structured.stderr.startswith("{"), structured.stderr
    response = json.loads(structured.stderr)
    assert response["status"] == "error", response
    [error] = response["errors"]
    assert "missing.tolk" in error["message"] and "range" not in error, error

    plain = subprocess.run([*command, missing_path], capture_output=True, text=True, timeout=10)
    assert plain.returncode == 2 and plain.stderr.startswith("fatal: "), plain
    assert "missing.tolk" in plain.stderr, plain.stderr
