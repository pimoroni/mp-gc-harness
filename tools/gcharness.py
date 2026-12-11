#!/usr/bin/env python3
import argparse
import concurrent.futures
import hashlib
import io
import json
import os
import platform
import re
import shutil
import statistics
import subprocess
import sys
import tarfile
import tempfile
import time
import tomllib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
HARNESS = ROOT / "harness"
WORK = Path(os.environ.get("GC_HARNESS_WORK", ROOT / ".work"))
MIRROR = WORK / "micropython.git"
MANIFEST = WORK / "manifest.json"

ARCHES = {
    "host": {"cc": ["cc"], "nm": ["nm"], "qemu": None, "native": None, "pointer_bits": 64},
    "x86_64": {"cc": ["x86_64-linux-gnu-gcc", "-static"], "nm": ["x86_64-linux-gnu-nm"], "qemu": "qemu-x86_64", "native": {"x86_64"}, "pointer_bits": 64},
    "i686": {"cc": ["i686-linux-gnu-gcc", "-static"], "nm": ["i686-linux-gnu-nm"], "qemu": "qemu-i386", "native": {"x86_64", "i686"}, "pointer_bits": 32},
    "armhf": {
        "cc": ["arm-linux-gnueabihf-gcc", "-static", "-mthumb"],
        "nm": ["arm-linux-gnueabihf-nm"],
        "qemu": "qemu-arm",
        "native": set(),
        "pointer_bits": 32,
    },
    "aarch64": {"cc": ["aarch64-linux-gnu-gcc", "-static"], "nm": ["aarch64-linux-gnu-nm"], "qemu": "qemu-aarch64", "native": {"aarch64"}, "pointer_bits": 64},
    "riscv64": {"cc": ["riscv64-linux-gnu-gcc", "-static"], "nm": ["riscv64-linux-gnu-nm"], "qemu": "qemu-riscv64", "native": {"riscv64"}, "pointer_bits": 64},
    "mips": {"cc": ["mips-linux-gnu-gcc", "-static"], "nm": ["mips-linux-gnu-nm"], "qemu": "qemu-mips", "native": set(), "pointer_bits": 32},
    "s390x": {"cc": ["s390x-linux-gnu-gcc", "-static"], "nm": ["s390x-linux-gnu-nm"], "qemu": "qemu-s390x", "native": {"s390x"}, "pointer_bits": 64},
}

QSTR_DEFS = 'QDEF0(MP_QSTRnull, 0, 0, "")\nQDEF0(MP_QSTR_, 5381, 0, "")\nQDEF1(MP_QSTR___del__, 14184, 7, "__del__")\n'
HARNESS_SOURCES = ["harness.c", "runner.c"]
SANITIZE_FLAGS = ["-O1", "-fsanitize=address,undefined", "-fno-sanitize-recover=undefined", "-fno-omit-frame-pointer"]
SANITIZE_EXIT_CODE = 86
GC_WARNINGS = ["-Wall", "-Werror", "-Wextra", "-Wno-unused-parameter", "-Wno-unknown-pragmas", "-Wshadow"]


def runs_natively(arch_name):
    native = ARCHES[arch_name]["native"]
    return native is None or platform.machine() in native


def runner_prefix(arch_name):
    return [] if runs_natively(arch_name) else [ARCHES[arch_name]["qemu"]]


def git(*args, input_bytes=None, check=True):
    completed = subprocess.run(["git", *args], cwd=MIRROR, input=input_bytes, capture_output=True, check=False)
    if check and completed.returncode != 0:
        raise RuntimeError(f"git {' '.join(args)} failed: {completed.stderr.decode(errors='replace')}")
    return completed


def git_text(*args):
    return git(*args).stdout.decode().strip()


def load_toml(path):
    with open(path, "rb") as file:
        return tomllib.load(file)


def defines_key(defines):
    if not defines:
        return ""
    digest = hashlib.sha1(json.dumps(defines, sort_keys=True).encode()).hexdigest()[:8]
    return f"-{digest}"


def ensure_mirror(upstream):
    if not MIRROR.exists():
        WORK.mkdir(parents=True, exist_ok=True)
        subprocess.run(["git", "clone", "--bare", "--filter=blob:none", upstream, str(MIRROR)], check=True)


