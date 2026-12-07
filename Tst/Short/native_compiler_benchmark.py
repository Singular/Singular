#!/usr/bin/env python3
"""Opt-in compiler coverage and paired benchmarks; never changes installed LIBs.

All generated files, profiles and compiler caches live under --output.
Profiling is a separate, untimed run using an optional LD_PRELOAD observer.
No installed interpreter/library files or normal dispatch hooks are modified.
"""

import argparse
from collections import Counter
import hashlib
import importlib.util
import json
import math
import os
from pathlib import Path
import re
import shlex
import shutil
import signal
import stat
import statistics
import subprocess
import threading
import time

ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location("singular2cpp", ROOT/"Singular/compiler/singular2cpp.py")
compiler = importlib.util.module_from_spec(spec)
spec.loader.exec_module(compiler)
LEX = re.compile(r'//[^\n]*|/\*[\s\S]*?\*/|"(?:\\[\s\S]|[^"\\])*"|[A-Za-z_][A-Za-z_0-9]*|[^\s]', re.S)
WALL_START = "nativeCompilerBenchmarkWallStart_d4f09e81"
WALL_STOP = "nativeCompilerBenchmarkWallStop_d4f09e81"
WALL_SENTINEL = re.compile(
    rb"__SNATIVE_BENCH_WALL_D4F09E81_NS__([0-9]+)__END__")
TIMING_FORMAT = "singular-native-in-process-wall-v1"
WALL_RECEIPT_FORMAT = "singular-native-wall-receipt-v2"
WALL_CASE_PROVENANCE_FORMAT = "singular-native-wall-case-provenance-v1"
COUNTER_PREFIX = "__SNATIVE_BENCH_COUNTER_D4F09E81__"
COUNTER_SENTINEL = re.compile(
    rb"__SNATIVE_BENCH_COUNTER_D4F09E81__([0-9]+)__(0|1)__"
    rb"([0-9]+)__([0-9]+)__([0-9]+)__([0-9]+)__END__(?:\r?\n)")
COUNTER_FORMAT = "singular-native-runtime-counters-v1"
COUNTER_EXPORTS = (
    ("wrapper_calls", "compilerCalls"),
    ("native_completions", "compilerNativeCalls"),
    ("runtime_fallbacks", "compilerFallbacks"),
    ("native_errors", "compilerErrors"),
)
IDENTIFIER = re.compile(r"[A-Za-z_][A-Za-z_0-9]*\Z")


def save(path, value):
    compiler.save_json(path, value)


def benchmark_file_identity(path):
    """Content identity for one benchmark input, retaining logical resolution."""
    logical = Path(os.path.abspath(os.fspath(path)))
    resolved = Path(os.path.realpath(logical))
    return {"logical": str(logical), "resolved": str(resolved),
            "digest": compiler.file_digest(resolved)}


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
                target_value = node(Path(os.path.realpath(path)), active)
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
    """Validated compiler/linker/runtime identity for current shared objects."""
    snapshot = compiler.load_build_configuration(
        args.output/"native-cache", args.prefix, cxx, [], Counter())
    return {"request": snapshot["request"],
            "identities": snapshot["identities"],
            "compiler_version": snapshot["compiler_version"]}


def timing_implementation_identity(args):
    """Inputs shared by every wall-timing case in one versioned receipt."""
    compiler_directory = Path(compiler.__file__).resolve().parent
    compiler_cxx = os.environ.get("CXX", "c++")
    compiler_abi = compiler_abi_identity(args, compiler_cxx)
    timer_abi = (compiler_abi if compiler_cxx == "c++" else
                 compiler_abi_identity(args, "c++"))
    return {
        "prefix": str(args.prefix.resolve()),
        "repetitions": args.repetitions,
        "timeout": args.timeout,
        "random_seed": 12345678,
        "ticks_per_second": 100,
        "timing_format": TIMING_FORMAT,
        "counter_format": COUNTER_FORMAT,
        "benchmark": benchmark_file_identity(Path(__file__)),
        "wall_timer_source": benchmark_file_identity(
            Path(__file__).with_name("native_compiler_wall_timer.cc")),
        "wall_timer_module": benchmark_file_identity(
            args.output/"native_compiler_wall_timer.so"),
        "profile_source": benchmark_file_identity(
            Path(__file__).with_name("native_compiler_profile.cc")),
        "profile_module": benchmark_file_identity(args.output/"profile.so"),
        "compiler": benchmark_file_identity(Path(compiler.__file__)),
        "compiler_version": compiler.VERSION,
        "compiler_abi": compiler_abi,
        "timer_abi": timer_abi,
        "native_runtime": benchmark_file_identity(
            compiler_directory/"native_runtime.h"),
        "table": benchmark_file_identity(compiler.TABLE),
        "singular": benchmark_file_identity(args.prefix/"bin/Singular"),
        "installed_library_tree": input_tree_identity(
            args.prefix/"share/singular/LIB"),
    }


def load_wall_receipt(path, implementation=None):
    """Load only the versioned receipt shape; legacy lists are never reused."""
    path = Path(path)
    if not path.exists():
        return {"format": WALL_RECEIPT_FORMAT,
                "implementation": implementation, "records": []}
    try:
        value = json.loads(path.read_text())
    except (OSError, ValueError, UnicodeError) as exc:
        raise RuntimeError("cannot read wall timing receipt "+str(path)+": "+str(exc)) from exc
    if (not isinstance(value, dict) or
            value.get("format") != WALL_RECEIPT_FORMAT or
            not isinstance(value.get("implementation"), dict) or
            not isinstance(value.get("records"), list)):
        raise RuntimeError(
            "legacy or incompatible wall timing receipt "+str(path)+
            "; archive or remove it before rerunning timings")
    if implementation is not None and value["implementation"] != implementation:
        raise RuntimeError(
            "wall timing implementation provenance changed for "+str(path)+
            "; archive or remove it before rerunning timings")
    return value


def dynamic_dispatch_targets(index):
    """Find procedures whose LANG_SINGULAR body is used by branchTo/Method.

    branchTo deliberately interprets the selected body and cannot dispatch a
    LANG_C replacement. Keep these source names unchanged in the benchmark;
    their prefixed native entries remain available for direct measurements.
    """
    procedures = set(index["procedures"])
    bodies = [[token for token, _ in proc["body"]]
              for proc in index["procedures"].values()]
    uses_method_installer = any("installMethod" in body for body in bodies)
    targets = set()
    if uses_method_installer:
        for body in bodies:
            for token in body:
                if len(token) >= 2 and token[0] == token[-1] == '"':
                    candidate = token[1:-1]
                    if candidate in procedures:
                        targets.add(candidate)
    for body in bodies:
        for position, token in enumerate(body):
            if token != "branchTo" or position+1 >= len(body) or body[position+1] != "(":
                continue
            depth, arguments, current = 0, [], []
            for value in body[position+1:]:
                if value == "(":
                    depth += 1
                    if depth > 1:
                        current.append(value)
                elif value == ")":
                    depth -= 1
                    if depth == 0:
                        arguments.append(current)
                        break
                    current.append(value)
                elif value == "," and depth == 1:
                    arguments.append(current)
                    current = []
                else:
                    current.append(value)
            if arguments and len(arguments[-1]) == 1 and arguments[-1][0] in procedures:
                targets.add(arguments[-1][0])
    return sorted(targets)


def scan(args):
    library_dir = args.prefix/"share/singular/LIB"
    closure = compiler.Closure(compiler.cache_namespace(args.output/"scan-cache"), [library_dir])
    libraries = {}
    for path in sorted(library_dir.glob("*.lib")):
        entry = {"path": str(path), "procedures": {}, "imports": []}
        libraries[path.name] = entry
        try:
            index = closure.library(str(path))
            entry["imports"] = index["imports"]
            entry["dynamic_dispatch_targets"] = dynamic_dispatch_targets(index)
        except (compiler.CompileError, UnicodeError) as exc:
            entry["index_error"] = str(exc)
            continue
        for name, proc in index["procedures"].items():
            closure.nodes = {}
            result = {"private": proc["private"]}
            entry["procedures"][name] = result
            try:
                node = closure.visit(str(path), name)
                closure.generate()
                result.update(native=True, parameters=node["params"], result=node["result"])
            except (compiler.CompileError, RecursionError) as exc:
                result.update(native=False, reason=str(exc))
        print("SCAN", path.name, sum(p["native"] for p in entry["procedures"].values()),
              "/", len(entry["procedures"]), flush=True)
    save(args.output/"coverage.json", libraries)
    return libraries


