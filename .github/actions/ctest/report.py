"""Summarize CTest JUnit and the case timings from isolated TON runners."""

import json
import os
import statistics
import xml.etree.ElementTree as ET
from pathlib import Path

REPORT = Path("ctest-report")


def collect():
    suite = ET.parse(REPORT / "results.xml").getroot()
    tests = {}
    cases = {}
    for node in suite.iter("testcase"):
        name = node.attrib["name"]
        status = "passed"
        if node.find("failure") is not None or node.find("error") is not None:
            status = "failed"
        elif node.find("skipped") is not None or node.get("status") in ("disabled", "notrun"):
            status = "skipped"
        tests[name] = dict(seconds=float(node.get("time", 0)), status=status)
        timings = Path("test-work") / name / "case-times.tsv"
        if timings.exists() and status != "skipped":
            for line in timings.read_text().splitlines():
                case, seconds, outcome = line.split("\t")
                cases[f"{name}/{case}"] = dict(seconds=float(seconds), status=outcome)
    return dict(
        sha=os.getenv("GITHUB_SHA"),
        run_id=os.getenv("GITHUB_RUN_ID"),
        wall_seconds=float(suite.attrib["time"]),
        tests=tests,
        cases=cases,
    )


def table(current, history, kind, limit=None):
    print("| Test | Result | Seconds | Previous median | Change | Recent seconds (oldest first) |")
    print("| --- | --- | ---: | ---: | ---: | --- |")
    rows = sorted(current[kind].items(), key=lambda item: -item[1]["seconds"])
    for name, result in rows[:limit]:
        prior = [
            run[kind][name]["seconds"]
            for run in history
            if name in run[kind] and run[kind][name]["status"] == "passed"
        ]
        seconds = result["seconds"]
        baseline = statistics.median(prior) if prior else None
        median = f"{baseline:.2f}" if prior else "—"
        change = (
            f"{seconds / baseline - 1:+.1%}" if baseline and result["status"] == "passed" else "—"
        )
        trend = ", ".join(f"{value:.2f}" for value in prior) or "—"
        print(f"| `{name}` | {result['status']} | {seconds:.2f} | {median} | {change} | {trend} |")
    print()


def main():
    path = REPORT / "history.json"
    history = json.loads(path.read_text())[-9:] if path.exists() else []
    current = collect()
    print(f"## CTest completed in {current['wall_seconds']:.0f} seconds\n")
    if history:
        wall_median = statistics.median(run["wall_seconds"] for run in history)
        print(
            f"Median wall time across {len(history)} recent successful runs of this build "
            f"variant was {wall_median:.1f} seconds.\n"
        )
    else:
        print("No previous successful timings are available for this build variant.\n")
    table(current, history, "tests")
    if current["cases"]:
        print("### Slowest individual cases in isolated tests\n")
        table(current, history, "cases", limit=20)
    path.write_text(json.dumps([*history, current], indent=2) + "\n")


if __name__ == "__main__":
    main()