def fetch(pr_numbers):
    refspecs = ["+refs/heads/master:refs/heads/master"]
    refspecs += [f"+refs/pull/{number}/head:refs/pr/{number}" for number in sorted(pr_numbers)]
    git("fetch", "--filter=blob:none", "origin", *refspecs)


def merge_prs(base_sha, pr_numbers):
    current = base_sha
    for number in pr_numbers:
        head = git_text("rev-parse", f"refs/pr/{number}")
        merged = git("merge-tree", "--write-tree", current, head, check=False)
        if merged.returncode != 0:
            return None, f"merge conflict adding #{number}"
        tree = merged.stdout.decode().split()[0]
        current = git_text(
            "-c", "user.name=gc-harness", "-c", "user.email=gc-harness@localhost",
            "commit-tree", tree, "-p", current, "-p", head, "-m", f"Merge #{number}",
        )
    return current, None


def export_source(sha):
    destination = WORK / "src" / sha[:12]
    if (destination / "py" / "gc.c").exists():
        return destination
    archive = git("archive", "--format=tar", sha, "py").stdout
    destination.mkdir(parents=True, exist_ok=True)
    with tarfile.open(fileobj=io.BytesIO(archive)) as tar:
        tar.extractall(destination, filter="data")
    return destination


def export_local(name, path):
    destination = WORK / "src" / f"local-{name}"
    if destination.exists():
        shutil.rmtree(destination)
    shutil.copytree(Path(path) / "py", destination / "py")
    return destination


def parse_extra_ref(text):
    name, _, spec = text.partition("=")
    kind, _, value = spec.partition(":")
    if kind == "pr":
        return {"name": name, "pr": int(value)}
    if kind == "rev":
        return {"name": name, "rev": value}
    if kind == "local":
        return {"name": name, "local": value}
    raise SystemExit(f"cannot parse ref {text!r}, expected name=pr:N, name=rev:REV or name=local:PATH")


def command_prepare(args):
    config = load_toml(ROOT / "refs.toml")
    baseline = config["baseline"]
    entries = list(config["ref"])
    if args.only:
        wanted = set(args.only.split(","))
        entries = [entry for entry in entries if entry["name"] in wanted or entry["name"] == baseline]
    entries += [parse_extra_ref(text) for text in args.ref or []]
    ensure_mirror(config["upstream"])
    pr_numbers = set()
    for entry in entries:
        if "pr" in entry:
            pr_numbers.add(entry["pr"])
        pr_numbers.update(entry.get("merge", []))
    fetch(pr_numbers)
    master_sha = git_text("rev-parse", "refs/heads/master")

    refs = []
    unavailable = []
    names_by_sha = {}
    for entry in entries:
        ref = {
            "name": entry["name"],
            "note": entry.get("note", ""),
            "defines": entry.get("defines", {}),
            "compare": list(entry.get("compare", [])),
            "gate": entry.get("gate", "pr" in entry),
        }
        if "rev" in entry:
            target = "refs/heads/master" if entry["rev"] == "master" else entry["rev"]
            ref["sha"] = git_text("rev-parse", f"{target}^{{commit}}")
        elif "pr" in entry:
            ref["sha"] = git_text("rev-parse", f"refs/pr/{entry['pr']}")
            ref["pr"] = entry["pr"]
            base_sha = git_text("merge-base", ref["sha"], master_sha)
            ref["base_sha"] = base_sha
        elif "merge" in entry:
            sha, error = merge_prs(master_sha, entry["merge"])
            if error:
                print(f"skipping {entry['name']}: {error}", file=sys.stderr)
                unavailable.append({"name": entry["name"], "reason": error, "note": ref["note"]})
                continue
            ref["sha"] = sha
            ref["compare_baseline"] = True
        elif "local" in entry:
            ref["sha"] = "local"
            ref["src"] = str(export_local(entry["name"], entry["local"]).relative_to(WORK))
            ref["compare_baseline"] = True
        refs.append(ref)
        if not ref["defines"]:
            names_by_sha.setdefault(ref["sha"], ref["name"])

    for ref in list(refs):
        if "base_sha" not in ref:
            continue
        base_name = names_by_sha.get(ref["base_sha"])
        if base_name is None:
            base_name = f"base-{ref['base_sha'][:9]}"
            refs.append({"name": base_name, "sha": ref["base_sha"], "note": "merge base of a PR with master", "defines": {}, "compare": []})
            names_by_sha[ref["base_sha"]] = base_name
        if base_name not in ref["compare"]:
            ref["compare"].insert(0, base_name)

    for ref in refs:
        if ref.pop("compare_baseline", False) and baseline not in ref["compare"]:
            ref["compare"].append(baseline)
        if "src" not in ref:
            ref["src"] = str(export_source(ref["sha"]).relative_to(WORK))
        ref["key"] = (ref["sha"][:12] if ref["sha"] != "local" else f"local-{ref['name']}") + defines_key(ref["defines"])

    manifest = {"baseline": baseline, "refs": refs, "unavailable": unavailable}
    MANIFEST.write_text(json.dumps(manifest, indent=2))
    for ref in refs:
        print(f"{ref['name']:24} {ref['sha'][:12]:12} compare={','.join(ref['compare']) or '-'}")