def cases(args):
    result = []
    for suite in args.suite:
        if suite == "absfact-loop":
            fixture = args.output/"micro/absfact_loop.tst"
            compiler.atomic(fixture, '''LIB "absfact.lib";
proc benchProbe(poly p) { return(Absfact::variableWithSmallestPositiveDegree(p)); }
ring r=0,(x,y,z,t),dp;
poly p=(x+y+z+t)^8;
int total=0;
for (int k=0;k<20000;k++) { total=total+benchProbe(p); }
print(total);
$
''')
            paths = [fixture]
        elif suite == "ellipticcovers":
            paths = [ROOT/"Tst/Manual/ellipticcovers.tst"]
        else:
            listing = ROOT/"Tst"/("Short/ok_s.lst" if suite == "short" else "New.lst")
            paths = []
            for line in listing.read_text().splitlines():
                item = line.split(";", 1)[0].strip()
                if item:
                    paths.append(listing.parent/(item if item.endswith(".tst") else item+".tst"))
        for i, path in enumerate(paths):
            result.append((suite, f"{i:03d}_{path.stem}", path))
    return [r for r in result if not args.case or re.search(args.case, r[1])]


def instrument_wall_timing(source):
    """Bracket executable source, ignoring terminators in strings/comments."""
    terminator = next((match for match in LEX.finditer(source)
                       if match.group() == "$"), None)
    stop = WALL_STOP+"();\n"
    if terminator is None:
        if source and not source.endswith("\n"):
            source += "\n"
        source += stop
    else:
        source = source[:terminator.start()]+stop+source[terminator.start():]
    return WALL_START+"();\n"+source


def extract_wall_timing(raw, cleaned):
    """Extract exactly one timer sentinel and preserve all other output bytes."""
    data = Path(raw).read_bytes()
    matches = list(WALL_SENTINEL.finditer(data))
    if len(matches) != 1:
        raise RuntimeError(
            "expected exactly one in-process wall timer sentinel, found " +
            str(len(matches)))
    match = matches[0]
    Path(cleaned).write_bytes(data[:match.start()]+data[match.end():])
    return int(match.group(1))/1_000_000_000.0


def instrument_compiler_counters(source, modules):
    """Append counter snapshots to an untimed treatment-profile source."""
    probes = []
    for slot, module in enumerate(modules):
        counters = module["counters"]
        identifiers = [counters[public] for _, public in COUNTER_EXPORTS]
        if any(IDENTIFIER.fullmatch(name) is None for name in identifiers):
            raise RuntimeError("invalid generated compiler counter identifier")
        package = module["package"]
        qualified = [package+"::"+name for name in identifiers]
        values = '+"__"+'.join("string("+name+"())" for name in qualified)
        marker = COUNTER_PREFIX+str(slot)
        probes.append(
            "if(defined("+package+")){print("+json.dumps(marker+"__1__")+
            "+"+values+"+"+json.dumps("__END__")+");}else{print("+
            json.dumps(marker+"__0__0__0__0__0__END__")+");}\n")
    if not probes:
        return source
    probe = "".join(probes)
    terminator = next((match for match in LEX.finditer(source)
                       if match.group() == "$"), None)
    if terminator is None:
        if source and not source.endswith("\n"):
            source += "\n"
        return source+probe
    return source[:terminator.start()]+probe+source[terminator.start():]


def extract_compiler_counters(raw, cleaned, modules):
    """Strip and validate exact per-module counter markers."""
    data = Path(raw).read_bytes()
    matches = list(COUNTER_SENTINEL.finditer(data))
    pieces, position = [], 0
    for match in matches:
        pieces.append(data[position:match.start()])
        position = match.end()
    pieces.append(data[position:])
    Path(cleaned).write_bytes(b"".join(pieces))

    by_slot = {}
    for match in matches:
        slot = int(match.group(1))
        if slot in by_slot:
            raise RuntimeError("duplicate compiler counter marker for slot "+str(slot))
        by_slot[slot] = tuple(int(match.group(i)) for i in range(2, 7))
    expected = set(range(len(modules)))
    actual = set(by_slot)
    if actual != expected:
        raise RuntimeError(
            "compiler counter marker slots differ: expected "+str(sorted(expected))+
            ", found "+str(sorted(actual)))

    totals = {field: 0 for field, _ in COUNTER_EXPORTS}
    result = []
    for slot, module in enumerate(modules):
        loaded, *values = by_slot[slot]
        if not loaded:
            raise RuntimeError("expected compiler module was not loaded: "+module["prefix"])
        counts = dict(zip((field for field, _ in COUNTER_EXPORTS), values))
        if counts["wrapper_calls"] != (
                counts["native_completions"]+counts["runtime_fallbacks"]+
                counts["native_errors"]):
            raise RuntimeError("compiler counter invariant failed for "+module["prefix"])
        for field in totals:
            totals[field] += counts[field]
        entry = {key: value for key, value in module.items() if key != "counters"}
        entry.update(loaded=True, **counts)
        result.append(entry)
    if totals["wrapper_calls"] != (totals["native_completions"]+
                                    totals["runtime_fallbacks"]+
                                    totals["native_errors"]):
        raise RuntimeError("aggregate compiler counter invariant failed")
    return {"format": COUNTER_FORMAT, "modules": result, "totals": totals}


COUNTER_MODULE_IDENTITY_FIELDS = (
    "library", "kind", "prefix", "package", "counter_exports", "manifest", "module",
)


def counter_module_identity(value):
    if not isinstance(value, dict):
        return None
    return {field: value.get(field) for field in COUNTER_MODULE_IDENTITY_FIELDS}


def validate_compiler_counter_evidence(evidence, expected_modules=None):
    """Validate persisted counter evidence independently of its producer.

    Receipts are long-lived and may have been produced by an older or broken
    benchmark.  The report must not trust aggregate totals alone: every loaded
    module and the aggregate must partition wrapper calls into exactly one of
    native completion, interpreter fallback, or native error.
    """
    errors = []
    fields = tuple(field for field, _ in COUNTER_EXPORTS)

    if not isinstance(evidence, dict):
        return None, [], ["missing compiler counter evidence"]
    if evidence.get("format") != COUNTER_FORMAT:
        errors.append("unexpected compiler counter evidence format")
    modules = evidence.get("modules")
    if not isinstance(modules, list):
        errors.append("compiler counter modules are missing or malformed")
        modules = []

    def counts(value, label):
        if not isinstance(value, dict):
            errors.append(label+" counters are missing or malformed")
            return None
        result = {}
        for field in fields:
            number = value.get(field)
            if (not isinstance(number, int) or isinstance(number, bool) or
                    number < 0):
                errors.append(label+" "+field+" is not a non-negative integer")
                return None
            result[field] = number
        if result["wrapper_calls"] != (result["native_completions"]+
                                        result["runtime_fallbacks"]+
                                        result["native_errors"]):
            errors.append(label+" counter invariant failed")
        return result

    module_counts = []
    summed = Counter()
    for index, module in enumerate(modules):
        label = "compiler counter module "+str(index)
        if not isinstance(module, dict):
            errors.append(label+" is malformed")
            continue
        identity = module.get("prefix") or module.get("library")
        if isinstance(identity, str) and identity:
            label += " ("+identity+")"
        if module.get("loaded") is not True:
            errors.append(label+" was not loaded")
        value = counts(module, label)
        if value is not None:
            module_counts.append((module, value))
            summed.update(value)

    if expected_modules is not None:
        expected_identities = [counter_module_identity(module)
                               for module in expected_modules]
        actual_identities = [counter_module_identity(module) for module in modules]
        prefixes = [identity.get("prefix") for identity in actual_identities
                    if identity is not None]
        if len(prefixes) != len(set(prefixes)):
            errors.append("compiler counter module prefixes are not unique")
        if actual_identities != expected_identities:
            errors.append(
                "compiler counter module identities do not match the current treatment")

    totals = counts(evidence.get("totals"), "aggregate compiler")
    if totals is not None and dict(summed) != totals:
        # Counter() omits zero fields, so compare the complete field set.
        complete_sum = {field: summed[field] for field in fields}
        if complete_sum != totals:
            errors.append("aggregate compiler counters do not equal module counters")
    return totals, module_counts, errors


