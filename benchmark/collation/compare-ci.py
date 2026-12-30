#!/usr/bin/env python3
"""Compare two TON revisions on base-generated collation corpora."""

import argparse
import hashlib
import json
import math
import os
import re
import statistics
import subprocess
import tempfile
from collections.abc import Iterable, Iterator, Sequence
from dataclasses import asdict, dataclass, field
from pathlib import Path

REVISIONS = ("base", "head")
WORKLOADS = ("transfer", "jetton")
PREFIX = "COLLATION-VALIDATION-BENCH "
TableRow = tuple[str, str, str, str]
TABLE_HEADER: TableRow = ("Metric", "Base", "Head", "Change")


@dataclass(frozen=True)
class Profile:
    name: str
    metric: str
    mode: str
    validation_input: str = "collated"


PROFILES = (
    Profile("Collation", "collate_wall", "collate"),
    Profile("Validation (collated)", "validate_wall", "validate"),
    Profile("Validation (preloaded)", "validate_wall", "validate", "preloaded"),
)


@dataclass(frozen=True)
class Corpus:
    id: str
    state_root: str
    gas: int
    transactions: int
    global_version: int | None


@dataclass(frozen=True)
class Measurement:
    workload: str
    profile: str
    revision: str
    round: int
    median_ms: float
    peak_rss_kib: int


@dataclass
class Results:
    revisions: dict[str, str] = field(default_factory=dict)
    binary_bytes: dict[str, int] = field(default_factory=dict)
    corpora: dict[str, Corpus] = field(default_factory=dict)
    measurements: list[Measurement] = field(default_factory=list)
    failures: list[str] = field(default_factory=list)


class CorpusReadError(ValueError):
    """The benchmark could not load the shared corpus."""


def run(command: list[str | Path], log: Path) -> None:
    print(f"Running {log.name}", flush=True)
    with log.open("wb") as output:
        result = subprocess.run(command, stdout=output, stderr=subprocess.STDOUT)
    if result.returncode:
        error = f"{log.name} exited with status {result.returncode}"
        for record in records(log):
            if record.get("status") != "failed":
                continue
            if message := record.get("message"):
                error += f" ({message[:300]})"
            if record.get("phase") == "corpus" and record.get("direction") == "read":
                raise CorpusReadError(error)
            break
        raise ValueError(error)


def records(log: Path) -> Iterator[dict[str, str]]:
    with log.open(errors="replace") as stream:
        for line in stream:
            if line.startswith(PREFIX):
                yield dict(
                    token.split("=", 1) for token in line[len(PREFIX) :].split() if "=" in token
                )


def benchmark_config(output: Iterable[dict[str, str]]) -> dict[str, str]:
    configs = [row for row in output if row.get("phase") == "config" and row.get("status") == "ok"]
    if len(configs) != 1:
        raise ValueError("benchmark did not report exactly one configuration")
    return configs[0]


def read_corpus(path: Path, log: Path) -> Corpus:
    metadata = (path / "meta.json").read_bytes()
    manifest = json.loads(metadata)
    state_root = manifest["candidate"]["state_root_hash"]
    if not re.fullmatch(r"[0-9a-fA-F]{64}", state_root):
        raise ValueError("invalid successor state root in the corpus")
    global_version = benchmark_config(records(log)).get("global_version")
    return Corpus(
        id=hashlib.sha256(metadata).hexdigest(),
        state_root=state_root,
        gas=int(manifest["expected"]["gas_used"]),
        transactions=int(manifest["expected"]["transactions"]),
        global_version=int(global_version) if global_version is not None else None,
    )


def build(
    source: Path, build_dir: Path, log_dir: Path, revision: str, jobs: int
) -> tuple[Path, int]:
    run(
        [
            "cmake",
            "-S",
            source,
            "-B",
            build_dir,
            "-G",
            "Ninja",
            "-DCMAKE_BUILD_TYPE=Release",
            "-DTON_USE_JEMALLOC=ON",
            "-DCMAKE_CXX_FLAGS_RELEASE=-O3 -DNDEBUG",
        ],
        log_dir / f"{revision}-configure.log",
    )
    run(
        [
            "cmake",
            "--build",
            build_dir,
            "--parallel",
            str(jobs),
            "--target",
            "collation-validation-bench",
            "validator-engine",
        ],
        log_dir / f"{revision}-build.log",
    )
    return (
        build_dir / "benchmark/collation/collation-validation-bench",
        (build_dir / "validator-engine/validator-engine").stat().st_size,
    )


