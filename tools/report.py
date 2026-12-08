import json
import math
import os
import sys
from collections import defaultdict
from pathlib import Path

INFORMATIONAL_TESTS = {"build_info"}
DEFAULT_THRESHOLDS = {"Ir": 0.5, "ns": 5.0}


def is_pass(status):
    return status in ("pass", "skip")


def load_cells(paths):
    accuracy = {}
    perf = {}
    perf_units = {}
    builds = {}
    for path in paths:
        data = json.loads(Path(path).read_text())
        for cell in data["cells"]:
            key = (cell["ref"], cell["arch"], cell["profile"])
            builds[key] = cell
            if cell["build"] == "error":
                accuracy.setdefault(key, {"build": {"status": "build-error", "details": [cell.get("build_log", "")[-600:]], "metrics": {}}})
                continue
            if "tests" in cell:
                accuracy[key] = cell["tests"]
            if "perf" in cell:
                perf[key] = cell["perf"]
                perf_units[key] = cell.get("perf_mode")
    return accuracy, perf, builds


def group_locations(locations):
    by_arch = defaultdict(list)
    for arch, profile in sorted(locations):
        by_arch[arch].append(profile)
    return "; ".join(f"{arch}: {', '.join(profiles)}" for arch, profiles in sorted(by_arch.items()))


def accuracy_overview(manifest, accuracy, arches):
    lines = ["## Accuracy overview", "", "Passing tests out of tests run, per architecture (all profiles).", ""]
    lines.append("| ref | sha | " + " | ".join(arches) + " |")
    lines.append("|---|---|" + "---|" * len(arches))
    for ref in manifest["refs"]:
        row = []
        for arch in arches:
            passed = total = 0
            for (ref_name, cell_arch, _), tests in accuracy.items():
                if ref_name != ref["name"] or cell_arch != arch:
                    continue
                for name, test in tests.items():
                    if name in INFORMATIONAL_TESTS or test["status"] == "skip":
                        continue
                    total += 1
                    passed += test["status"] == "pass"
            if total == 0:
                row.append("-")
            elif passed == total:
                row.append(f"{passed}/{total}")
            else:
                row.append(f"**{passed}/{total}**")
        lines.append(f"| {ref['name']} | `{ref['sha'][:9]}` | " + " | ".join(row) + " |")
    lines.append("")
    return lines


def compare_accuracy(ref_name, other_name, accuracy):
    regressions = defaultdict(set)
    fixed = defaultdict(set)
    still_failing = defaultdict(set)
    for (cell_ref, arch, profile), tests in accuracy.items():
        if cell_ref != ref_name:
            continue
        other_tests = accuracy.get((other_name, arch, profile))
        if other_tests is None:
            continue
        mine_failed_build = "build" in tests
        theirs_failed_build = "build" in other_tests
        if mine_failed_build or theirs_failed_build:
            if mine_failed_build and not theirs_failed_build:
                regressions["build"].add((arch, profile))
            elif theirs_failed_build and not mine_failed_build:
                fixed["build"].add((arch, profile))
            else:
                still_failing["build"].add((arch, profile))
            continue
        for name in set(tests) | set(other_tests):
            if name in INFORMATIONAL_TESTS:
                continue
            mine = tests.get(name, {"status": "missing"})["status"]
            theirs = other_tests.get(name, {"status": "missing"})["status"]
            if mine == "skip" or theirs == "skip":
                continue
            if is_pass(theirs) and not is_pass(mine):
                regressions[name].add((arch, profile))
            elif not is_pass(theirs) and is_pass(mine):
                fixed[name].add((arch, profile))
            elif not is_pass(theirs) and not is_pass(mine):
                still_failing[name].add((arch, profile))
    return regressions, fixed, still_failing