def summarize_runtime_counter_evidence(records):
    """Aggregate only the selected cases and derive native-timing validity."""
    totals = Counter()
    valid_cases = 0
    failures = []
    invalid_reasons = []
    for record in records:
        key = record.get("key", "<unknown>")
        profile = record.get("profile")
        if not isinstance(profile, dict):
            reason = "missing treatment-profile result"
            failures.append({"key": key, "error": reason})
            invalid_reasons.append({"key": key, "reason": reason})
            continue
        if profile.get("timeout"):
            reason = "treatment-profile run timed out"
            failures.append({"key": key, "error": reason})
            invalid_reasons.append({"key": key, "reason": reason})
            continue
        if profile.get("returncode") != 0:
            reason = "treatment-profile process did not exit successfully"
            failures.append({"key": key, "error": reason})
            invalid_reasons.append({"key": key, "reason": reason})
            continue
        counter_error = profile.get("compiler_counter_error")
        if counter_error is not None:
            reason = "compiler counter error: "+str(counter_error)
            failures.append({"key": key, "error": reason})
            invalid_reasons.append({"key": key, "reason": reason})
            continue
        values, modules, errors = validate_compiler_counter_evidence(
            profile.get("compiler_counters"),
            record.get("_expected_counter_modules"))
        if errors:
            reason = "; ".join(errors)
            failures.append({"key": key, "error": reason})
            invalid_reasons.extend({"key": key, "reason": error}
                                   for error in errors)
            continue
        valid_cases += 1
        totals.update(values)
        for module, counts in modules:
            identity = module.get("prefix") or module.get("library") or "module"
            if counts["runtime_fallbacks"]:
                invalid_reasons.append({
                    "key": key,
                    "reason": (str(identity)+" used "+
                               str(counts["runtime_fallbacks"])+
                               " interpreter fallback(s)"),
                })
            if counts["native_errors"]:
                invalid_reasons.append({
                    "key": key,
                    "reason": (str(identity)+" reported "+
                               str(counts["native_errors"])+" native error(s)"),
                })
    return {
        "valid_cases": valid_cases,
        "failures": failures,
        "totals": {field: totals[field] for field, _ in COUNTER_EXPORTS},
        "compiler_wrapper_evidence_issues": invalid_reasons,
    }


def timing_record_complete(record, repetitions):
    """Return whether a receipt has exactly the requested complete pairs."""
    runs = record.get("runs")
    if not isinstance(runs, list) or len(runs) != repetitions:
        return False
    required = ("elapsed", "output", "returncode", "timing_error", "timeout",
                "timing_format")
    for pair in runs:
        if not isinstance(pair, dict):
            return False
        for mode in ("baseline", "native"):
            result = pair.get(mode)
            if (not isinstance(result, dict) or
                    any(field not in result for field in required)):
                return False
            elapsed = result["elapsed"]
            if (result["timing_format"] != TIMING_FORMAT or
                    not isinstance(elapsed, (int, float)) or
                    isinstance(elapsed, bool) or not math.isfinite(elapsed) or
                    elapsed < 0):
                return False
    return True


def timing_record_valid_for_retry(record, repetitions, expected_modules=None):
    """Return whether --retry-failures may safely retain this selected record."""
    profile = record.get("profile")
    if (not isinstance(profile, dict) or profile.get("timeout") or
            profile.get("returncode") != 0 or
            profile.get("compiler_counter_error") is not None or
            not timing_record_complete(record, repetitions)):
        return False
    _, _, counter_errors = validate_compiler_counter_evidence(
        profile.get("compiler_counters"), expected_modules)
    if counter_errors:
        return False
    return all(
        normalize(pair["baseline"]["output"]) ==
        normalize(pair["native"]["output"]) and
        pair["baseline"]["returncode"] == pair["native"]["returncode"] == 0 and
        pair["baseline"].get("timing_error") is None and
        pair["native"].get("timing_error") is None and
        not pair["baseline"]["timeout"] and not pair["native"]["timeout"]
        for pair in record["runs"])


def build_wall_timer(args):
    """Build the benchmark support module outside every timed interval."""
    env = dict(os.environ, PKG_CONFIG_PATH=str(args.prefix/"lib/pkgconfig"))
    flags = shlex.split(compiler.run(["pkg-config", "--cflags", "Singular"], env=env))
    libraries = shlex.split(compiler.run(["pkg-config", "--libs", "Singular"], env=env))
    target = args.output/"native_compiler_wall_timer.so"
    compiler.run(["c++", "-std=c++11", "-O2", "-shared", "-fPIC",
                  "-DDYNAMIC_VERSION"]+flags+
                 [str(Path(__file__).with_name("native_compiler_wall_timer.cc")),
                  "-o", str(target)]+libraries)
    return target


def run_case(args, path, directory, profile=False, prelude="", source=None, timed=False,
             counter_modules=None):
    directory.mkdir(parents=True, exist_ok=True)
    if counter_modules is not None and (timed or not profile):
        raise ValueError("compiler counters belong only to untimed profile runs")
    # Copy test data into a private working directory. Some tests write fixed
    # filenames; no generated files should land in a source checkout.
    # Every invocation gets an independent filesystem image. Several CI tests
    # create fixed-name files, so sharing one copied Short directory across
    # tests, modes, or repetitions can change later inputs. Copying and cleanup
    # happen outside the in-process timer interval.
    work_root = directory/"work"
    if work_root.exists():
        shutil.rmtree(work_root)
    work = work_root/path.parent.name
    shutil.copytree(path.parent, work)
    if source is None:
        source = path.read_text()
    if counter_modules is not None:
        source = instrument_compiler_counters(source, counter_modules)
    if timed:
        source = instrument_wall_timing(source)
        timer = args.output/"native_compiler_wall_timer.so"
        prelude = 'LIB '+json.dumps(str(timer))+";"+prelude
    compiler.atomic(work/"run.tst", source)
    env = dict(os.environ)
    dirs = [args.prefix/"share/singular/LIB", path.parent]
    env["SINGULARPATH"] = ":".join(map(str, dirs))
    if profile:
        env["LD_PRELOAD"] = str(args.output/"profile.so")
        env["SINGULAR_BENCH_PROFILE"] = str(directory/"calls.tsv")
        compiler.atomic(directory/"calls.tsv", "")
    else:
        env.pop("SINGULAR_BENCH_PROFILE", None)
    command = [str(args.prefix/"bin/Singular"), "--ticks-per-sec=100", "-tqsr12345678", "--no-rc",
               "-c", "int tst_no_status=1;"+prelude, "run.tst"]
    start = time.perf_counter()
    proc = None
    expired = threading.Event()
    try:
        with (directory/"stdout.txt").open("wb") as output:
            proc = subprocess.Popen(command, cwd=work, env=env, stdin=subprocess.DEVNULL,
                                    stdout=output, stderr=subprocess.STDOUT, start_new_session=True)
            def stop():
                expired.set()
                try:
                    os.killpg(proc.pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
            watchdog = threading.Timer(args.timeout, stop)
            watchdog.start()
            proc.wait()
            watchdog.cancel()
            watchdog.join()
    finally:
        shutil.rmtree(work_root, ignore_errors=True)
        timeout = expired.is_set()
    process_elapsed = time.perf_counter()-start
    raw_output = directory/"stdout.txt"
    timing_error = None
    counter_error = None
    counter_values = None
    if timed:
        clean_output = directory/"stdout-workload.txt"
        try:
            elapsed = extract_wall_timing(raw_output, clean_output)
        except RuntimeError as exc:
            elapsed = None
            timing_error = str(exc)
            shutil.copyfile(raw_output, clean_output)
        output = clean_output
    elif counter_modules is not None:
        elapsed = process_elapsed
        clean_output = directory/"stdout-profile.txt"
        try:
            counter_values = extract_compiler_counters(
                raw_output, clean_output, counter_modules)
        except RuntimeError as exc:
            counter_error = str(exc)
            if not clean_output.exists():
                shutil.copyfile(raw_output, clean_output)
        output = clean_output
    else:
        elapsed = process_elapsed
        output = raw_output
    counts = Counter()
    if profile and (directory/"calls.tsv").exists():
        # Anonymous procedure names can contain their multiline source header.
        pattern = r"^(\d+)\t(interpreted|native|other)\t([^\t]*)\t(.*?)\t(public|private)$"
        for count, kind, lib, name, visibility in re.findall(
                pattern, (directory/"calls.tsv").read_text(), re.M | re.S):
            counts[kind+"|"+Path(lib).name+"::"+name+"|"+visibility] += int(count)
    return {"elapsed": elapsed, "process_elapsed": process_elapsed,
            "timing_format": TIMING_FORMAT if timed else None,
            "timing_error": timing_error, "returncode": proc.returncode,
            "compiler_counters": counter_values,
            "compiler_counter_error": counter_error,
            "timeout": timeout, "calls": dict(counts), "output": str(output),
            "raw_output": str(raw_output)}


def profile(args):
    receipt = args.output/("profiles-"+"-".join(args.suite)+".json")
    results = json.loads(receipt.read_text()) if receipt.exists() else []
    completed = {(r["suite"], r["key"]) for r in results}
    for suite, key, path in cases(args):
        if (suite, key) in completed:
            continue
        result = run_case(args, path, args.output/"profiles"/suite/key, profile=True)
        result.update(suite=suite, key=key, test=str(path))
        results.append(result)
        save(receipt, results)
        print("PROFILE", suite, key, round(result["elapsed"], 3),
              "calls", sum(result["calls"].values()), "timeout", result["timeout"], flush=True)


def read_profiles(args, selected=True):
    profiles = []
    for path in sorted(args.output.glob("profiles-*.json"), key=lambda p: p.stat().st_mtime_ns):
        profiles += json.loads(path.read_text())
    # Multiple invocations may select overlapping suites; latest file wins.
    result = {(r["suite"], r["key"]): r for r in profiles}
    if selected:
        wanted = {(suite, key) for suite, key, _ in cases(args)}
        result = {key: value for key, value in result.items() if key in wanted}
    return result


def build(args):
    coverage = json.loads((args.output/"coverage.json").read_text())
    libraries = {key.split("|", 2)[1].split("::")[0]
                 for result in read_profiles(args).values() for key in result["calls"]
                 if key.startswith("interpreted|")}
    libraries -= {"", "tst.lib", "standard.lib"}
    receipt = args.output/"builds.json"
    results = json.loads(receipt.read_text()) if args.library and receipt.exists() else {}
    for library in sorted(libraries):
        if args.library and library not in args.library:
            continue
        info = coverage.get(library)
        if info is None or "index_error" in info:
            results[library] = {"error": "library indexing failed" if info else "not an installed library"}
            continue
        # Benchmark native code only. User-facing compileLib deliberately emits
        # aliases for unsupported public procedures, but merely loading such a
        # mixed module installs/copies those aliases and contaminates timings.
        # Select every supported public root explicitly and use strict mode.
        public = [name for name, p in info["procedures"].items()
                  if p["native"] and not p["private"]]
        private = [name for name, p in info["procedures"].items() if p["native"] and p["private"]]
        variants = []
        if public:
            variants.append(("public", public))
        if private:
            variants.append(("helpers", private))
        records = []
        for kind, roots in variants:
            prefix = "nb_"+hashlib.sha256((library+kind).encode()).hexdigest()[:10]+"_"
            command = ["python3", str(ROOT/"Singular/compiler/singular2cpp.py"), info["path"],
                       "--singular-prefix", str(args.prefix), "--cache-dir", str(args.output/"native-cache"),
                       "--export-prefix", prefix, "--strict", "--jobs", str(args.jobs)]
            for root in roots:
                command += ["--entry", root]
            record = {"kind": kind, "prefix": prefix}
            for phase in ("cold", "warm"):
                start = time.perf_counter()
                proc = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE, encoding="utf8")
                record[phase+"_seconds"] = time.perf_counter()-start
                if proc.returncode:
                    record["error"] = proc.stderr
                    break
                record[phase] = json.loads(proc.stdout)
            records.append(record)
        results[library] = {"modules": records}
        save(args.output/"builds.json", results)
        print("BUILD", library, [(r["kind"], round(r["cold_seconds"], 3), r.get("error", "ok"))
                                 for r in records], flush=True)
    save(args.output/"builds.json", results)


