"""Check Tolk source loading from a directory with a non-ASCII name."""

import json
from pathlib import Path
import subprocess
import sys
import tempfile


with tempfile.TemporaryDirectory() as directory:
    project = Path(directory) / "проект-東京"
    project.mkdir()
    (project / "main.tolk").write_text(
        'import "helper.tolk"\nfun main(): int { return helperValue(); }\n',
        encoding="utf-8",
    )
    (project / "helper.tolk").write_text(
        "fun helperValue(): int { return 7; }\n", encoding="utf-8"
    )
    result = subprocess.run(
        [sys.argv[1], "--check-only", "--json-errors", "main.tolk"],
        cwd=project, capture_output=True, encoding="utf-8", timeout=10,
    )
    assert result.returncode == 0, (result.returncode, result.stderr)
    assert json.loads(result.stderr) == {"status": "ok"}, result.stderr