def profile_header(profile_defines, ref_defines, heap_layout_kb=None):
    lines = []
    for name, value in {**profile_defines, **ref_defines}.items():
        lines.append(f"#undef {name}")
        lines.append(f"#define {name} ({value})" if isinstance(value, int) else f"#define {name} {value}")
    if heap_layout_kb:
        lines.append(f"#define HARNESS_HEAP_LAYOUT_KB {', '.join(str(size) for size in heap_layout_kb)}")
    return "\n".join(lines) + "\n"


def run_command(command, timeout, cwd=None):
    try:
        completed = subprocess.run(command, capture_output=True, timeout=timeout, cwd=cwd, check=False)
        return completed.returncode, completed.stdout.decode(errors="replace"), completed.stderr.decode(errors="replace")
    except subprocess.TimeoutExpired:
        return None, "", "timeout"


def build(arch_name, ref, profile_name, profile, sanitize=False):
    arch = ARCHES[arch_name]
    build_dir = WORK / "build" / (f"{arch_name}-sanitize" if sanitize else arch_name) / ref["key"] / profile_name
    generated = build_dir / "gen"
    (generated / "genhdr").mkdir(parents=True, exist_ok=True)
    (generated / "genhdr" / "qstrdefs.generated.h").write_text(QSTR_DEFS)
    for header in ("moduledefs.h", "root_pointers.h", "mpversion.h"):
        (generated / "genhdr" / header).write_text("")
    (generated / "harness_profile.h").write_text(profile_header(profile.get("defines", {}), ref["defines"], profile.get("heap_layout_kb")))
    source = WORK / ref["src"]
    mpconfig = (source / "py" / "mpconfig.h").read_text()
    port_defines_int_types = 0 if "MP_INT_TYPE_INTPTR" in mpconfig else 1
    cflags = [
        "-std=gnu99", *(SANITIZE_FLAGS if sanitize else ["-Os"]), "-g",
        "-I", str(generated), "-I", str(HARNESS / "config"), "-I", str(HARNESS), "-I", str(source),
        f"-DHARNESS_PORT_DEFINES_INT_TYPES={port_defines_int_types}",
    ]
    compiler = arch["cc"]
    gc_object = build_dir / "gc.o"
    status, _, errors = run_command([*compiler, *cflags, *GC_WARNINGS, "-c", str(source / "py" / "gc.c"), "-o", str(gc_object)], 300)
    if status != 0:
        return None, errors[-4000:]
    for _ in range(3):
        status, symbols, errors = run_command([*arch["nm"], "-u", str(gc_object)], 60)
        if status == 0:
            break
        time.sleep(1)
    if status != 0:
        return None, errors[-4000:]
    type_names = sorted(set(re.findall(r"_?(mp_type_\w+)\s*$", symbols, re.MULTILINE)))
    stubs = '#include "py/obj.h"\n' + "".join(f"const mp_obj_type_t {name};\n" for name in type_names)
    (generated / "type_stubs.c").write_text(stubs)
    common = [str(gc_object), str(generated / "type_stubs.c"), *[str(HARNESS / name) for name in HARNESS_SOURCES]]
    binaries = {}
    for program in ("accuracy", "perf"):
        output = build_dir / program
        status, _, errors = run_command([*compiler, *cflags, *common, str(HARNESS / f"{program}.c"), "-o", str(output)], 300)
        if status != 0:
            return None, errors[-4000:]
        binaries[program] = output
    return binaries, ""


