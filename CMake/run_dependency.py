"""Keep successful dependency commands quiet and retain the output of failed ones."""

import subprocess
import sys
import tempfile
from pathlib import Path


def main(log_dir, command):
    log_dir.mkdir(parents=True, exist_ok=True)
    cwd = Path.cwd()
    prefix = f"{cwd.name}-{Path(command[0]).name}-"
    with tempfile.NamedTemporaryFile(
        dir=log_dir, prefix=prefix, suffix=".log", delete=False
    ) as log:
        path = Path(log.name)
        try:
            # Recursive make may inherit jobserver file descriptors from the parent build.
            status = subprocess.run(
                command, stdout=log, stderr=subprocess.STDOUT, close_fds=False
            ).returncode
        except OSError as error:
            log.write(f"{error}\n".encode())
            status = 1

    if status == 0:
        path.unlink()
        return 0

    print(
        f"{command[0]} failed in {cwd} (exit {status}). Full log: {path}",
        file=sys.stderr,
        flush=True,
    )
    with path.open("rb") as log:
        # Parallel builds can emit megabytes even when a single command fails.
        log.seek(max(0, path.stat().st_size - 16 * 1024))
        sys.stderr.buffer.write(log.read())
    return 128 - status if status < 0 else status


if __name__ == "__main__":
    sys.exit(main(Path(sys.argv[1]), sys.argv[2:]))