def measure(
    binary: Path,
    corpus_path: Path,
    corpus: Corpus,
    profile: Profile,
    log: Path,
    args: argparse.Namespace,
) -> tuple[float, int]:
    rss_file = log.with_suffix(".rss-kib")
    candidate_args = (
        ["--candidate-input", "raw"]
        if profile.mode == "validate" and corpus.global_version is not None
        else []
    )
    run(
        [
            "/usr/bin/time",
            "-f",
            "%M",
            "-o",
            rss_file,
            "--",
            binary,
            "--corpus-in",
            corpus_path,
            "--mode",
            profile.mode,
            "--validation-input",
            profile.validation_input,
            *candidate_args,
            "--verbose",
            "--threads",
            "1",
            "--warmup",
            str(args.warmup),
            "--iterations",
            str(args.iterations),
        ],
        log,
    )
    output = list(records(log))
    corpus_ids = [
        row.get("corpus_id")
        for row in output
        if row.get("phase") == "corpus"
        and row.get("direction") == "read"
        and row.get("status") == "ok"
    ]
    if corpus_ids != [corpus.id]:
        raise ValueError("benchmark did not confirm the shared corpus")
    config = benchmark_config(output)
    # Legacy binaries report neither a global version nor profile controls.
    expected_gv = str(corpus.global_version) if corpus.global_version is not None else None
    if config.get("global_version") != expected_gv:
        raise CorpusReadError("benchmark reported a different global version for the shared corpus")
    if expected_gv is not None and (
        config.get("signature_cache") != "0" or config.get("candidate_input") != "raw"
    ):
        raise ValueError("comparison requires raw candidate input and a disabled signature cache")
    if not any(row.get("phase") == "done" and row.get("status") == "ok" for row in output):
        raise ValueError("benchmark did not report successful completion")
    samples = [
        row
        for row in output
        if row.get("phase") == "sample"
        and row.get("mode") == profile.mode
        and row.get("validation_input", "collated") == profile.validation_input
    ]
    if [int(row["iteration"]) for row in samples] != list(range(args.iterations)):
        raise ValueError("benchmark reported an unexpected set of measured iterations")
    if profile.mode == "collate":
        for sample in samples:
            gas = int(sample["gas"])
            transactions = int(sample["transactions"])
            if gas != corpus.gas or transactions != corpus.transactions:
                raise ValueError(
                    f"measured collation used {gas} gas and {transactions} transactions "
                    f"(expected {corpus.gas} and {corpus.transactions})"
                )
    summaries = [
        row
        for row in output
        if row.get("phase") == "summary"
        and row.get("mode") == profile.mode
        and row.get("metric") == profile.metric
        and row.get("validation_input", "collated") == profile.validation_input
    ]
    if len(summaries) != 1:
        raise ValueError("benchmark did not report exactly one expected timing summary")
    median_ms = float(summaries[0]["median_ms"])
    rss_kib = int(rss_file.read_text())
    if not math.isfinite(median_ms) or median_ms <= 0 or rss_kib <= 0:
        raise ValueError("benchmark returned an invalid duration or peak RSS")
    return median_ms, rss_kib