SYNTHETIC_FORMAT = "singular-native-synthetic-build-v1"


def synthetic_path_identity(path):
    """Stat-only executable identity: receipt checks must not run build probes."""
    logical = Path(os.path.abspath(os.fspath(path)))
    try:
        link_stat = os.lstat(logical)
    except OSError:
        return {"logical": str(logical), "kind": "missing"}
    resolved = Path(os.path.realpath(logical))
    result = {"logical": str(logical), "resolved": str(resolved),
              "link_target": os.readlink(logical) if stat.S_ISLNK(link_stat.st_mode) else None,
              "lstat": compiler._stat_fields(link_stat)}
    try:
        result["stat"] = compiler._stat_fields(os.stat(resolved))
        result["kind"] = "available"
    except OSError:
        result["kind"] = "broken"
    return result


def synthetic_tool_identity(command):
    found = shutil.which(command)
    return {"command": command,
            "file": synthetic_path_identity(found) if found is not None else None}


def synthetic_build_identity(args):
    cxx = os.environ.get("CXX", "c++")
    environment_names = ("CXX",)+compiler.BUILD_ENVIRONMENT_NAMES
    return {
        "implementation": {
            "singular2cpp.py": compiler.file_digest(Path(compiler.__file__)),
            "native_runtime.h": compiler.file_digest(compiler.HERE/"native_runtime.h"),
            "table.h": compiler.file_digest(compiler.TABLE),
        },
        "tools": {
            "python3": synthetic_tool_identity("python3"),
            "cxx": synthetic_tool_identity(cxx),
            "pkg-config": synthetic_tool_identity("pkg-config"),
            "ldd": synthetic_tool_identity("ldd"),
            "Singular": synthetic_path_identity(args.prefix/"bin/Singular"),
        },
        "environment": {name: os.environ.get(name) for name in environment_names},
    }


def synthetic_definition(args):
    bodies = ['info="parallel native compiler benchmark";']
    for index in range(args.synthetic_procedures):
        bodies.append(f'''proc independent{index:03d}(int n)
{{
  int total={index};
  for (int i=0;i<n;i++) {{ total=total+i+{index}; }}
  return(total);
}}''')
    source = "\n".join(bodies)+"\n"
    prime = 'proc syntheticPrime(int n) { return(n+1); }\n'
    configuration = {"prefix": str(args.prefix.resolve()), "translator": compiler.VERSION,
                     "cache_format": compiler.CACHE_FORMAT,
                     "procedures": args.synthetic_procedures, "parallel_jobs": args.jobs,
                     "source_digest": compiler.digest([source, prime]),
                     "build_identity": synthetic_build_identity(args)}
    return source, prime, configuration


def valid_synthetic_receipt(value, args):
    try:
        _, _, configuration = synthetic_definition(args)
        if value["format"] != SYNTHETIC_FORMAT or value["configuration"] != configuration:
            return False
        for mode in ("serial", "parallel"):
            run = value["runs"][mode]
            if (run["jobs"] != (1 if mode=="serial" else args.jobs) or
                    not isinstance(run["cold_seconds"], (int, float)) or
                    not isinstance(run["warm_seconds"], (int, float)) or
                    not isinstance(run["cache"], str)):
                return False
            for phase in ("cold", "warm"):
                result = run[phase]
                if (not isinstance(result["stats"], dict) or
                        not Path(result["manifest"]).is_file() or not Path(result["module"]).is_file()):
                    return False
        return True
    except (KeyError, TypeError):
        return False


def synthetic_build(args):
    """Time independent object builds at one worker and at the requested width."""
    source, prime_source, configuration = synthetic_definition(args)
    receipt = args.output/"synthetic-build.json"
    if receipt.exists():
        try:
            existing = json.loads(receipt.read_text())
        except (OSError, ValueError, UnicodeError):
            existing = None
        if existing is not None and valid_synthetic_receipt(existing, args):
            return existing
    fixture = args.output/"synthetic"/"independent.lib"
    prime = args.output/"synthetic"/"prime.lib"
    compiler.atomic(fixture, source)
    compiler.atomic(prime, prime_source)
    run_root = args.output/"synthetic"/("run-"+str(time.time_ns()))

    def invoke(library, cache, jobs, prefix):
        command = ["python3", str(ROOT/"Singular/compiler/singular2cpp.py"), str(library),
                   "--singular-prefix", str(args.prefix), "--cache-dir", str(cache),
                   "--export-prefix", prefix, "--strict", "--jobs", str(jobs)]
        started = time.perf_counter()
        result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                encoding="utf8", timeout=max(300, args.timeout))
        elapsed = time.perf_counter()-started
        if result.returncode:
            raise RuntimeError("synthetic native build failed:\n"+result.stderr)
        return elapsed, json.loads(result.stdout)

    runs = {}
    for mode, jobs in (("serial", 1), ("parallel", args.jobs)):
        cache = run_root/mode
        # Prime ABI discovery outside the timed region so this measures object
        # scheduling rather than pkg-config/compiler/ldd startup.
        invoke(prime, cache, jobs, "prime_")
        cold_seconds, cold = invoke(fixture, cache, jobs, "synthetic_")
        warm_seconds, warm = invoke(fixture, cache, jobs, "synthetic_")
        runs[mode] = {"jobs": jobs, "cache": str(cache),
                      "cold_seconds": cold_seconds, "warm_seconds": warm_seconds,
                      "cold": cold, "warm": warm}
    parallel_seconds = runs["parallel"]["cold_seconds"]
    value = {"format": SYNTHETIC_FORMAT, "configuration": configuration, "runs": runs,
             "cold_speedup": (runs["serial"]["cold_seconds"]/parallel_seconds
                               if parallel_seconds else None)}
    save(receipt, value)
    print("SYNTHETIC BUILD", args.synthetic_procedures, "procedures",
          "serial", round(runs["serial"]["cold_seconds"], 3),
          "parallel", round(parallel_seconds, 3), "jobs", args.jobs, flush=True)
    return value


