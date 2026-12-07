#!/usr/bin/env python3
"""Measure individual compiled procedures on inputs exercised by a CI suite.

The ordinary native compiler benchmark deliberately measures whole tests.  This
companion benchmark instead loads exactly one compiled root and times only its
outermost invocations, using the real test which exercised that root most often.
Compilation, module loading, unrelated test work and recursive double-counting
are outside the reported procedure time.
"""

import argparse
from collections import Counter
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import signal
import stat
import statistics
import subprocess
import tempfile
import threading
import time


ROOT = Path(__file__).resolve().parents[2]
HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location(
    "native_compiler_benchmark", HERE/"native_compiler_benchmark.py")
benchmark = importlib.util.module_from_spec(spec)
spec.loader.exec_module(benchmark)
compiler = benchmark.compiler
FORMAT = "singular-native-procedure-benchmark-v3"


def read_profiles(evidence):
    """Return the newest record for every suite/test pair."""
    records = {}
    for path in sorted(evidence.glob("profiles-*.json"), key=lambda p: p.stat().st_mtime_ns):
        for record in json.loads(path.read_text()):
            records[record["suite"], record["key"]] = record
    return records


def discover(evidence, suite):
    """Find compiler-eligible procedures actually entered by the selected suite."""
    coverage = json.loads((evidence/"coverage.json").read_text())
    profiles = read_profiles(evidence)
    called, cases_by_name = Counter(), {}
    exercised = set()
    unsafe_specializations = set()
    dynamic_dispatch_targets = set()
    for (record_suite, key), record in profiles.items():
        if record_suite != suite or record["timeout"]:
            continue
        per_case = Counter()
        for entry, count in record["calls"].items():
            kind, qualified, _ = entry.split("|", 2)
            if kind != "interpreted" or "::" not in qualified:
                continue
            library, procedure = qualified.split("::", 1)
            if library in ("", "tst.lib") or procedure == "mod_init":
                continue
            exercised.add(qualified)
            info = coverage.get(library, {}).get("procedures", {}).get(procedure)
            if not info or not info.get("native"):
                continue
            if info.get("parameters") == [["intargs", "args"]]:
                unsafe_specializations.add(qualified)
                continue
            if procedure in coverage[library].get("dynamic_dispatch_targets", []):
                dynamic_dispatch_targets.add(qualified)
                continue
            per_case[qualified] += count
        for qualified, count in per_case.items():
            called[qualified] += count
            cases_by_name.setdefault(qualified, []).append({
                "key": key,
                "test": record["test"],
                "calls": count,
                "profile_elapsed": record["elapsed"],
            })
    candidates = []
    for qualified in sorted(called):
        library, procedure = qualified.split("::", 1)
        info = coverage[library]["procedures"][procedure]
        cases = sorted(cases_by_name[qualified], key=lambda value: (-value["calls"], value["key"]))
        candidates.append({
            "name": qualified,
            "library": library,
            "procedure": procedure,
            "private": info["private"],
            "parameters": info.get("parameters"),
            "result": info.get("result"),
            "library_path": coverage[library]["path"],
            "profile_calls": called[qualified],
            "cases": cases,
            "selected_case": cases[0],
        })
    translator_eligible = []
    translator_rejected = []
    unknown = []
    for qualified in sorted(exercised):
        library, procedure = qualified.split("::", 1)
        library_info = coverage.get(library)
        info = (library_info.get("procedures", {}).get(procedure)
                if library_info is not None and "index_error" not in library_info else None)
        if info is None:
            unknown.append(qualified)
        elif info.get("native"):
            translator_eligible.append(qualified)
        else:
            translator_rejected.append(qualified)
    denominator = {
        "exercised_library_procedures": len(exercised),
        "translator_eligible_procedures": len(translator_eligible),
        "suite_benchmark_candidate_procedures": len(candidates),
        "benchmark_excluded_intargs_specializations": sorted(unsafe_specializations),
        "benchmark_excluded_dynamic_dispatch_targets": sorted(dynamic_dispatch_targets),
        "translator_rejected_procedures": len(translator_rejected),
        "translator_rejected": translator_rejected,
        "unknown_or_unindexed_procedures": len(unknown),
        "unknown_or_unindexed": unknown,
    }
    return candidates, denominator


