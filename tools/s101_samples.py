#!/usr/bin/env python3
"""Prepare the IHO's sample S-101 charts and report what happens to each.

Usage: tools/s101_samples.py fetch DIRECTORY
       tools/s101_samples.py check DIRECTORY CHARTPLOTTER CACHE [REPORT.md]

CACHE has the prepared portrayal catalogue (chartplotter --prepare-catalogue).
The IHO repositories have no licence, so do not commit, package or publish
their charts. They are test data and not for navigation.
"""
import os
import re
import shutil
import sqlite3
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

SOURCES = {
    "S-101-Test-Datasets": ("6fbc77360695ba75db9b460b604cb865caaaa8f4",
                            ["S-101_Test_DataSets/cells", "S-164/TestDataSets"]),
    "S-101-Documentation-and-FC": ("d0dcb87064bd3fefaaa13f93eb994bb5c93e8a8c",
                                   ["Load_Unload_Strategy Sub Group/Test_Data_Sets/France"]),
}
CELLS = "S-101-Test-Datasets/S-101_Test_DataSets/cells"
FRANCE = "S-101-Documentation-and-FC/Load_Unload_Strategy Sub Group/Test_Data_Sets/France"
S164 = "S-101-Test-Datasets/S-164/TestDataSets"

# Title, directory, names, charts that must open, and whether the portrayal
# rules must accept everything in them. The later cells have wrong record
# counts in their headers. Two charts of S-164 have values that a rule refuses.
SETS = [
    ("Edition 2.0 test cells", CELLS, r"DS00([01]\d|2[0-3])\.000$", 23, True),
    ("French charts of edition 1.1", FRANCE, r"\.000$", 8, True),
    ("S-164 charts of edition 1.1", S164, r"\.000$", 26, False),
    ("Generated cells of edition 1.0", CELLS, r"DS00(2[4-9]|3\d)\.000$", 0, False),
]

# Exchange sets loaded one after the other into one cache, like a chart table
# over several weeks. Each step lists the editions in use afterwards. The
# files of "Corrupt Update" are the good ones. Only a signature check, which
# the chartplotter does not have, could refuse them.
SEQUENCE = [
    ("2.1.1 Power Up", {"10100AA_X01SW": "1.0", "10100AA_X0000": "2.0"}),
    ("2.2.3 Loading of Invalid Sequence/001", {"10100AA_X01SW": "1.1"}),
    ("2.2.3 Loading of Invalid Sequence/003", {"10100AA_X01SW": "1.1"}),
    ("2.2.3 Loading of Invalid Sequence/002", {"10100AA_X01SW": "1.2"}),
    ("2.2.5 Old Update", {"10100AA_X01SW": "1.2"}),
    ("2.2.1 Corrupt Update", {"10100AA_X01SW": "1.5"}),
    ("2.2.6 Re-issue", {"10100AA_X01SW": "1.5"}),
    ("2.2.7 Cancellation", {"10100AA_X01SW": "1.5", "10100AA_X0000": None}),
]
COUNTS = re.compile(r"mapped (\d+) points and (\d+) soundings \((\d+) unsupported points, (\d+) rule errors, (\d+) missing symbols\)")


def fetch(directory):
    for name, (commit, paths) in SOURCES.items():
        target = directory / name
        if target.is_dir():
            continue
        partial = directory / (name + ".partial")
        shutil.rmtree(partial, ignore_errors=True)
        partial.mkdir(parents=True)

        def git(*arguments):
            subprocess.run(["git", "-C", str(partial), *arguments], check=True)

        git("init", "-q")
        git("remote", "add", "origin", f"https://github.com/iho-ohi/{name}.git")
        git("sparse-checkout", "set", "--no-cone", *(f"/{path}/" for path in paths))
        git("fetch", "-q", "--depth", "1", "--filter=blob:none", "origin", commit)
        git("checkout", "-q", "FETCH_HEAD")
        shutil.rmtree(partial / ".git")
        partial.rename(target)


def prepare(program, cache, chart):
    run = subprocess.run([program, "--offline", "--prepare-only", "--cache-dir", str(cache), str(chart)],
                         capture_output=True, text=True, errors="replace", timeout=300)
    return run.returncode, run.stdout + run.stderr


def new_cache(root, prepared):
    cache = Path(tempfile.mkdtemp(dir=root))
    shutil.copytree(prepared / "portrayal", cache / "portrayal")
    return cache