def parse_accuracy(output):
    tests = {}
    for line in output.splitlines():
        parts = line.split(" ", 2)
        if len(parts) < 3:
            continue
        kind, name, rest = parts
        test = tests.setdefault(name, {"status": "missing", "details": [], "metrics": {}})
        if kind == "RESULT":
            test["status"] = rest.strip()
        elif kind == "DETAIL":
            if len(test["details"]) < 20:
                test["details"].append(rest.strip())
        elif kind == "METRIC":
            key, _, value = rest.partition(" ")
            test["metrics"][key] = value.strip()
    return tests


def run_accuracy(arch_name, binary):
    status, output, errors = run_command([*runner_prefix(arch_name), str(binary)], 1800)
    tests = parse_accuracy(output)
    report_start = max(errors.find("ERROR: "), errors.find("runtime error: "), 0)
    for test in tests.values():
        if test["status"] == "sanitizer" and errors:
            test["details"].append(errors[report_start:report_start + 4000])
    if status != 0 or not tests:
        tests.setdefault("harness", {"status": "crash" if status else "missing", "details": [errors[-2000:]], "metrics": {}})
    return tests


def benchmark_names(arch_name, binary):
    status, output, _ = run_command([*runner_prefix(arch_name), str(binary), "--list"], 60)
    return output.split() if status == 0 else []


def run_perf(arch_name, binary, mode, samples):
    results = {}
    runner = runner_prefix(arch_name)
    for name in benchmark_names(arch_name, binary):
        if mode == "callgrind":
            with tempfile.TemporaryDirectory() as scratch:
                output_file = Path(scratch) / "callgrind.out"
                command = [
                    "valgrind", "--tool=callgrind", f"--callgrind-out-file={output_file}",
                    "--collect-atstart=no", "--toggle-collect=harness_measured", str(binary), name,
                ]
                status, output, errors = run_command(command, 1800)
                if "SKIP" in output:
                    continue
                totals = re.search(r"^(?:summary|totals):\s*(\d+)", output_file.read_text() if output_file.exists() else "", re.MULTILINE)
                if status != 0 or totals is None:
                    results[name] = {"error": errors[-1000:]}
                    continue
                results[name] = {"value": int(totals.group(1)), "unit": "Ir"}
        else:
            timings = []
            for _ in range(samples):
                status, output, errors = run_command([*runner, str(binary), name], 600)
                if "SKIP" in output:
                    break
                match = re.search(r"^BENCH \S+ (\d+)", output, re.MULTILINE)
                if status != 0 or match is None:
                    results[name] = {"error": errors[-1000:]}
                    break
                timings.append(int(match.group(1)))
            if timings:
                results[name] = {"value": int(statistics.median(timings)), "unit": "ns"}
    return results


def content_key(ref):
    source = WORK / ref["src"] / "py"
    digest = hashlib.sha1()
    for path in sorted([*source.glob("*.h"), source / "gc.c"]):
        digest.update(path.name.encode())
        digest.update(path.read_bytes())
    digest.update(json.dumps(ref["defines"], sort_keys=True).encode())
    return digest.hexdigest()


def compatible(profile, arch_name):
    allowed = profile.get("pointer_bits")
    return allowed is None or ARCHES[arch_name]["pointer_bits"] in allowed