def package_name(library):
    package = Path(library).stem
    package = package[0].upper()+package[1:]
    # Package names may also be registered type/reserved spellings (Matrix and
    # VecField are real examples). Quoting is valid for every package name.
    return '`'+json.dumps(package)+'`'


def inject_target(source, candidate, compiled):
    """Load one strict module and replace only its requested source root."""
    prefix = compiled["prefix"]
    module_package = package_name(compiled["module"])
    export = module_package+"::"+prefix+candidate["procedure"]
    package = package_name(candidate["library"])
    bindings = package+"::"+candidate["procedure"]+"="+export+";"
    if not candidate["private"]:
        bindings += ("if(defined("+candidate["procedure"]+")){"+
                     candidate["procedure"]+"="+export+";}")
    hook = ("if(defined("+package+")){if(!defined("+module_package+")){load("+
            json.dumps(compiled["module"])+");}"+bindings+"}")
    tokens = [match for match in benchmark.LEX.finditer(source)
              if not match.group().startswith(("//", "/*"))]
    positions = []
    for index, match in enumerate(tokens):
        if match.group() != "LIB":
            continue
        for following in tokens[index+1:index+6]:
            if following.group() == ";":
                positions.append(following.end())
                break
    for position in reversed(positions):
        source = source[:position]+hook+source[position:]
    return source


def compile_target(args, candidate):
    prefix = "nb_"+hashlib.sha256(candidate["name"].encode()).hexdigest()[:12]+"_"
    command = [
        "python3", str(ROOT/"Singular/compiler/singular2cpp.py"), candidate["library_path"],
        "--singular-prefix", str(args.prefix), "--cache-dir", str(args.output/"native-cache"),
        "--export-prefix", prefix, "--strict", "--jobs", str(args.jobs),
        "--entry", candidate["procedure"],
    ]
    started = time.perf_counter()
    result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                            encoding="utf8", timeout=max(300, args.timeout))
    if result.returncode:
        raise RuntimeError(result.stderr.strip() or "native compiler failed")
    compiled = json.loads(result.stdout)
    export = prefix+candidate["procedure"]
    if export not in compiled.get("native_exports", []):
        raise RuntimeError("requested procedure is absent from native exports")
    if compiled.get("aliases"):
        raise RuntimeError("strict target module unexpectedly contains aliases")
    manifest = json.loads(Path(compiled["manifest"]).read_text())
    counters = manifest.get("counters")
    expected_counters = {public for _, public in benchmark.COUNTER_EXPORTS}
    if not isinstance(counters, dict) or not expected_counters.issubset(counters):
        raise RuntimeError("strict target module has no complete compiler counters")
    return {"prefix": prefix, "package": package_name(compiled["module"]),
            "module": compiled["module"], "manifest": compiled["manifest"],
            "counters": counters, "stats": compiled["stats"],
            "seconds": time.perf_counter()-started}


def build_timer(args):
    target = args.output/"procedure-timer.so"
    environment = dict(os.environ, PKG_CONFIG_PATH=str(args.prefix/"lib/pkgconfig"))
    flags = shlex.split(compiler.run(["pkg-config", "--cflags", "Singular"], env=environment))
    compiler.run(["c++", "-std=c++11", "-O2", "-shared", "-fPIC"]+flags+
                 [str(HERE/"native_compiler_procedure_timer.cc"), "-ldl", "-o", str(target)],
                 env=environment)
    return target