def treatment(args, source, called, counter_modules=None):
    builds = json.loads((args.output/"builds.json").read_text())
    coverage = json.loads((args.output/"coverage.json").read_text())
    hooks = []
    for library in sorted(called):
        for record in builds.get(library, {}).get("modules", []):
            if "error" in record:
                continue
            manifest = json.loads(Path(record["warm"]["manifest"]).read_text())
            if manifest["aliases"]:
                raise RuntimeError("benchmark module contains interpreted aliases; rerun the native-only build stage")
            prefix = record["prefix"]
            package = Path(library).stem
            package = package[0].upper()+package[1:]
            # Package names may also be registered type/reserved spellings
            # (Matrix and VecField are real examples). Quoting every package is
            # valid Singular syntax and avoids source-dependent parser errors.
            package = '`'+json.dumps(package)+'`'
            module_package = Path(manifest["module"]).stem
            module_package = module_package[0].upper()+module_package[1:]
            module_package = '`'+json.dumps(module_package)+'`'
            bindings = []
            # "exports" also contains warned interpreter aliases for unsupported
            # public procedures.  They are useful to the user-facing compiler
            # interface, but loading and rebinding them here would make the
            # performance treatment measure fallback alias overhead.  Benchmark
            # only genuine C++ entries; aliases remain reported separately.
            for exported in manifest["native_exports"]:
                name = exported[len(prefix):]
                proc = coverage[library]["procedures"].get(name)
                if proc is None:
                    continue  # a public helper from a different imported library
                if name in coverage[library].get("dynamic_dispatch_targets", []):
                    continue  # branchTo requires the original LANG_SINGULAR body
                if proc.get("parameters") == [["intargs", "args"]]:
                    continue  # narrowed integer specialization is not a generic substitute
                qualified = module_package+"::"+exported
                bindings.append(package+"::"+name+"="+qualified+";")
                if not proc["private"]:
                    bindings.append("if(defined("+name+")){"+name+"="+qualified+";}")
            # In particular, do not load modules which contain aliases only.
            # Explicitly selected static helpers still have native_exports and
            # are rebound in their package, but not into the public namespace.
            if not bindings:
                continue
            if counter_modules is not None:
                counters = manifest.get("counters", {})
                missing = [public for _, public in COUNTER_EXPORTS
                           if public not in counters]
                if missing:
                    raise RuntimeError(
                        "benchmark module lacks compiler counters: "+", ".join(missing))
                counter_modules.append({
                    "library": library,
                    "kind": record["kind"],
                    "prefix": prefix,
                    "package": module_package,
                    "counters": {public: counters[public]
                                 for _, public in COUNTER_EXPORTS},
                })
            body = 'load('+json.dumps(manifest["module"])+');'+"".join(bindings)
            hooks.append("if(defined("+package+") && !defined("+module_package+")){"+body+"}")
    if not hooks:
        return source
    hook = "".join(hooks)
    # Only actual LIB tokens, never text in examples/comments/strings. Keep the
    # number of source lines unchanged so interpreter diagnostic positions match.
    matches = [m for m in LEX.finditer(source) if not m.group().startswith(("//", "/*"))]
    positions = []
    for i, match in enumerate(matches):
        if match.group() != "LIB":
            continue
        for j in range(i+1, min(i+6, len(matches))):
            if matches[j].group() == ";":
                positions.append(matches[j].end())
                break
    for position in reversed(positions):
        source = source[:position]+hook+source[position:]
    return source


def treatment_module_identities(args, counter_modules, file_identity_cache=None):
    """Bind every probe slot to the exact manifest and module it observes."""
    builds = json.loads((args.output/"builds.json").read_text())
    file_identity_cache = ({} if file_identity_cache is None else
                           file_identity_cache)

    def file_identity(path):
        logical = str(Path(os.path.abspath(os.fspath(path))))
        if logical not in file_identity_cache:
            file_identity_cache[logical] = benchmark_file_identity(path)
        return file_identity_cache[logical]

    identities = []
    for expected in counter_modules:
        matches = [record
                   for record in builds.get(expected["library"], {}).get("modules", [])
                   if "error" not in record and
                   record.get("kind") == expected.get("kind") and
                   record.get("prefix") == expected.get("prefix")]
        if len(matches) != 1:
            raise RuntimeError(
                "expected exactly one strict build for counter prefix "+
                str(expected.get("prefix"))+", found "+str(len(matches)))
        manifest_path = Path(matches[0]["warm"]["manifest"])
        manifest = json.loads(manifest_path.read_text())
        exported_counters = {
            public: manifest.get("counters", {}).get(public)
            for _, public in COUNTER_EXPORTS
        }
        if exported_counters != expected["counters"]:
            raise RuntimeError(
                "strict build counter exports changed for "+expected["prefix"])
        module_identity = {
            "library": expected["library"],
            "kind": expected["kind"],
            "prefix": expected["prefix"],
            "package": expected["package"],
            "counter_exports": exported_counters,
            "manifest": file_identity(manifest_path),
            "module": file_identity(manifest["module"]),
        }
        identities.append(module_identity)
        # extract_compiler_counters preserves every field except the callable
        # counter names.  Carry the authenticated identity into persisted
        # evidence so report() can require an exact slot-for-slot match.
        expected.update({key: value for key, value in module_identity.items()
                         if key not in ("library", "kind", "prefix")})
    return identities


def timing_case_definition(args, suite, key, path, profile,
                           input_tree_cache=None, file_identity_cache=None):
    """Reproduce all case-local inputs needed to validate or run a timing."""
    path = Path(path).resolve()
    called = {entry.split("|", 2)[1].split("::")[0]
              for entry in profile["calls"]}
    source = path.read_text()
    counter_modules = []
    native = treatment(args, source, called, counter_modules=counter_modules)
    expected_modules = treatment_module_identities(
        args, counter_modules, file_identity_cache)
    tree_key = str(path.parent)
    if input_tree_cache is None:
        tree_identity = input_tree_identity(path.parent)
    else:
        if tree_key not in input_tree_cache:
            input_tree_cache[tree_key] = input_tree_identity(path.parent)
        tree_identity = input_tree_cache[tree_key]
    provenance = {
        "format": WALL_CASE_PROVENANCE_FORMAT,
        "suite": suite,
        "key": key,
        "test": str(path),
        "input_tree": tree_identity,
        "baseline_profile_digest": compiler.digest(profile),
        "baseline_source_digest": compiler.digest(source),
        "treatment_source_digest": compiler.digest(native),
        "expected_counter_modules": expected_modules,
    }
    return {"source": source, "native": native,
            "counter_modules": counter_modules,
            "expected_counter_modules": expected_modules,
            "provenance": provenance}


def normalize(path):
    lines = []
    for line in Path(path).read_text(errors="replace").splitlines():
        if re.search(r"used time:|tst_ignore|tst_status|\$Id:|error occurred in or before|init>>", line):
            continue
        if re.match(r".*\s+\d+[>.] ", line):
            continue  # explicit echo commands in individual tests
        if re.search(r"// \*\* nb_[a-f0-9]+_.* is an interpreted alias, not native C\+\+", line):
            continue  # expected load-time fallback warnings; retained in raw output
        if re.match(r"// \*\* redefining nb_[a-f0-9]+_", line):
            continue  # loader autoexports aliases already installed in basePack
        # In-process opt-in appends setup to the LIB line. Retain ordinary
        # warning identity/multiplicity but not its changed source-line excerpt.
        line = re.sub(r"^(// \*\* redefining \S+) \(.*\) run\.tst:\d+$", r"\1", line)
        lines.append(line)
    return "\n".join(lines)