def compare(
    binaries: dict[str, Path], work: Path, logs: Path, args: argparse.Namespace, results: Results
) -> None:
    for workload_index, workload in enumerate(WORKLOADS):
        corpus_path = work / workload
        corpus_log = logs / f"{workload}-corpus.log"
        try:
            run(
                [
                    binaries["base"],
                    "--corpus-out",
                    corpus_path,
                    "--mode",
                    "validate",
                    "--workload",
                    workload,
                    "--accounts",
                    str(args.accounts),
                    "--transfers",
                    str(args.transfers),
                    "--threads",
                    "1",
                    "--warmup",
                    "0",
                    "--iterations",
                    "1",
                ],
                corpus_log,
            )
            corpus = read_corpus(corpus_path, corpus_log)
        except (OSError, ValueError, KeyError, TypeError) as error:
            results.failures.append(f"{workload} corpus: {error}")
            continue
        results.corpora[workload] = corpus

        corpus_rejected: set[str] = set()
        for profile_index, profile in enumerate(PROFILES):
            for index in range(args.rounds):
                order = (
                    REVISIONS
                    if (workload_index + profile_index + index) % 2 == 0
                    else REVISIONS[::-1]
                )
                for revision in order:
                    if revision in corpus_rejected:
                        continue
                    log = (
                        logs
                        / f"{workload}-{profile.mode}-{profile.validation_input}-{index + 1}-{revision}.log"
                    )
                    try:
                        median_ms, rss_kib = measure(
                            binaries[revision], corpus_path, corpus, profile, log, args
                        )
                    except CorpusReadError as error:
                        corpus_rejected.add(revision)
                        results.failures.append(
                            f"{workload} {revision}: shared corpus rejected. {error}. "
                            "Both revisions must support the same corpus format and global version."
                        )
                        continue
                    except (OSError, ValueError, KeyError) as error:
                        results.failures.append(f"{log.name}: {error}")
                        continue
                    results.measurements.append(
                        Measurement(workload, profile.name, revision, index + 1, median_ms, rss_kib)
                    )


def metric_row(name: str, values: Sequence[float | None], divisor: int, unit: str) -> TableRow:
    base, head = values
    formatted = [
        f"{value / divisor:,.2f} {unit}" if value is not None else "Unavailable" for value in values
    ]
    change = "—"
    if base is not None and head is not None:
        delta = 100 * (head - base) / base
        marker = "🔴 " if delta >= 5 else "🟢 " if delta <= -5 else ""
        change = f"{marker}{delta:+.1f}%"
    return name, formatted[0], formatted[1], change