def compare_metrics(ref_name, other_name, accuracy):
    differences = defaultdict(lambda: defaultdict(set))
    for (cell_ref, arch, profile), tests in accuracy.items():
        if cell_ref != ref_name:
            continue
        other_tests = accuracy.get((other_name, arch, profile))
        if other_tests is None:
            continue
        for name, test in tests.items():
            if name in INFORMATIONAL_TESTS:
                continue
            for key, value in test["metrics"].items():
                other_value = other_tests.get(name, {"metrics": {}})["metrics"].get(key)
                if other_value is not None and other_value != value:
                    differences[f"{name}.{key}"][(other_value, value)].add((arch, profile))
    return differences


def geometric_mean(values):
    return math.exp(sum(math.log(value) for value in values) / len(values))


def compare_perf(ref_name, other_name, perf, threshold):
    rows = []
    for (cell_ref, arch, profile), benches in sorted(perf.items()):
        if cell_ref != ref_name:
            continue
        other = perf.get((other_name, arch, profile))
        if other is None:
            continue
        for bench, result in benches.items():
            other_result = other.get(bench)
            if not other_result or "value" not in result or "value" not in other_result or other_result["value"] == 0:
                continue
            ratio = result["value"] / other_result["value"]
            rows.append((bench, arch, profile, other_result["value"], result["value"], ratio, result["unit"]))
    summary = defaultdict(list)
    for bench, arch, profile, _, _, ratio, unit in rows:
        summary[(bench, arch, unit)].append(ratio)
    lines = []
    if not rows:
        return lines, summary
    lines += ["| benchmark | arch | unit | geomean change | best | worst |", "|---|---|---|---|---|---|"]
    for (bench, arch, unit), ratios in sorted(summary.items()):
        mean = (geometric_mean(ratios) - 1) * 100
        best = (min(ratios) - 1) * 100
        worst = (max(ratios) - 1) * 100
        lines.append(f"| {bench} | {arch} | {unit} | {mean:+.2f}% | {best:+.2f}% | {worst:+.2f}% |")
    notable = [row for row in rows if abs((row[5] - 1) * 100) >= (threshold or DEFAULT_THRESHOLDS.get(row[6], 1.0))]
    if notable:
        lines += ["", "<details><summary>Per-profile changes above threshold</summary>", ""]
        lines += ["| benchmark | arch | profile | before | after | change |", "|---|---|---|---|---|---|"]
        for bench, arch, profile, before, after, ratio, unit in sorted(notable, key=lambda row: row[5]):
            lines.append(f"| {bench} | {arch} | {profile} | {before:,} {unit} | {after:,} {unit} | {(ratio - 1) * 100:+.2f}% |")
        lines += ["", "</details>"]
    return lines, summary


def failure_details(manifest, accuracy):
    lines = ["## Failure details", ""]
    found = False
    for ref in manifest["refs"]:
        messages = defaultdict(lambda: defaultdict(set))
        for (cell_ref, arch, profile), tests in accuracy.items():
            if cell_ref != ref["name"]:
                continue
            for name, test in tests.items():
                if is_pass(test["status"]):
                    continue
                detail = test["details"][0] if test["details"] else ""
                messages[name][(test["status"], detail)].add((arch, profile))
        if not messages:
            continue
        found = True
        lines += [f"### {ref['name']}", ""]
        for name, variants in sorted(messages.items()):
            for (status, detail), locations in sorted(variants.items()):
                lines.append(f"- `{name}` {status}: {detail.strip()[:300] or '(no detail)'}  ")
                lines.append(f"  {group_locations(locations)}")
        lines.append("")
    if not found:
        lines += ["No failures.", ""]
    return lines


def perf_highlights(summary, count=3):
    by_bench = defaultdict(list)
    for (bench, _, _), ratios in summary.items():
        by_bench[bench] += ratios
    means = sorted(((geometric_mean(ratios) - 1) * 100, bench) for bench, ratios in by_bench.items())
    better = [f"{bench} {change:+.1f}%" for change, bench in means[:count] if change <= -1]
    worse = [f"{bench} {change:+.1f}%" for change, bench in reversed(means[-count:]) if change >= 1]
    return ", ".join(better) or "-", ", ".join(worse) or "-"