def generated_entry_source(procedure, native_sources):
    """Map a prefixed generated entry independently of its procinfo libname."""
    return next((library+"::"+procedure[len(prefix):]
                 for prefix, library in sorted(
                     native_sources.items(), key=lambda item: len(item[0]), reverse=True)
                 if procedure.startswith(prefix)), None)


def translator_eligibility_summary(coverage):
    """Summarize translation attempts without confusing them with builds.

    Only procedures from libraries that were indexed successfully belong in a
    denominator.  An indexing failure gives us no procedure inventory, so such
    a library is reported separately rather than being counted as one rejected
    procedure (or, worse, as zero procedures).
    """
    counts = {"public": Counter(), "private": Counter()}
    indexed = []
    index_failures = {}
    for library, info in sorted(coverage.items()):
        if "index_error" in info:
            index_failures[library] = info["index_error"]
            continue
        indexed.append(library)
        for procedure in info.get("procedures", {}).values():
            visibility = "private" if procedure.get("private") else "public"
            counts[visibility]["eligible" if procedure.get("native") else "rejected"] += 1

    def visibility(value):
        eligible = value["eligible"]
        rejected = value["rejected"]
        denominator = eligible+rejected
        return {
            "denominator_indexed_procedures": denominator,
            "eligible": eligible,
            "rejected": rejected,
            "eligible_percent": (100.0*eligible/denominator if denominator else None),
        }

    public = visibility(counts["public"])
    private = visibility(counts["private"])
    total_eligible = public["eligible"]+private["eligible"]
    total_rejected = public["rejected"]+private["rejected"]
    total_denominator = total_eligible+total_rejected
    return {
        "installed_libraries_seen": len(coverage),
        "indexed_libraries": len(indexed),
        "index_failed_libraries": index_failures,
        "public": public,
        "private": private,
        "all": {
            "denominator_indexed_procedures": total_denominator,
            "eligible": total_eligible,
            "rejected": total_rejected,
            "eligible_percent": (100.0*total_eligible/total_denominator
                                 if total_denominator else None),
        },
    }


def called_eligibility_summary(coverage, called):
    """Classify the unique library procedures entered by a baseline suite."""
    eligible, rejected, unknown = [], [], []
    for name in sorted(called):
        library, separator, procedure = name.partition("::")
        info = coverage.get(library)
        candidate = (info.get("procedures", {}).get(procedure)
                     if separator and info is not None and "index_error" not in info
                     else None)
        if candidate is None:
            unknown.append(name)
        elif candidate.get("native"):
            eligible.append(name)
        else:
            rejected.append(name)
    return {
        "unique_called_procedures": len(eligible)+len(rejected)+len(unknown),
        "denominator_analyzed_called_procedures": len(eligible)+len(rejected),
        "eligible_count": len(eligible),
        "rejected_count": len(rejected),
        "unknown_count": len(unknown),
        "eligible": eligible,
        "rejected": rejected,
        "unknown": unknown,
    }


def report_scope(args):
    """Describe exactly the cases selected for this report."""
    counts = Counter(suite for suite, _, _ in cases(args))
    return {
        "selected_suites": list(dict.fromkeys(args.suite)),
        "case_filter": args.case,
        "selected_cases_by_suite": {suite: counts[suite]
                                     for suite in dict.fromkeys(args.suite)},
        "static_helpers": "all translator-eligible private helpers in selected libraries are built as explicit roots and experimentally rebound",
    }


def strict_build_summary(builds):
    """Report what strict benchmark builds actually exported or failed to build."""
    stats = {phase: Counter() for phase in ("cold", "warm")}
    elapsed = Counter()
    exports = {"public": [], "helpers": []}
    aliases = Counter()
    failures = {}
    successful_modules = 0
    for library, value in sorted(builds.items()):
        if "error" in value:
            failures[library] = value["error"]
        for record in value.get("modules", []):
            kind = record["kind"]
            if "error" in record:
                failures[library+":"+kind] = record["error"]
                continue
            successful_modules += 1
            for phase in ("cold", "warm"):
                stats[phase].update(record[phase].get("stats", {}))
                elapsed[phase] += record[phase+"_seconds"]
            # The warm result is the manifest used by treatment(), so it is the
            # authoritative list of exports available to a timed suite.
            data = record["warm"]
            prefix = record["prefix"]
            for generated in data.get("native_exports", []):
                source_name = (generated[len(prefix):]
                               if generated.startswith(prefix) else generated)
                exports.setdefault(kind, []).append(library+"::"+source_name)
            aliases[kind] += len(data.get("aliases", []))

    export_groups = {
        kind: {"count": len(names), "procedures": sorted(names)}
        for kind, names in sorted(exports.items())
    }
    return {
        "mode": "strict native-only",
        "successful_modules": successful_modules,
        "native_exports": {
            "total": sum(group["count"] for group in export_groups.values()),
            "by_module_kind": export_groups,
        },
        "interpreted_alias_exports": {
            "total": sum(aliases.values()),
            "by_module_kind": dict(sorted(aliases.items())),
        },
        "failures": failures,
        "stats": {phase: dict(value) for phase, value in stats.items()},
        "seconds": dict(elapsed),
    }


def rebound_procedure_evidence():
    """State explicitly why the report cannot claim that every hook executed."""
    return {
        "derived": False,
        "procedures": None,
        "reason": ("Strict manifests prove which native entries were available and the "
                   "profile proves which wrappers were called, but guarded Singular "
                   "assignment hooks are not instrumented; neither proves that every "
                   "candidate rebinding executed."),
    }


def archive_timing_record(args, record):
    backup = args.output/"superseded"/(record["suite"]+"-"+record["key"]+"-"+
                                        str(time.time_ns()))
    save(backup/"record.json", record)
    for category in ("timings", "native-profiles"):
        source = args.output/category/record["suite"]/record["key"]
        if source.exists():
            shutil.copytree(source, backup/category)


def timings(args):
    profiles = read_profiles(args)
    selected_cases = list(cases(args))
    implementation = timing_implementation_identity(args)
    receipt = args.output/("timings-wall-"+"-".join(args.suite)+".json")
    wall_receipt = load_wall_receipt(receipt, implementation)
    results = wall_receipt["records"]
    input_tree_cache, file_identity_cache = {}, {}
    definitions = {
        (suite, key): timing_case_definition(
            args, suite, key, path, profiles[(suite, key)],
            input_tree_cache, file_identity_cache)
        for suite, key, path in selected_cases
    }
    selected = set(definitions)
    retained = []
    for record in results:
        identity = (record.get("suite"), record.get("key"))
        if identity not in selected:
            retained.append(record)
            continue
        definition = definitions[identity]
        provenance_matches = record.get("provenance") == definition["provenance"]
        reusable = timing_record_valid_for_retry(
            record, args.repetitions, definition["expected_counter_modules"])
        if provenance_matches and (not args.retry_failures or reusable):
            retained.append(record)
            continue
        archive_timing_record(args, record)
    results = retained
    wall_receipt["records"] = results
    save(receipt, wall_receipt)
    completed = {(r["suite"], r["key"]) for r in results}
    for suite, key, path in selected_cases:
        if (suite, key) in completed:
            continue
        prior = profiles[(suite, key)]
        if prior["timeout"]:
            print("SKIP profile timeout", suite, key, flush=True)
            continue
        definition = definitions[suite, key]
        source = definition["source"]
        native = definition["native"]
        counter_modules = definition["counter_modules"]
        record = {"suite": suite, "key": key, "test": str(Path(path).resolve()),
                  "changed": native != source,
                  "provenance": definition["provenance"], "runs": []}
        # Observe dispatch and snapshot wrapper outcomes in a separate untimed
        # pass. The timed sources below contain no counter probes.
        record["profile"] = run_case(args, path, args.output/"native-profiles"/suite/key,
                                     profile=True, source=native,
                                     counter_modules=counter_modules)
        for repetition in range(args.repetitions):
            pair = {}
            order = ("baseline", "native") if repetition % 2 == 0 else ("native", "baseline")
            for mode in order:
                pair[mode] = run_case(args, path, args.output/"timings"/suite/key/str(repetition)/mode,
                                      source=source if mode == "baseline" else native,
                                      timed=True)
            pair["equal"] = (normalize(pair["baseline"]["output"]) == normalize(pair["native"]["output"]) and
                             pair["baseline"]["returncode"] == pair["native"]["returncode"] and
                             pair["baseline"]["returncode"] == 0 and
                             pair["baseline"]["timing_error"] is None and
                             pair["native"]["timing_error"] is None and
                             not pair["baseline"]["timeout"] and not pair["native"]["timeout"])
            record["runs"].append(pair)
        results.append(record)
        wall_receipt["records"] = results
        save(receipt, wall_receipt)
        available = all(r[mode]["elapsed"] is not None for r in record["runs"]
                        for mode in ("baseline", "native"))
        medians = ({mode: round(statistics.median(
            r[mode]["elapsed"] for r in record["runs"]), 4)
                    for mode in ("baseline", "native")} if available else
                   {"baseline": "unavailable", "native": "unavailable"})
        print("TIMING", suite, key, "changed", record["changed"],
              "equal", all(r["equal"] for r in record["runs"]),
              "baseline", medians["baseline"], "native", medians["native"], flush=True)