def render(results: Results, args: argparse.Namespace, *, console: bool = False) -> str:
    lines: list[str | TableRow] = ["## Validator performance", ""]
    if len(results.revisions) == 2:
        lines += [f"Base `{results.revisions['base']}` · Head `{results.revisions['head']}`", ""]
    lines += [
        f"{args.accounts:,} accounts and {args.transfers} transfers per workload. "
        f"{args.rounds} fresh processes per revision and profile, with {args.warmup} warmups "
        f"and {args.iterations} measured iterations per process.",
        "",
        "Wall time is the median of process medians. Peak RSS is the largest whole-process peak. "
        "Changes of 5% or more are highlighted for review.",
        "",
        TABLE_HEADER,
        metric_row(
            "Release validator-engine size",
            [results.binary_bytes.get(r) for r in REVISIONS],
            2**20,
            "MiB",
        ),
    ]
    for workload, corpus in results.corpora.items():
        lines += ["", f"### {workload.capitalize()}", ""]
        if corpus.global_version is not None:
            lines += [
                f"Corpus global version {corpus.global_version}. "
                "The comparison requires raw candidate BoCs and a disabled signature cache.",
                "",
            ]
        lines.append(TABLE_HEADER)
        collation_pass: list[bool] = []
        for profile in PROFILES:
            samples = [
                [
                    m
                    for m in results.measurements
                    if (m.workload, m.profile, m.revision) == (workload, profile.name, r)
                ]
                for r in REVISIONS
            ]
            complete = [len(runs) == args.rounds for runs in samples]
            times = [
                statistics.median(m.median_ms for m in runs) if ok else None
                for runs, ok in zip(samples, complete)
            ]
            memory = [
                max(m.peak_rss_kib for m in runs) if ok else None
                for runs, ok in zip(samples, complete)
            ]
            lines += [
                metric_row(f"{profile.name} wall time", times, 1, "ms"),
                metric_row(f"{profile.name} peak RSS", memory, 2**10, "MiB"),
            ]
            if profile.mode == "collate":
                collation_pass = complete
        roots = ["Match" if ok else "Unverified" for ok in collation_pass]
        gas = [f"{corpus.gas:,}" if ok else "Unverified" for ok in collation_pass]
        txs = [f"{corpus.transactions:,}" if ok else "Unverified" for ok in collation_pass]
        agreement = "🟢 Identical" if all(collation_pass) else "—"
        lines += [
            ("Successor state root", roots[0], roots[1], agreement),
            ("Gas used", gas[0], gas[1], agreement),
            ("Transactions", txs[0], txs[1], agreement),
        ]
    if results.failures:
        lines += [
            "",
            "### Failed checks",
            "",
            *[f"- {error}" for error in results.failures],
        ]
    lines += ["", "See the validator performance artifact for per-process results and logs.", ""]
    # Use the same column positions in every section of the plain-text job log.
    rows = [line for line in lines if isinstance(line, tuple)]
    widths = [max(map(len, column)) for column in zip(*rows)]
    output = []
    for line in lines:
        if isinstance(line, str):
            output.append(line.lstrip("# ") if console else line)
        elif console:
            metric, base, head, change = line
            output.append(f"{metric:<{widths[0]}}  {base:>{widths[1]}}  {head:>{widths[2]}}  {change}")
            if line == TABLE_HEADER:
                output.append("  ".join("-" * width for width in widths))
        else:
            output.append("| " + " | ".join(line) + " |")
            if line == TABLE_HEADER:
                output.append("| --- | ---: | ---: | ---: |")
    return "\n".join(output)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--base-source", type=Path, required=True, help="base checkout with submodules"
    )
    parser.add_argument(
        "--head-source", type=Path, required=True, help="head checkout with submodules"
    )
    parser.add_argument(
        "--output", type=Path, required=True, help="new output directory for the report and logs"
    )
    parser.add_argument("--accounts", type=int, default=100_000)
    parser.add_argument("--transfers", type=int, default=128)
    parser.add_argument("--rounds", type=int, default=3)
    parser.add_argument("--warmup", type=int, default=2)
    parser.add_argument("--iterations", type=int, default=5)
    parser.add_argument("--build-jobs", type=int, default=min(os.cpu_count() or 1, 8))
    args = parser.parse_args()
    if not 1 <= args.transfers <= 499 or args.accounts < 4 * args.transfers + 1:
        parser.error("transfers must be 1–499 and accounts must be at least 4 * transfers + 1")
    if min(args.rounds, args.iterations, args.build_jobs) < 1 or args.warmup < 0:
        parser.error(
            "rounds, iterations and build jobs must be positive, and warmup must be nonnegative"
        )

    output = args.output.resolve()
    output.mkdir(parents=True)
    logs = output / "logs"
    logs.mkdir()
    results = Results()
    try:
        with tempfile.TemporaryDirectory(prefix="ton-validator-perf-", dir=output.parent) as temp:
            work = Path(temp)
            sources = {"base": args.base_source.resolve(), "head": args.head_source.resolve()}
            for revision, source in sources.items():
                results.revisions[revision] = subprocess.check_output(
                    ["git", "-C", source, "rev-parse", "--verify", "HEAD"], text=True
                ).strip()
            binaries: dict[str, Path] = {}
            for revision, source in sources.items():
                checkout = source
                build_dir = work / revision
                if os.environ.get("CCACHE_BASEDIR"):
                    # Give ccache identical relative source and build paths for both revisions.
                    build_dir.mkdir()
                    checkout = build_dir / "src"
                    checkout.symlink_to(source, target_is_directory=True)
                    build_dir = build_dir / "build"
                binaries[revision], results.binary_bytes[revision] = build(
                    checkout, build_dir, logs, revision, args.build_jobs
                )
            compare(binaries, work, logs, args, results)
    except (OSError, subprocess.CalledProcessError, ValueError) as error:
        results.failures.append(str(error))

    report = render(results, args)
    (output / "report.md").write_text(report, encoding="utf-8")
    workload_config = {
        key: getattr(args, key)
        for key in ("accounts", "transfers", "rounds", "warmup", "iterations")
    }
    (output / "results.json").write_text(
        json.dumps({"config": workload_config, **asdict(results)}, indent=2) + "\n"
    )
    if summary := os.environ.get("GITHUB_STEP_SUMMARY"):
        with open(summary, "a", encoding="utf-8") as stream:
            stream.write(report)
    print(render(results, args, console=True))
    return 1 if results.failures else 0


if __name__ == "__main__":
    raise SystemExit(main())