def step_summary(rows, gating_count, tracking_count):
    if gating_count:
        verdict = f"**Failed:** {gating_count} accuracy regressions in open PRs against their merge base."
    else:
        verdict = "**Passed:** no accuracy regressions in open PRs against their merge base."
    lines = ["# GC harness", "", verdict, ""]
    if tracking_count:
        lines += [f"Tracking comparisons (not gating) show {tracking_count} regressions.", ""]
    lines += ["| ref | vs | gating | regressions | fixed | failing on both | faster | slower |", "|---|---|---|---|---|---|---|---|"]
    for ref_name, other, gating, regressions, fixed, still_failing, better, worse in rows:
        def describe(groups):
            return ", ".join(f"{name} ({len(locations)})" for name, locations in sorted(groups.items())) or "-"
        lines.append(f"| {ref_name} | {other} | {'yes' if gating else 'no'} | {describe(regressions)} | {describe(fixed)} | {describe(still_failing)} | {better} | {worse} |")
    lines += ["", "Counts are architecture/profile cells. Performance is the geometric mean change per benchmark across all cells. The full report is in the `report` artifact.", ""]
    return "\n".join(lines)


def command_report(args, manifest):
    accuracy, perf, _ = load_cells(args.results)
    arches = sorted({arch for (_, arch, _) in list(accuracy) + list(perf)})
    lines = ["# MicroPython GC harness report", ""]
    lines += ["| ref | sha | compared against | note |", "|---|---|---|---|"]
    for ref in manifest["refs"]:
        lines.append(f"| {ref['name']} | `{ref['sha'][:9]}` | {', '.join(ref['compare']) or '-'} | {ref['note']} |")
    for missing in manifest.get("unavailable", []):
        lines.append(f"| {missing['name']} | - | - | not tested: {missing['reason']} |")
    lines.append("")
    lines += accuracy_overview(manifest, accuracy, arches)

    gating_count = 0
    tracking_count = 0
    summary_rows = []
    lines += ["## Comparisons", ""]
    for ref in manifest["refs"]:
        gating = ref.get("gate", "pr" in ref)
        for other in ref["compare"]:
            regressions, fixed, still_failing = compare_accuracy(ref["name"], other, accuracy)
            metrics = compare_metrics(ref["name"], other, accuracy)
            perf_lines, perf_summary = compare_perf(ref["name"], other, perf, args.perf_threshold)
            better, worse = perf_highlights(perf_summary)
            summary_rows.append((ref["name"], other, gating, regressions, fixed, still_failing, better, worse))
            lines += [f"### {ref['name']} vs {other}" + ("" if gating else " (tracking, not gating)"), ""]
            if not (regressions or fixed or still_failing):
                lines += ["Accuracy: no differences, no failures on either side.", ""]
            for title, groups in (("Regressions", regressions), ("Fixed", fixed), ("Failing on both", still_failing)):
                if not groups:
                    continue
                lines += [f"**{title}**", ""]
                for name, locations in sorted(groups.items()):
                    lines.append(f"- `{name}`: {group_locations(locations)}")
                lines.append("")
            count = sum(len(locations) for locations in regressions.values())
            if gating:
                gating_count += count
            else:
                tracking_count += count
            if metrics:
                lines += ["**Metrics that differ** (informational)", ""]
                for metric, changes in sorted(metrics.items()):
                    for (before, after), locations in sorted(changes.items()):
                        lines.append(f"- `{metric}`: {before} -> {after} ({group_locations(locations)})")
                lines.append("")
            if perf_lines:
                lines += ["**Performance**", ""] + perf_lines + [""]
    lines += failure_details(manifest, accuracy)

    text = "\n".join(lines) + "\n"
    if args.output:
        Path(args.output).write_text(text)
    else:
        sys.stdout.write(text)
    summary_text = step_summary(summary_rows, gating_count, tracking_count)
    summary = os.environ.get("GITHUB_STEP_SUMMARY")
    if summary:
        with open(summary, "a") as file:
            file.write(summary_text)
    print(summary_text, file=sys.stderr)
    sys.exit(1 if gating_count else 0)