def report(args):
    coverage = json.loads((args.output/"coverage.json").read_text())
    builds = json.loads((args.output/"builds.json").read_text())
    selected_case_paths = {(suite, key): path for suite, key, path in cases(args)}
    selected_cases = set(selected_case_paths)
    profiles = read_profiles(args)
    implementation = timing_implementation_identity(args)
    input_tree_cache, file_identity_cache = {}, {}
    definitions = {
        identity: timing_case_definition(
            args, identity[0], identity[1], path, profiles[identity],
            input_tree_cache, file_identity_cache)
        for identity, path in selected_case_paths.items()
        if identity in profiles
    }
    records = {}
    for path in sorted(args.output.glob("timings-wall-*.json")):
        wall_receipt = load_wall_receipt(path, implementation)
        for record in wall_receipt["records"]:
            identity = (record["suite"], record["key"])
            if identity not in selected_cases:
                continue
            definition = definitions.get(identity)
            if definition is None:
                record["_provenance_error"] = "selected case has no baseline profile"
            elif record.get("provenance") != definition["provenance"]:
                record["_provenance_error"] = (
                    "timing receipt provenance does not match current inputs")
            else:
                record["_provenance_error"] = None
                record["_expected_counter_modules"] = definition[
                    "expected_counter_modules"]
            record["_timing_complete"] = timing_record_complete(
                record, args.repetitions)
            if record["_timing_complete"] and not record["_provenance_error"]:
                for pair in record["runs"]:
                    pair["equal"] = (normalize(pair["baseline"]["output"]) == normalize(pair["native"]["output"]) and
                                     pair["baseline"]["returncode"] == pair["native"]["returncode"] and
                                     pair["baseline"]["returncode"] == 0 and
                                     pair["baseline"].get("timing_error") is None and
                                     pair["native"].get("timing_error") is None and
                                     not pair["baseline"]["timeout"] and not pair["native"]["timeout"])
            records[identity] = record
    called_libraries = {
        key.split("|", 2)[1].split("::")[0]
        for record in profiles.values() for key in record["calls"]
        if key.startswith("interpreted|")
    }-{"", "tst.lib", "standard.lib"}
    scoped_builds = {library: value for library, value in builds.items()
                     if library in called_libraries}
    strict_builds = strict_build_summary(scoped_builds)
    result = {"definitions": {
        "translator_eligibility": "A procedure is eligible when static closure analysis and C++ generation succeed during the installed-library scan. This is independent of whether a strict module was later requested or built.",
        "strict_builds": "Actual native-only --strict benchmark modules selected from baseline suite profiles. Export counts come from the warm build result used by the treatment; failures are not counted as exports.",
        "suite_called_eligibility": "Unique interpreted library procedures entered in the baseline suite profile, partitioned into translator-eligible, translator-rejected, and unknown/unindexed procedures. Unknown entries are excluded from the analyzed denominator.",
        "rebound_compiled_procedures": "Rebinding is deliberately not inferred from exports or calls: module exports are only candidates, while observed wrapper calls omit rebound procedures that a test never calls.",
        "interpreted_library_calls": "Observed interpreter entries include procedures left unchanged by the treatment and interpreted source calls made by a compiled wrapper's runtime fallback; excludes tst.lib, mod_init and test-local procedures.",
        "fallback_aliases": "The benchmark builds explicit supported roots in strict mode, so timed modules contain no interpreted aliases. User-facing non-strict compilation still emits warned aliases.",
        "compiled_wrapper_calls": "Observed generated C++ wrapper entries, recognized by their generated prefix regardless of retained source-library identity; internal native-to-native calls do not cross this boundary.",
        "compiler_runtime_counters": "Exact wrapper outcomes from a separate untimed treatment-profile run: native completion, preflight interpreter fallback, or native error. Counter probes are absent from timed runs.",
        "timing": "End-to-end compiler-treatment timing is the sum, over output-matching measured cases, of in-process steady-clock wall times from the first test command to immediately before the lexical $ terminator; measured/matching/mismatches state that scope explicitly. It may include interpreter fallbacks and is never presented as native speedup. It excludes compiler work, process startup/shutdown and the timer-module load; process elapsed time is retained only as a watchdog diagnostic. Alternating paired order; fixed seed 12345678.",
        "compiler_wrapper_evidence": "compiler_wrapper_evidence_clean is true only when every selected case has exactly the requested number of complete matching in-process wall-time pairs, strict builds and treatment profiles succeeded with complete counter evidence, every module partitions wrapper calls as calls = native completions + fallbacks + errors, no compiled wrapper fell back or errored, and at least one compiled wrapper completed natively. It does not claim that ordinary interpreted procedures in the compiler treatment became native.",
    }, "scope": report_scope(args),
       "translator_eligibility": translator_eligibility_summary(coverage),
       "suites": {}, "strict_builds": strict_builds}
    native_sources = {record["prefix"]: library for library, value in scoped_builds.items()
                      for record in value.get("modules", []) if "error" not in record}
    counter_exports = set()
    for value in scoped_builds.values():
        for module in value.get("modules", []):
            if "error" in module:
                continue
            manifest = json.loads(Path(module["warm"]["manifest"]).read_text())
            counter_exports.update(manifest.get("counters", {}).values())
    for suite in args.suite:
        suite_called_libraries = {
            key.split("|", 2)[1].split("::")[0]
            for (profile_suite, _), record in profiles.items()
            if profile_suite == suite
            for key in record["calls"]
            if key.startswith("interpreted|")
        }-{"", "tst.lib", "standard.lib"}
        selected = [r for (s, _), r in records.items() if s == suite]
        complete = [r for r in selected
                    if r.get("_timing_complete") and
                    not r.get("_provenance_error")]
        pairs = [r for r in complete if all(x["equal"] for x in r["runs"])]
        matching_keys = {record["key"] for record in pairs}
        expected_keys = {key for selected_suite, key in selected_cases
                         if selected_suite == suite}
        observed_keys = {record["key"] for record in selected}
        # Incomplete or stale receipts are never allowed to contribute either
        # timing or runtime-counter totals. They remain visible and independently
        # invalidate compiler-wrapper evidence below.
        counter_summary = summarize_runtime_counter_evidence(complete)
        runtime_counters = Counter(counter_summary["totals"])
        compiler_wrapper_evidence_issues = list(
            counter_summary["compiler_wrapper_evidence_issues"])
        for library in sorted(suite_called_libraries-set(builds)):
            compiler_wrapper_evidence_issues.append({
                "key": None,
                "reason": "called library has no strict build record: "+library,
            })
        for library in sorted(suite_called_libraries & set(builds)):
            value = builds[library]
            if "error" in value:
                compiler_wrapper_evidence_issues.append({
                    "key": None,
                    "reason": "strict build failed for "+library+": "+str(value["error"]),
                })
            for module in value.get("modules", []):
                if "error" in module:
                    compiler_wrapper_evidence_issues.append({
                        "key": None,
                        "reason": ("strict "+str(module.get("kind", "module"))+
                                   " build failed for "+library+": "+
                                   str(module["error"])),
                    })
        for key in sorted(expected_keys-observed_keys):
            compiler_wrapper_evidence_issues.append({
                "key": key, "reason": "selected case has no timed treatment result"})
        for record in selected:
            if record.get("_provenance_error"):
                compiler_wrapper_evidence_issues.append({
                    "key": record["key"],
                    "reason": record["_provenance_error"],
                })
            elif not record.get("_timing_complete"):
                runs = record.get("runs")
                found = len(runs) if isinstance(runs, list) else "malformed"
                compiler_wrapper_evidence_issues.append({
                    "key": record["key"],
                    "reason": ("expected "+str(args.repetitions)+
                               " complete timing pair(s), found "+str(found)),
                })
            elif record["key"] not in matching_keys:
                compiler_wrapper_evidence_issues.append({
                    "key": record["key"],
                    "reason": "baseline and compiler-treatment timed runs do not match",
                })
        wrapper_calls, interpreted_calls, existing_c_calls = Counter(), Counter(), Counter()
        baseline = Counter()
        for (s, _), r in profiles.items():
            if s == suite:
                baseline.update(r["calls"])
        for r in pairs:
            profile_calls = r.get("profile", {}).get("calls", {})
            if not isinstance(profile_calls, dict):
                profile_calls = {}
            for key, count in profile_calls.items():
                kind, name, private = key.split("|", 2)
                library, proc = name.split("::", 1)
                if kind == "native" and proc in counter_exports:
                    continue  # bookkeeping queries are not workload entries
                elif kind == "native":
                    source = generated_entry_source(proc, native_sources)
                    if source is None:
                        existing_c_calls[name] += count
                    else:
                        wrapper_calls[source] += count
                elif kind == "interpreted" and library not in ("", "tst.lib") and proc != "mod_init":
                    interpreted_calls[name] += count
        called = {k.split("|", 2)[1] for k in baseline if k.startswith("interpreted|")
                  and not k.startswith(("interpreted|::", "interpreted|tst.lib::")) and "::mod_init|" not in k}
        called_eligibility = called_eligibility_summary(coverage, called)
        totals = {mode: [sum(r["runs"][i][mode]["elapsed"] for r in pairs)
                         for i in range(args.repetitions if pairs else 0)]
                  for mode in ("baseline", "native")}
        if not expected_keys:
            compiler_wrapper_evidence_issues.append({
                "key": None, "reason": "suite selection contains no cases"})
        if runtime_counters["wrapper_calls"] == 0:
            compiler_wrapper_evidence_issues.append({
                "key": None, "reason": "no compiled wrapper calls were observed"})
        compiler_wrapper_evidence_clean = not compiler_wrapper_evidence_issues
        summary = {"measured": len(selected), "matching": len(pairs),
                   "mismatches": [r["key"] for r in selected
                                  if r["key"] not in matching_keys],
                   "incomplete_timing_cases": [r["key"] for r in selected
                                               if not r.get("_timing_complete")],
                   "stale_timing_cases": [r["key"] for r in selected
                                          if r.get("_provenance_error")],
                   "profile_timeouts": [r["key"] for (s, _), r in profiles.items() if s == suite and r["timeout"]],
                   "treatment_profile_timeouts": [
                       r["key"] for r in selected
                       if r.get("profile", {}).get("timeout")],
                   "suite_called_translator_eligibility": called_eligibility,
                   "rebound_compiled_procedures": rebound_procedure_evidence(),
                   "observed_compiled_wrapper_calls": sum(wrapper_calls.values()),
                   "observed_interpreted_library_calls": sum(interpreted_calls.values()),
                   "existing_C_entry_calls": sum(existing_c_calls.values()),
                   "compiled_wrapper_calls_by_procedure": dict(wrapper_calls),
                   "interpreted_library_calls_by_procedure": dict(interpreted_calls.most_common()),
                   "runtime_counter_receipt_cases": len(selected),
                   "runtime_counter_selected_cases": len(complete),
                   "runtime_counter_cases": counter_summary["valid_cases"],
                   "runtime_counter_failures": counter_summary["failures"],
                   "compiler_wrapper_calls": runtime_counters["wrapper_calls"],
                   "compiler_native_completions": runtime_counters["native_completions"],
                   "compiler_runtime_fallbacks": runtime_counters["runtime_fallbacks"],
                   "compiler_native_errors": runtime_counters["native_errors"],
                   "compiler_wrapper_evidence_clean": compiler_wrapper_evidence_clean,
                   "compiler_wrapper_evidence_issues": compiler_wrapper_evidence_issues,
                   "end_to_end_treatment_times": {
                       "baseline": totals["baseline"],
                       "compiler_treatment": totals["native"],
                   }}
        if pairs:
            summary["baseline_median_seconds"] = statistics.median(totals["baseline"])
            summary["compiler_treatment_median_seconds"] = statistics.median(
                totals["native"])
            summary["compiler_treatment_speedup"] = (
                summary["baseline_median_seconds"] /
                summary["compiler_treatment_median_seconds"])
        result["suites"][suite] = summary
    synthetic_path = args.output/"synthetic-build.json"
    if synthetic_path.exists():
        try:
            synthetic = json.loads(synthetic_path.read_text())
        except (OSError, ValueError, UnicodeError):
            synthetic = None
        if synthetic is not None:
            result["synthetic_build"] = synthetic
    load_path = args.output/"loading-wall.json"
    if load_path.exists():
        result["loading"] = json.loads(load_path.read_text())
    save(args.output/"summary.json", result)
    print(json.dumps(result, indent=2))