def charts_in_use(cache):
    """Cell, edition.update, issue date and warning of each chart."""
    path = cache / "chart-inventory.sqlite"
    if not path.is_file():
        return {}
    with sqlite3.connect(path) as database:
        rows = database.execute("SELECT r.cell, r.edition, r.update_no, r.issue_date, r.detail FROM head h "
                                "JOIN revision r ON r.id = h.active ORDER BY r.cell")
        return {cell: (f"{edition}.{update}", issued, detail) for cell, edition, update, issued, detail in rows}


def problems(log):
    keep = re.compile(r"cannot|failed|damaged|encrypted|cancelled|missing\.|geometry rule|rule error in|unsupported:", re.IGNORECASE)
    return [line for line in log.splitlines() if keep.search(line) and not COUNTS.search(line)]


class Report:
    def __init__(self):
        self.lines = []
        self.failures = []

    def table(self, title, header):
        self.lines += ["", f"### {title}", "", "| " + " | ".join(header) + " |", "|" + " --- |" * len(header)]

    def row(self, *cells):
        self.lines.append("| " + " | ".join(str(cell).replace("|", "\\|") for cell in cells) + " |")

    def expect(self, condition, message):
        if not condition:
            self.failures.append(message)


def check_charts(report, pool, title, root, charts, run, expected, clean):
    """Prepare each chart alone."""
    report.table(title, ["Chart", "Edition", "Issued", "Points", "Soundings", "Unsupported", "Rule errors", "Missing symbols", "Notes"])
    opened = rejected = warned = 0
    for chart, (code, log, charts_found) in zip(charts, pool.map(run, charts)):
        name = str(chart.relative_to(root))
        counts = [sum(int(match[index]) for match in COUNTS.findall(log)) for index in range(5)]
        state = next(iter(charts_found.values()), None)
        found = problems(log)
        notes = ([state[2]] if state and state[2] else []) + found
        opened += state is not None
        rejected += state is None
        warned += bool(state and state[2])
        report.row(name, *(state[:2] if state else ("rejected", "")), *counts, "<br>".join(notes[:6]))
        report.expect(not (code and state), f"{name}: the chartplotter failed with code {code}")
        if clean:
            report.expect(not any(counts[2:]) and not found, f"{name}: not everything in it was drawn. {' '.join(found)}")
    report.expect(opened == expected, f"{title}: {opened} charts opened, expected {expected}")
    report.lines += ["", f"{opened} opened, {warned} of them with a warning. {rejected} rejected."]


def check_sequence(report, program, root, cache):
    report.table("S-164 updates in one cache", ["Exchange set", "Charts in use", "Notes"])
    for name, expected in SEQUENCE:
        code, log = prepare(program, cache, root / name)
        charts = charts_in_use(cache)
        report.row(name, ", ".join(f"{cell} {state[0]}" for cell, state in charts.items()), "<br>".join(problems(log)[:6]))
        report.expect(code in (0, 1), f"{name}: the chartplotter failed with code {code}")
        for cell, edition in expected.items():
            found = charts[cell][0] if cell in charts else None
            report.expect(found == edition, f"{name}: {cell} is {found}, expected {edition}")


def check(directory, program, prepared):
    report = Report()
    with tempfile.TemporaryDirectory() as scratch, ThreadPoolExecutor(os.cpu_count()) as pool:
        def alone(chart):
            cache = new_cache(scratch, prepared)
            code, log = prepare(program, cache, chart)
            state = charts_in_use(cache)
            shutil.rmtree(cache)
            return code, log, state

        # It has its own cache, so it can run beside the single charts.
        sequence = Report()
        updates = pool.submit(check_sequence, sequence, program, directory / S164, new_cache(scratch, prepared))
        for title, path, names, expected, clean in SETS:
            root = directory / path
            charts = sorted(chart for chart in root.rglob("*.000") if re.search(names, chart.name))
            check_charts(report, pool, title, root, charts, alone, expected, clean)
        updates.result()
        report.lines += sequence.lines
        report.failures += sequence.failures
    if report.failures:
        report.lines += ["", "### Failures", ""] + [f"- {failure}" for failure in report.failures]
    return report


def main():
    if len(sys.argv) == 3 and sys.argv[1] == "fetch":
        fetch(Path(sys.argv[2]))
        return 0
    if len(sys.argv) in (5, 6) and sys.argv[1] == "check":
        report = check(Path(sys.argv[2]), sys.argv[3], Path(sys.argv[4]))
        text = "\n".join(report.lines).lstrip() + "\n"
        print(text)
        if len(sys.argv) == 6:
            with open(sys.argv[5], "a", encoding="utf-8") as output:
                output.write(text)
        return 1 if report.failures else 0
    print(__doc__, file=sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main())