def timer_result(path):
    try:
        lines = path.read_text().splitlines()
        if len(lines) != 1:
            return None
        calls, nanoseconds, kind, library, procedure = lines[0].split("\t")
        return {"calls": int(calls), "nanoseconds": int(nanoseconds), "kind": kind,
                "library": library, "procedure": procedure}
    except (OSError, ValueError):
        return None


def run_case(args, timer, candidate, path, directory, source, counter_modules=None):
    directory.mkdir(parents=True, exist_ok=True)
    output_path, timing_path = directory/"stdout.txt", directory/"timing.tsv"
    compiler.atomic(timing_path, "")
    environment = dict(os.environ)
    environment["SINGULARPATH"] = ":".join(map(str, [args.prefix/"share/singular/LIB", path.parent]))
    environment["LD_PRELOAD"] = str(timer)
    environment["SINGULAR_BENCH_TIMING_PROFILE"] = str(timing_path)
    environment["SINGULAR_BENCH_TIMED_LIBRARY"] = candidate["library"]
    environment["SINGULAR_BENCH_TIMED_PROCEDURE"] = candidate["procedure"]
    command = [str(args.prefix/"bin/Singular"), "--ticks-per-sec=100", "-tqsr12345678",
               "--no-rc", "-c", "int tst_no_status=1;", "run.tst"]
    work_root = args.output/"work"
    work_root.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="procedure-", dir=work_root) as temporary:
        work = Path(temporary)/path.parent.name
        shutil.copytree(path.parent, work)
        compiler.atomic(work/"run.tst", source)
        started = time.perf_counter()
        process = None
        expired = threading.Event()
        with output_path.open("wb") as output:
            process = subprocess.Popen(command, cwd=work, env=environment,
                                       stdin=subprocess.DEVNULL, stdout=output,
                                       stderr=subprocess.STDOUT, start_new_session=True)

            def stop():
                expired.set()
                try:
                    os.killpg(process.pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass

            watchdog = threading.Timer(args.timeout, stop)
            watchdog.start()
            process.wait()
            watchdog.cancel()
            watchdog.join()
    cleaned_output = output_path
    counters = None
    counter_error = None
    if counter_modules is not None:
        cleaned_output = directory/"stdout-workload.txt"
        try:
            counters = benchmark.extract_compiler_counters(
                output_path, cleaned_output, counter_modules)
        except RuntimeError as exc:
            counter_error = str(exc)
            if not cleaned_output.exists():
                shutil.copyfile(output_path, cleaned_output)
    return {"elapsed": time.perf_counter()-started, "returncode": process.returncode,
            "timeout": expired.is_set(), "output": str(cleaned_output),
            "compiler_counters": counters, "compiler_counter_error": counter_error,
            "target": timer_result(timing_path)}


def compare_pair(baseline, native, expected=None):
    reasons = []
    if baseline["timeout"] or native["timeout"]:
        reasons.append("timeout")
    if baseline["returncode"] != native["returncode"] or baseline["returncode"]:
        reasons.append("return code")
    if benchmark.normalize(baseline["output"]) != benchmark.normalize(native["output"]):
        reasons.append("output mismatch")
    before, after = baseline.get("target"), native.get("target")
    if before is None or after is None:
        reasons.append("missing target timing")
    else:
        if before["kind"] != "interpreted":
            reasons.append("baseline target is not interpreted")
        if after["kind"] != "native":
            reasons.append("compiled target is not native")
        observed = (before["library"], before["procedure"])
        if observed != (after["library"], after["procedure"]):
            reasons.append("target identity mismatch")
        if expected is not None and expected != observed:
            reasons.append("unexpected target identity")
        if before["calls"] != after["calls"] or before["calls"] == 0:
            reasons.append("outer call count mismatch")
        if after["nanoseconds"] <= 0:
            reasons.append("zero compiled duration")
    counter_error = native.get("compiler_counter_error")
    counters = native.get("compiler_counters")
    if counter_error is not None:
        reasons.append("compiler counter error: "+counter_error)
    elif counters is None:
        reasons.append("missing compiler counters")
    elif after is not None:
        totals = counters["totals"]
        if totals["runtime_fallbacks"]:
            reasons.append("compiled target used interpreter fallback")
        if totals["native_errors"]:
            reasons.append("compiled target reported native errors")
        if (totals["wrapper_calls"] != after["calls"] or
                totals["native_completions"] != after["calls"]):
            reasons.append("compiler counter and target call counts differ")
    ratio = (before["nanoseconds"]/after["nanoseconds"]
             if not reasons and after["nanoseconds"] else None)
    return {"valid": not reasons, "reasons": reasons, "speedup": ratio}


def is_near_identical(speedup, tolerance):
    return speedup is not None and 1.0-tolerance <= speedup <= 1.0+tolerance


def needs_second_pair(comparison, tolerance):
    """Repeat only a valid first comparison with a material speed difference."""
    return (comparison.get("valid", False) and
            not is_near_identical(comparison.get("speedup"), tolerance))


def summarize(receipt, minimum_nanoseconds):
    qualified, invalid, near, measured_twice = [], [], 0, 0
    for name, record in receipt["results"].items():
        pairs = record.get("pairs", [])
        comparisons = [pair["comparison"] for pair in pairs]
        expected_pairs = 1 if record.get("near_identical") else 2
        if (record.get("error") or len(pairs) != expected_pairs or
                not comparisons or
                not all(item["valid"] for item in comparisons)):
            invalid.append(name)
            continue
        if record.get("near_identical"):
            near += 1
        if len(pairs) == 2:
            measured_twice += 1
        before = sum(pair["baseline"]["target"]["nanoseconds"] for pair in pairs)
        after = sum(pair["native"]["target"]["nanoseconds"] for pair in pairs)
        speedup = before/after if after else None
        record["combined_speedup"] = speedup
        record["timed_interpreted_nanoseconds"] = before
        record["timed_native_nanoseconds"] = after
        if speedup is not None and speedup >= 2.0 and before >= minimum_nanoseconds:
            qualified.append({"name": name, "speedup": speedup,
                              "pair_speedups": [item["speedup"] for item in comparisons],
                              "calls": [pair["baseline"]["target"]["calls"] for pair in pairs],
                              "test": record["candidate"]["selected_case"]["key"],
                              "private": record["candidate"]["private"],
                              "interpreted_nanoseconds": before, "native_nanoseconds": after})
    qualified.sort(key=lambda value: (-value["speedup"], value["name"]))
    return {"candidate_procedures": len(receipt["candidates"]),
            "completed_procedures": len(receipt["results"]),
            "near_identical_after_one_pair": near, "measured_twice": measured_twice,
            "invalid": invalid, "at_least_2x": qualified}


def input_tree_identity(root):
    """Content/metadata identity for exactly the directory copied by run_case."""
    root = Path(root).resolve()
    count = 0

    def node(path, active):
        nonlocal count
        status = os.lstat(path)
        metadata = [stat.S_IMODE(status.st_mode), status.st_mtime_ns]
        if stat.S_ISLNK(status.st_mode):
            target = os.readlink(path)
            try:
                resolved = Path(os.path.realpath(path))
                target_value = node(resolved, active)
            except (OSError, RuntimeError):
                target_value = ["unavailable"]
            return ["symlink", metadata, target, target_value]
        if stat.S_ISDIR(status.st_mode):
            identity = (status.st_dev, status.st_ino)
            if identity in active:
                return ["directory-cycle", metadata]
            descendants = []
            next_active = active | {identity}
            for name in sorted(os.listdir(path)):
                descendants.append([name, node(path/name, next_active)])
            return ["directory", metadata, descendants]
        if stat.S_ISREG(status.st_mode):
            count += 1
            return ["file", metadata, status.st_size, compiler.file_digest(path)]
        return ["special", metadata, stat.S_IFMT(status.st_mode), status.st_rdev]

    payload = node(root, set())
    return {"root": str(root), "regular_files": count,
            "digest": compiler.digest(payload)}


def compiler_abi_identity(args, cxx):
    """Use the translator's validated ABI snapshot as receipt provenance."""
    snapshot = compiler.load_build_configuration(
        args.output/"native-cache", args.prefix, cxx, [], Counter())
    return {"request": snapshot["request"], "identities": snapshot["identities"],
            "compiler_version": snapshot["compiler_version"]}


def configuration(args, candidates):
    inputs = [args.evidence/"coverage.json"]+sorted(args.evidence.glob("profiles-*.json"))
    library_sources = sorted({Path(candidate["library_path"]).resolve()
                              for candidate in candidates})
    test_sources = sorted({Path(candidate["selected_case"]["test"]).resolve()
                           for candidate in candidates})
    input_directories = sorted({path.parent for path in test_sources})
    compiler_directory = Path(compiler.__file__).resolve().parent
    compiler_cxx = os.environ.get("CXX", "c++")
    compiler_abi = compiler_abi_identity(args, compiler_cxx)
    timer_abi = (compiler_abi if compiler_cxx == "c++" else
                 compiler_abi_identity(args, "c++"))
    return {"format": FORMAT, "suite": args.suite, "prefix": str(args.prefix),
            "procedure_filter": args.procedure,
            "candidates": [candidate["name"] for candidate in candidates],
            "near_identical_tolerance": args.near_identical,
            "minimum_target_nanoseconds": int(args.minimum_target_ms*1_000_000),
            "timeout": args.timeout, "jobs": args.jobs,
            "implementation": {
                "benchmark": compiler.file_digest(Path(__file__)),
                "benchmark_helper": compiler.file_digest(Path(benchmark.__file__)),
                "timer": compiler.file_digest(HERE/"native_compiler_procedure_timer.cc"),
                "compiler": compiler.file_digest(Path(compiler.__file__)),
                "compiler_version": compiler.VERSION,
                "native_runtime": compiler.file_digest(compiler_directory/"native_runtime.h"),
                "table": compiler.file_digest(compiler.TABLE),
                "singular": compiler.file_digest(args.prefix/"bin/Singular"),
                "compiler_abi": compiler_abi,
                "timer_abi": timer_abi,
            },
            "evidence": {str(path): compiler.file_digest(path) for path in inputs},
            "library_sources": {str(path): compiler.file_digest(path)
                                for path in library_sources},
            "test_sources": {str(path): compiler.file_digest(path)
                             for path in test_sources},
            "test_input_trees": {str(path): input_tree_identity(path)
                                 for path in input_directories},
            "installed_library_tree": input_tree_identity(
                args.prefix/"share/singular/LIB")}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--prefix", type=Path, required=True)
    parser.add_argument("--evidence", type=Path, required=True,
                        help="coverage/profile directory from native_compiler_benchmark.py")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--suite", choices=("short", "new"), default="short")
    parser.add_argument("--procedure", help="optional regular expression selecting qualified names")
    parser.add_argument("--near-identical", type=float, default=0.10,
                        help="skip the second pair when the first ratio is within this fraction of 1")
    parser.add_argument("--minimum-target-ms", type=float, default=0.0,
                        help="minimum aggregate interpreted target time for the >=2x list")
    parser.add_argument("--timeout", type=int, default=600)
    parser.add_argument("--jobs", type=int, default=compiler.DEFAULT_JOBS)
    parser.add_argument("--retry-invalid", action="store_true",
                        help="rerun prior errors or invalid comparisons")
    args = parser.parse_args()
    args.prefix, args.evidence, args.output = (args.prefix.resolve(), args.evidence.resolve(),
                                               args.output.resolve())
    if not 0 <= args.near_identical < 1 or args.minimum_target_ms < 0 or args.jobs < 1:
        parser.error("invalid tolerance, timing floor, or job count")
    args.output.mkdir(parents=True, exist_ok=True)
    candidates, denominator = discover(args.evidence, args.suite)
    if args.procedure:
        candidates = [candidate for candidate in candidates
                      if re.search(args.procedure, candidate["name"])]
    denominator["selected_benchmark_candidate_procedures"] = len(candidates)
    config = configuration(args, candidates)
    receipt_path = args.output/("procedure-benchmark-"+args.suite+".json")
    if receipt_path.exists():
        receipt = json.loads(receipt_path.read_text())
        if receipt.get("configuration") != config:
            raise RuntimeError("existing procedure benchmark has a different configuration")
    else:
        receipt = {"format": FORMAT, "configuration": config, "denominator": denominator,
                   "candidates": candidates, "results": {}, "summary": {}}
        benchmark.save(receipt_path, receipt)
    timer = build_timer(args)
    for index, candidate in enumerate(candidates, 1):
        name = candidate["name"]
        if name in receipt["results"]:
            old = receipt["results"][name]
            comparisons = [pair.get("comparison", {}) for pair in old.get("pairs", [])]
            invalid = (old.get("error") or not comparisons or
                       not all(item.get("valid") for item in comparisons))
            if not invalid or not args.retry_invalid:
                continue
            del receipt["results"][name]
        slug = hashlib.sha256(name.encode()).hexdigest()[:12]
        record = {"candidate": candidate, "pairs": []}
        try:
            compiled = compile_target(args, candidate)
            record["compiled"] = compiled
            path = Path(candidate["selected_case"]["test"])
            source = path.read_text()
            native_source = inject_target(source, candidate, compiled)
            counter_modules = [{"prefix": compiled["prefix"],
                                "package": compiled["package"],
                                "counters": compiled["counters"]}]
            native_source = benchmark.instrument_compiler_counters(
                native_source, counter_modules)
            fixture = args.output/"fixtures"/slug
            compiler.atomic(fixture/"baseline.tst", source)
            compiler.atomic(fixture/"native.tst", native_source)
            first = {
                "baseline": run_case(args, timer, candidate, path,
                                     args.output/"runs"/slug/"first"/"baseline", source),
                "native": run_case(args, timer, candidate, path,
                                   args.output/"runs"/slug/"first"/"native", native_source,
                                   counter_modules),
            }
            expected = (candidate["library"], candidate["procedure"])
            first["comparison"] = compare_pair(first["baseline"], first["native"], expected)
            record["pairs"].append(first)
            if first["comparison"]["valid"] and is_near_identical(
                    first["comparison"]["speedup"], args.near_identical):
                record["near_identical"] = True
            elif needs_second_pair(first["comparison"], args.near_identical):
                second = {
                    "native": run_case(args, timer, candidate, path,
                                       args.output/"runs"/slug/"second"/"native", native_source,
                                       counter_modules),
                    "baseline": run_case(args, timer, candidate, path,
                                         args.output/"runs"/slug/"second"/"baseline", source),
                }
                second["comparison"] = compare_pair(
                    second["baseline"], second["native"], expected)
                record["pairs"].append(second)
        except (OSError, RuntimeError, subprocess.TimeoutExpired) as exc:
            record["error"] = str(exc)
        receipt["results"][name] = record
        receipt["summary"] = summarize(receipt, config["minimum_target_nanoseconds"])
        benchmark.save(receipt_path, receipt)
        ratios = [pair["comparison"]["speedup"] for pair in record["pairs"]
                  if pair["comparison"]["speedup"] is not None]
        print("PROCEDURE", index, "/", len(candidates), name,
              "ratios", [round(value, 3) for value in ratios],
              "pairs", len(record["pairs"]), "error", record.get("error", "none"), flush=True)
    receipt["summary"] = summarize(receipt, config["minimum_target_nanoseconds"])
    benchmark.save(receipt_path, receipt)
    print(json.dumps(receipt["summary"], indent=2), flush=True)


if __name__ == "__main__":
    main()