def command_run(args):
    manifest = json.loads(MANIFEST.read_text())
    profiles = load_toml(ROOT / "profiles.toml")
    if args.profiles:
        profiles = {name: profiles[name] for name in args.profiles.split(",")}
    elif args.suite == "perf":
        profiles = {name: profile for name, profile in profiles.items() if profile.get("perf")}
    refs = manifest["refs"]
    if args.refs:
        wanted = set(args.refs.split(","))
        refs = [ref for ref in refs if ref["name"] in wanted]
    suites = {"accuracy", "perf"} if args.suite == "all" else {args.suite}
    if args.sanitize:
        if args.arch != "host" or args.suite != "accuracy":
            sys.exit("--sanitize needs --arch host --suite accuracy")
        options = f"exitcode={SANITIZE_EXIT_CODE}:halt_on_error=1:abort_on_error=0"
        os.environ["ASAN_OPTIONS"] = options
        os.environ["UBSAN_OPTIONS"] = f"{options}:print_stacktrace=1"
    perf_mode = args.perf_mode
    if perf_mode == "auto":
        perf_mode = "callgrind" if runs_natively(args.arch) and args.arch != "host" and shutil.which("valgrind") else "wall"

    refs_by_content = {}
    for ref in refs:
        refs_by_content.setdefault(content_key(ref), []).append(ref)
    unique_refs = [group[0] for group in refs_by_content.values()]

    jobs = []
    for ref in unique_refs:
        for profile_name, profile in profiles.items():
            if compatible(profile, args.arch):
                jobs.append((ref, profile_name, profile))

    def execute(job):
        ref, profile_name, profile = job
        cell = {"ref": ref["name"], "sha": ref["sha"], "profile": profile_name, "arch": f"{args.arch}-sanitize" if args.sanitize else args.arch}
        binaries, error = build(args.arch, ref, profile_name, profile, args.sanitize)
        if binaries is None:
            cell["build"] = "error"
            cell["build_log"] = error
            return cell
        cell["build"] = "ok"
        if "accuracy" in suites:
            cell["tests"] = run_accuracy(args.arch, binaries["accuracy"])
        if "perf" in suites:
            cell["perf"] = run_perf(args.arch, binaries["perf"], perf_mode, args.samples)
            cell["perf_mode"] = perf_mode
        return cell

    cells = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as pool:
        for cell in pool.map(execute, jobs):
            failing = [name for name, test in cell.get("tests", {}).items() if test["status"] not in ("pass", "skip")]
            state = "BUILD ERROR" if cell["build"] == "error" else (f"{len(failing)} failing" if failing else "ok")
            group = refs_by_content[content_key(next(ref for ref in unique_refs if ref["name"] == cell["ref"]))]
            for ref in group:
                shared = dict(cell, ref=ref["name"], sha=ref["sha"])
                if ref["name"] != cell["ref"]:
                    shared["same_sources_as"] = cell["ref"]
                print(f"{args.arch:8} {ref['name']:24} {cell['profile']:22} {state}", flush=True)
                cells.append(shared)

    suffix = "-sanitize" if args.sanitize else ""
    output = Path(args.output or WORK / "results" / f"{args.arch}-{args.suite}{suffix}.json")
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text(json.dumps({"arch": args.arch, "suite": args.suite, "cells": cells}, indent=1))
    print(f"wrote {output}")


def main():
    parser = argparse.ArgumentParser(description="Out-of-tree harness for MicroPython's py/gc.c")
    commands = parser.add_subparsers(dest="command", required=True)

    prepare = commands.add_parser("prepare", help="fetch refs and export their py/ trees")
    prepare.add_argument("--ref", action="append", help="extra ref: name=pr:N, name=rev:REV or name=local:PATH")
    prepare.add_argument("--only", help="comma-separated ref names to keep (baseline is always kept)")
    prepare.set_defaults(handler=command_prepare)

    run = commands.add_parser("run", help="build and run the suites for one architecture")
    run.add_argument("--arch", default="host", choices=sorted(ARCHES))
    run.add_argument("--suite", default="accuracy", choices=["accuracy", "perf", "all"])
    run.add_argument("--profiles", help="comma-separated profile names")
    run.add_argument("--refs", help="comma-separated ref names")
    run.add_argument("--jobs", type=int, default=os.cpu_count())
    run.add_argument("--perf-mode", default="auto", choices=["auto", "callgrind", "wall"])
    run.add_argument("--samples", type=int, default=5)
    run.add_argument("--sanitize", action="store_true", help="build with ASan and UBSan, and check for leaks on Linux")
    run.add_argument("--output")
    run.set_defaults(handler=command_run)

    report = commands.add_parser("report", help="compare results and write a markdown report")
    report.add_argument("results", nargs="+")
    report.add_argument("--output")
    report.add_argument("--perf-threshold", type=float, default=None)
    report.set_defaults(handler=lambda args: __import__("report").command_report(args, json.loads(MANIFEST.read_text())))

    args = parser.parse_args()
    args.handler(args)


if __name__ == "__main__":
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    main()