def loading(args):
    """Measure load/setup separately, without running the mathematical workload."""
    profiles = read_profiles(args, selected=False)
    results = {}
    for suite, library in (("ellipticcovers", "ellipticcovers.lib"), ("absfact-loop", "absfact.lib")):
        prior = next(r for (s, _), r in profiles.items() if s == suite)
        called = {k.split("|", 2)[1].split("::")[0] for k in prior["calls"]}
        source = 'LIB '+json.dumps(library)+';\n$\n'
        native = treatment(args, source, called)
        fixture = args.output/"load-fixtures"/suite/"load.tst"
        compiler.atomic(fixture, source)
        values = {"baseline": [], "native": []}
        for i in range(args.repetitions):
            order = ("baseline", "native") if i % 2 == 0 else ("native", "baseline")
            for mode in order:
                result = run_case(args, fixture, args.output/"load-runs"/suite/str(i)/mode,
                                  source=source if mode == "baseline" else native,
                                  timed=True)
                if (result["timeout"] or result["returncode"] or result["timing_error"] or
                        normalize(result["output"])):
                    raise RuntimeError("load-only check failed: "+result["output"])
                values[mode].append(result["elapsed"])
        results[suite] = {"times": values,
                          "baseline_median": statistics.median(values["baseline"]),
                          "native_median": statistics.median(values["native"])}
        results[suite]["incremental_load_setup_seconds"] = (
            results[suite]["native_median"]-results[suite]["baseline_median"])
        save(args.output/"loading-wall.json", results)
        print("LOAD", suite, results[suite], flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--prefix", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--stage", choices=("scan", "observer", "profile", "build", "timings", "loading", "report"), required=True)
    parser.add_argument("--suite", action="append", choices=("short", "new", "ellipticcovers", "absfact-loop"))
    parser.add_argument("--case", help="optional regex selecting test keys")
    parser.add_argument("--library", action="append", help="rebuild only this library, preserving other build records")
    parser.add_argument("--timeout", type=int, default=180)
    parser.add_argument("--repetitions", type=int, default=3)
    parser.add_argument("--jobs", type=int, default=compiler.DEFAULT_JOBS,
                        help="parallel jobs used by native compiler builds")
    parser.add_argument("--synthetic-procedures", type=int, default=48,
                        help="number of independent procedures in the build benchmark")
    parser.add_argument("--retry-failures", action="store_true", help="retry selected failed pairs, preserving their previous evidence")
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    args.prefix = args.prefix.resolve()
    args.output = args.output.resolve()
    args.suite = args.suite or ["short", "new", "ellipticcovers"]
    if args.jobs < 1 or args.synthetic_procedures < 1 or args.repetitions < 1:
        parser.error("--jobs, --synthetic-procedures, and --repetitions must be at least 1")
    if args.stage == "scan":
        scan(args)
    elif args.stage == "observer":
        env = dict(os.environ, PKG_CONFIG_PATH=str(args.prefix/"lib/pkgconfig"))
        import shlex
        flags = shlex.split(compiler.run(["pkg-config", "--cflags", "Singular"], env=env))
        compiler.run(["c++", "-std=c++11", "-O2", "-shared", "-fPIC"]+flags+
                     [str(Path(__file__).with_name("native_compiler_profile.cc")),
                      "-ldl", "-o", str(args.output/"profile.so")])
    elif args.stage == "profile":
        profile(args)
    elif args.stage == "build":
        build(args)
        synthetic_build(args)
    elif args.stage == "timings":
        build_wall_timer(args)
        timings(args)
    elif args.stage == "loading":
        build_wall_timer(args)
        loading(args)
    else:
        report(args)


if __name__ == "__main__":
    main()
