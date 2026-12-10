import pathlib
import subprocess
import sys
import tempfile


def main():
    binary = pathlib.Path(sys.argv[1]).resolve()
    with tempfile.TemporaryDirectory() as workdir:
        for name, argument in (
            ("plain.fif", "arg with spaces"),
            ("\u043f\u0440\u043e\u0435\u043a\u0442.fif", "\u043f\u0440\u0438\u0432\u0435\u0442"),
            ("\u6771\u4eac wallet.fif", "\u6771\u4eac wallet"),
        ):
            pathlib.Path(workdir, name).write_bytes(b"$1 type cr\n")
            result = subprocess.run(
                [str(binary), "-n", "-s", name, argument],
                cwd=workdir,
                capture_output=True,
                check=False,
            )
            assert result.returncode == 0, (name, result.returncode, result.stderr)
            assert result.stdout.rstrip(b"\r\n") == argument.encode("utf-8"), (name, result.stdout)


if __name__ == "__main__":
    main()
