#!/usr/bin/env python3
"""Small source-transformation tests for native_compiler_benchmark.py."""

import importlib.util
import json
import os
from pathlib import Path
from types import SimpleNamespace
import tempfile
import unittest
from unittest import mock


HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location(
    "native_compiler_benchmark", HERE/"native_compiler_benchmark.py")
benchmark = importlib.util.module_from_spec(spec)
spec.loader.exec_module(benchmark)


class TreatmentTest(unittest.TestCase):
    def test_wall_timing_instrumentation_uses_lexical_terminator(self):
        source = ('print("$ in a string"); // $ in a comment\n'
                  '/* $ */\nprint(1);\n$\nprint(2);\n')
        treated = benchmark.instrument_wall_timing(source)
        self.assertTrue(treated.startswith(benchmark.WALL_START+"();\n"))
        self.assertEqual(treated.count(benchmark.WALL_STOP+"();"), 1)
        self.assertIn("print(1);\n"+benchmark.WALL_STOP+"();\n$\nprint(2);", treated)

    def test_wall_timing_instrumentation_appends_stop_without_terminator(self):
        treated = benchmark.instrument_wall_timing("print(1);")
        self.assertEqual(
            treated,
            benchmark.WALL_START+"();\nprint(1);\n"+benchmark.WALL_STOP+"();\n")

    def test_wall_timing_sentinel_is_unique_and_removed_byte_exactly(self):
        with tempfile.TemporaryDirectory() as directory:
            raw = Path(directory)/"raw"
            clean = Path(directory)/"clean"
            raw.write_bytes(
                b"no trailing newline"+
                b"__SNATIVE_BENCH_WALL_D4F09E81_NS__1234567890__END__"+
                b"shutdown output")
            elapsed = benchmark.extract_wall_timing(raw, clean)
            self.assertEqual(elapsed, 1.23456789)
            self.assertEqual(clean.read_bytes(), b"no trailing newlineshutdown output")

    def test_wall_timing_requires_exactly_one_sentinel(self):
        with tempfile.TemporaryDirectory() as directory:
            raw = Path(directory)/"raw"
            clean = Path(directory)/"clean"
            raw.write_bytes(b"none")
            with self.assertRaisesRegex(RuntimeError, "found 0"):
                benchmark.extract_wall_timing(raw, clean)
            token = b"__SNATIVE_BENCH_WALL_D4F09E81_NS__1__END__"
            raw.write_bytes(token+token)
            with self.assertRaisesRegex(RuntimeError, "found 2"):
                benchmark.extract_wall_timing(raw, clean)

    def test_counter_probe_uses_lexical_terminator_and_is_untimed(self):
        modules = [{
            "library": "foo.lib", "kind": "public", "prefix": "nb_foo_",
            "package": '`"Native_foo"`',
            "counters": {
                "compilerCalls": "nb_foo_compilerCalls",
                "compilerNativeCalls": "nb_foo_compilerNativeCalls",
                "compilerFallbacks": "nb_foo_compilerFallbacks",
                "compilerErrors": "nb_foo_compilerErrors",
            },
        }]
        source = 'print("$ in string"); // $ in comment\nprint(1);\n$\nprint(2);\n'
        treated = benchmark.instrument_compiler_counters(source, modules)
        self.assertIn('print(1);\nif(defined(`"Native_foo"`))', treated)
        self.assertIn('string(`"Native_foo"`::nb_foo_compilerCalls())', treated)
        self.assertIn("__SNATIVE_BENCH_COUNTER_D4F09E81__0__1__", treated)
        self.assertIn("__SNATIVE_BENCH_COUNTER_D4F09E81__0__0__0__0__0__0__END__", treated)
        self.assertIn("__END__\");}\n$\nprint(2);", treated)
        self.assertNotIn(benchmark.WALL_START, treated)
        self.assertNotIn(benchmark.WALL_STOP, treated)

    def test_counter_markers_are_stripped_and_aggregated_byte_exactly(self):
        modules = [
            {"library": "foo.lib", "kind": "public", "prefix": "nb_foo_", "counters": {}},
            {"library": "bar.lib", "kind": "helpers", "prefix": "nb_bar_", "counters": {}},
        ]
        marker = lambda slot, values: (
            "__SNATIVE_BENCH_COUNTER_D4F09E81__"+str(slot)+"__1__"+
            "__".join(map(str, values))+"__END__\n").encode()
        with tempfile.TemporaryDirectory() as directory:
            raw, clean = Path(directory)/"raw", Path(directory)/"clean"
            raw.write_bytes(b"no trailing newline"+marker(0, (5, 3, 2, 0))+
                            b"middle"+marker(1, (4, 4, 0, 0))+b"tail")
            result = benchmark.extract_compiler_counters(raw, clean, modules)
            self.assertEqual(clean.read_bytes(), b"no trailing newlinemiddletail")
            self.assertEqual(result["format"], benchmark.COUNTER_FORMAT)
            self.assertEqual(result["totals"], {
                "wrapper_calls": 9, "native_completions": 7,
                "runtime_fallbacks": 2, "native_errors": 0,
            })
            self.assertEqual(result["modules"][0]["runtime_fallbacks"], 2)
            self.assertNotIn("counters", result["modules"][0])

    def test_counter_markers_reject_missing_unloaded_and_bad_invariant(self):
        modules = [{"library": "foo.lib", "kind": "public",
                    "prefix": "nb_foo_", "counters": {}}]
        with tempfile.TemporaryDirectory() as directory:
            raw, clean = Path(directory)/"raw", Path(directory)/"clean"
            raw.write_bytes(b"ordinary output")
            with self.assertRaisesRegex(RuntimeError, "slots differ"):
                benchmark.extract_compiler_counters(raw, clean, modules)
            raw.write_bytes(
                b"__SNATIVE_BENCH_COUNTER_D4F09E81__0__0__0__0__0__0__END__\n")
            with self.assertRaisesRegex(RuntimeError, "was not loaded"):
                benchmark.extract_compiler_counters(raw, clean, modules)
            raw.write_bytes(
                b"__SNATIVE_BENCH_COUNTER_D4F09E81__0__1__5__3__1__0__END__\n")
            with self.assertRaisesRegex(RuntimeError, "invariant"):
                benchmark.extract_compiler_counters(raw, clean, modules)

    def test_persisted_counter_evidence_revalidates_every_module_and_total(self):
        evidence = {
            "format": benchmark.COUNTER_FORMAT,
            "modules": [{
                "prefix": "nb_foo_", "loaded": True,
                "wrapper_calls": 3, "native_completions": 2,
                "runtime_fallbacks": 1, "native_errors": 0,
            }],
            "totals": {
                "wrapper_calls": 3, "native_completions": 2,
                "runtime_fallbacks": 1, "native_errors": 0,
            },
        }
        totals, modules, errors = benchmark.validate_compiler_counter_evidence(
            evidence)
        self.assertEqual(errors, [])
        self.assertEqual(totals, evidence["totals"])
        self.assertEqual(modules[0][1]["runtime_fallbacks"], 1)

        malformed = json.loads(json.dumps(evidence))
        malformed["modules"][0]["native_completions"] = 1
        _, _, errors = benchmark.validate_compiler_counter_evidence(malformed)
        self.assertTrue(any("invariant failed" in error for error in errors))

        inconsistent = json.loads(json.dumps(evidence))
        inconsistent["totals"]["wrapper_calls"] = 4
        inconsistent["totals"]["native_completions"] = 3
        _, _, errors = benchmark.validate_compiler_counter_evidence(inconsistent)
        self.assertIn("aggregate compiler counters do not equal module counters", errors)

        expected = [{
            "library": "foo.lib", "kind": "public", "prefix": "nb_foo_",
            "counter_exports": {"compilerCalls": "nb_foo_compilerCalls"},
            "manifest": {"digest": "manifest"},
            "module": {"digest": "module"},
        }]
        identified = json.loads(json.dumps(evidence))
        identified["modules"][0].update(expected[0])
        _, _, errors = benchmark.validate_compiler_counter_evidence(
            identified, expected)
        self.assertEqual(errors, [])
        identified["modules"][0]["prefix"] = "stale_prefix_"
        _, _, errors = benchmark.validate_compiler_counter_evidence(
            identified, expected)
        self.assertIn(
            "compiler counter module identities do not match the current treatment",
            errors)

    def test_treatment_identity_handles_multiple_counter_modules(self):
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory)
            builds = {}
            counter_modules = []
            for index, (library, kind) in enumerate(
                    (("foo.lib", "public"), ("bar.lib", "helpers"))):
                prefix = "nb_"+str(index)+"_"
                module = output/(prefix+"module.so")
                module.write_bytes(("module "+prefix).encode())
                counters = {
                    public: prefix+public for _, public in benchmark.COUNTER_EXPORTS
                }
                manifest = output/(prefix+"manifest.json")
                manifest.write_text(json.dumps({
                    "module": str(module), "counters": counters,
                }))
                result = {"manifest": str(manifest)}
                builds[library] = {"modules": [{
                    "kind": kind, "prefix": prefix,
                    "warm": result,
                }]}
                counter_modules.append({
                    "library": library, "kind": kind, "prefix": prefix,
                    "package": '`'+json.dumps(module.stem[0].upper()+module.stem[1:])+'`',
                    "counters": counters,
                })
            (output/"builds.json").write_text(json.dumps(builds))
            identities = benchmark.treatment_module_identities(
                SimpleNamespace(output=output), counter_modules, {})
            self.assertEqual([value["prefix"] for value in identities],
                             ["nb_0_", "nb_1_"])
            self.assertEqual(counter_modules[1]["module"], identities[1]["module"])

    def test_wall_receipt_rejects_legacy_and_changed_implementation(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory)/"timings-wall-short.json"
            path.write_text("[]")
            with self.assertRaisesRegex(RuntimeError, "legacy or incompatible"):
                benchmark.load_wall_receipt(path, {"implementation": 1})
            path.write_text(json.dumps({
                "format": benchmark.WALL_RECEIPT_FORMAT,
                "implementation": {"implementation": 1},
                "records": [],
            }))
            with self.assertRaisesRegex(RuntimeError, "provenance changed"):
                benchmark.load_wall_receipt(path, {"implementation": 2})
            value = benchmark.load_wall_receipt(path, {"implementation": 1})
            self.assertEqual(value["records"], [])

    def test_timings_supersedes_stale_case_without_retry_flag(self):
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory)/"output"
            output.mkdir()
            workload = Path(directory)/"case.tst"
            workload.write_text("print(1);\n$\n")
            clean_output = Path(directory)/"stdout.txt"
            clean_output.write_text("1\n")
            implementation = {"test": "implementation-v1"}
            receipt_path = output/"timings-wall-short.json"
            receipt_path.write_text(json.dumps({
                "format": benchmark.WALL_RECEIPT_FORMAT,
                "implementation": implementation,
                "records": [{
                    "suite": "short", "key": "000_case",
                    "provenance": {"test": "stale"}, "runs": [],
                }],
            }))
            profile = {"suite": "short", "key": "000_case", "timeout": False,
                       "calls": {}}
            definition = {
                "source": workload.read_text(), "native": workload.read_text(),
                "counter_modules": [], "expected_counter_modules": [],
                "provenance": {"test": "current"},
            }
            timed = {
                "elapsed": 1.0, "output": str(clean_output), "returncode": 0,
                "timing_error": None, "timeout": False,
                "timing_format": benchmark.TIMING_FORMAT,
            }
            treatment_profile = {
                "elapsed": 1.0, "output": str(clean_output), "returncode": 0,
                "timing_error": None, "timeout": False, "timing_format": None,
                "compiler_counter_error": None,
                "compiler_counters": {
                    "format": benchmark.COUNTER_FORMAT, "modules": [],
                    "totals": {field: 0 for field, _ in benchmark.COUNTER_EXPORTS},
                },
                "calls": {},
            }

            def fake_run_case(*unused, **kwargs):
                return dict(treatment_profile if kwargs.get("profile") else timed)

            args = SimpleNamespace(output=output, suite=["short"], repetitions=1,
                                   retry_failures=False)
            with mock.patch.object(benchmark, "cases", return_value=[
                    ("short", "000_case", workload)]), \
                    mock.patch.object(benchmark, "read_profiles", return_value={
                        ("short", "000_case"): profile}), \
                    mock.patch.object(benchmark, "timing_implementation_identity",
                                      return_value=implementation), \
                    mock.patch.object(benchmark, "timing_case_definition",
                                      return_value=definition), \
                    mock.patch.object(benchmark, "run_case", side_effect=fake_run_case), \
                    mock.patch("builtins.print"):
                benchmark.timings(args)

            receipt = json.loads(receipt_path.read_text())
            self.assertEqual(len(receipt["records"]), 1)
            self.assertEqual(receipt["records"][0]["provenance"],
                             definition["provenance"])
            self.assertEqual(len(receipt["records"][0]["runs"]), 1)
            self.assertEqual(len(list((output/"superseded").glob("*/record.json"))), 1)

    def test_report_labels_treatment_and_scopes_counters_to_selected_cases(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            output, inputs = root/"output", root/"inputs"
            output.mkdir()
            inputs.mkdir()
            workload = inputs/"case.tst"
            workload.write_text("print(1);\n$\n")
            baseline_output = inputs/"baseline.txt"
            treatment_output = inputs/"treatment.txt"
            baseline_output.write_text("1\n")
            treatment_output.write_text("1\n")
            module = output/"foo.so"
            module.write_bytes(b"native module")
            manifest = output/"manifest.json"
            manifest.write_text(json.dumps({
                "module": str(module), "aliases": [],
                "native_exports": ["nb_foo_fast"],
                "counters": {
                    "compilerCalls": "nb_foo_compilerCalls",
                    "compilerNativeCalls": "nb_foo_compilerNativeCalls",
                    "compilerFallbacks": "nb_foo_compilerFallbacks",
                    "compilerErrors": "nb_foo_compilerErrors",
                },
            }))
            (output/"coverage.json").write_text(json.dumps({
                "foo.lib": {"procedures": {
                    "fast": {"native": True, "private": False},
                }},
            }))
            build_result = {
                "stats": {}, "native_exports": ["nb_foo_fast"], "aliases": [],
                "manifest": str(manifest),
            }
            (output/"builds.json").write_text(json.dumps({
                "foo.lib": {"modules": [{
                    "kind": "public", "prefix": "nb_foo_",
                    "cold_seconds": 1.0, "warm_seconds": 0.1,
                    "cold": build_result, "warm": build_result,
                }]},
            }))
            (output/"profiles-short.json").write_text(json.dumps([{
                "suite": "short", "key": "000_case", "test": str(workload),
                "timeout": False, "calls": {
                    "interpreted|foo.lib::fast|public": 1,
                },
            }]))

            args = SimpleNamespace(output=output, suite=["short"], case=None,
                                   repetitions=2)
            selected_cases = [("short", "000_case", workload)]
            implementation = {"test": "implementation-v1"}

            def current_definition(key="000_case"):
                profile = json.loads((output/"profiles-short.json").read_text())[0]
                return benchmark.timing_case_definition(
                    args, "short", key, workload, profile)

            def counters(native, fallback=0, errors=0):
                calls = native+fallback+errors
                module_evidence = dict(
                    current_definition()["expected_counter_modules"][0],
                    loaded=True, wrapper_calls=calls,
                    native_completions=native, runtime_fallbacks=fallback,
                    native_errors=errors)
                return {"format": benchmark.COUNTER_FORMAT,
                        "modules": [module_evidence],
                        "totals": {field: module_evidence[field]
                                   for field, _ in benchmark.COUNTER_EXPORTS}}

            def record(key, evidence, pair_count=2):
                run = lambda elapsed, path: {
                    "elapsed": elapsed, "output": str(path), "returncode": 0,
                    "timing_error": None, "timeout": False,
                    "timing_format": benchmark.TIMING_FORMAT,
                }
                definition = current_definition(key)
                return {
                    "suite": "short", "key": key, "test": str(workload),
                    "provenance": definition["provenance"],
                    "profile": {
                        "timeout": False, "returncode": 0,
                        "compiler_counter_error": None,
                        "compiler_counters": evidence,
                        "calls": {"native|foo.lib::nb_foo_fast|public": 1},
                    },
                    "runs": [{
                        "baseline": run(2.0, baseline_output),
                        "native": run(1.0, treatment_output),
                    } for _ in range(pair_count)],
                }

            def write_receipt(records):
                (output/"timings-wall-short.json").write_text(json.dumps({
                    "format": benchmark.WALL_RECEIPT_FORMAT,
                    "implementation": implementation,
                    "records": records,
                }))

            def run_report():
                with mock.patch.object(benchmark, "cases", return_value=selected_cases), \
                        mock.patch.object(benchmark, "timing_implementation_identity",
                                          return_value=implementation), \
                        mock.patch("builtins.print"):
                    benchmark.report(args)

            records = [record("000_case", counters(1)),
                       record("999_unselected", counters(0, fallback=7))]
            self.assertTrue(benchmark.timing_record_valid_for_retry(
                records[0], 2,
                current_definition()["expected_counter_modules"]))
            write_receipt(records)
            run_report()
            summary = json.loads((output/"summary.json").read_text())["suites"]["short"]
            self.assertTrue(summary["compiler_wrapper_evidence_clean"])
            self.assertEqual(summary["compiler_wrapper_calls"], 1)
            self.assertEqual(summary["compiler_runtime_fallbacks"], 0)
            self.assertEqual(summary["compiler_treatment_speedup"], 2.0)
            self.assertNotIn("native_speedup", summary)
            self.assertNotIn("speedup", summary)

            records[0]["provenance"]["treatment_source_digest"] = "stale"
            write_receipt(records)
            run_report()
            summary = json.loads((output/"summary.json").read_text())["suites"]["short"]
            self.assertFalse(summary["compiler_wrapper_evidence_clean"])
            self.assertEqual(summary["stale_timing_cases"], ["000_case"])
            self.assertNotIn("compiler_treatment_speedup", summary)
            self.assertTrue(any("provenance does not match" in item["reason"]
                                for item in summary["compiler_wrapper_evidence_issues"]))

            records[0] = record("000_case", counters(1), pair_count=1)
            self.assertFalse(benchmark.timing_record_valid_for_retry(records[0], 2))
            write_receipt(records)
            run_report()
            summary = json.loads((output/"summary.json").read_text())["suites"]["short"]
            self.assertFalse(summary["compiler_wrapper_evidence_clean"])
            self.assertEqual(summary["matching"], 0)
            self.assertEqual(summary["incomplete_timing_cases"], ["000_case"])
            self.assertEqual(summary["compiler_wrapper_calls"], 0)
            self.assertNotIn("compiler_treatment_speedup", summary)
            self.assertNotIn("native_speedup", summary)
            self.assertTrue(any("expected 2 complete timing pair" in item["reason"]
                                for item in summary["compiler_wrapper_evidence_issues"]))

            records[0] = record("000_case", counters(0, fallback=1))
            write_receipt(records)
            run_report()
            summary = json.loads((output/"summary.json").read_text())["suites"]["short"]
            self.assertFalse(summary["compiler_wrapper_evidence_clean"])
            self.assertEqual(summary["compiler_runtime_fallbacks"], 1)
            self.assertEqual(summary["compiler_treatment_speedup"], 2.0)
            self.assertNotIn("native_speedup", summary)
            self.assertTrue(any("interpreter fallback" in item["reason"]
                                for item in summary["compiler_wrapper_evidence_issues"]))

            records[0] = record("000_case", counters(0, errors=1))
            write_receipt(records)
            run_report()
            summary = json.loads((output/"summary.json").read_text())["suites"]["short"]
            self.assertFalse(summary["compiler_wrapper_evidence_clean"])
            self.assertEqual(summary["compiler_native_errors"], 1)
            self.assertNotIn("native_speedup", summary)
            self.assertTrue(any("native error" in item["reason"]
                                for item in summary["compiler_wrapper_evidence_issues"]))

            records[0] = record("000_case", counters(1))
            records[0]["profile"]["returncode"] = 9
            self.assertFalse(benchmark.timing_record_valid_for_retry(records[0], 2))
            write_receipt(records)
            run_report()
            summary = json.loads((output/"summary.json").read_text())["suites"]["short"]
            self.assertFalse(summary["compiler_wrapper_evidence_clean"])
            self.assertEqual(summary["runtime_counter_cases"], 0)
            self.assertEqual(summary["compiler_wrapper_calls"], 0)
            self.assertNotIn("native_speedup", summary)
            self.assertTrue(any("did not exit successfully" in item["reason"]
                                for item in summary["compiler_wrapper_evidence_issues"]))

            records[0] = record("000_case", counters(1))
            del records[0]["runs"][0]["native"]["timing_format"]
            self.assertFalse(benchmark.timing_record_valid_for_retry(records[0], 2))
            write_receipt(records)
            run_report()
            summary = json.loads((output/"summary.json").read_text())["suites"]["short"]
            self.assertFalse(summary["compiler_wrapper_evidence_clean"])
            self.assertNotIn("native_speedup", summary)
            self.assertIn("000_case", summary["incomplete_timing_cases"])

            profile = json.loads((output/"profiles-short.json").read_text())
            profile[0]["calls"]["interpreted|bar.lib::slow|public"] = 1
            (output/"profiles-short.json").write_text(json.dumps(profile))
            builds = json.loads((output/"builds.json").read_text())
            builds["bar.lib"] = {"error": "strict compile failed"}
            (output/"builds.json").write_text(json.dumps(builds))
            records[0] = record("000_case", counters(1))
            write_receipt(records)
            run_report()
            summary = json.loads((output/"summary.json").read_text())["suites"]["short"]
            self.assertFalse(summary["compiler_wrapper_evidence_clean"])
            self.assertNotIn("native_speedup", summary)
            self.assertTrue(any("strict build failed for bar.lib" in item["reason"]
                                for item in summary["compiler_wrapper_evidence_issues"]))

            del builds["bar.lib"]
            (output/"builds.json").write_text(json.dumps(builds))
            # Rebind the receipt to the now-current treatment while retaining
            # the missing-build condition that report() must surface.
            records[0] = record("000_case", counters(1))
            write_receipt(records)
            run_report()
            summary = json.loads((output/"summary.json").read_text())["suites"]["short"]
            self.assertFalse(summary["compiler_wrapper_evidence_clean"])
            self.assertTrue(any("no strict build record: bar.lib" in item["reason"]
                                for item in summary["compiler_wrapper_evidence_issues"]))

    def test_generated_entry_recognition_uses_prefix_not_library_name(self):
        sources = {"nb_foo_": "foo.lib"}
        self.assertEqual(
            benchmark.generated_entry_source("nb_foo_fast", sources),
            "foo.lib::fast")
        self.assertIsNone(benchmark.generated_entry_source("ordinaryCproc", sources))

    def test_report_separates_eligibility_builds_calls_and_rebinding(self):
        coverage = {
            "foo.lib": {"procedures": {
                "fast": {"native": True, "private": False},
                "slow": {"native": False, "private": False, "reason": "unsupported"},
                "hidden": {"native": True, "private": True},
                "hiddenSlow": {"native": False, "private": True,
                               "reason": "unsupported private"},
            }},
            "other.lib": {"procedures": {
                "alsoFast": {"native": True, "private": False},
            }},
            "broken.lib": {"procedures": {}, "index_error": "bad source"},
        }
        eligibility = benchmark.translator_eligibility_summary(coverage)
        self.assertEqual(eligibility["installed_libraries_seen"], 3)
        self.assertEqual(eligibility["indexed_libraries"], 2)
        self.assertEqual(eligibility["index_failed_libraries"],
                         {"broken.lib": "bad source"})
        self.assertEqual(eligibility["public"], {
            "denominator_indexed_procedures": 3,
            "eligible": 2,
            "rejected": 1,
            "eligible_percent": 200.0/3.0,
        })
        self.assertEqual(eligibility["private"], {
            "denominator_indexed_procedures": 2,
            "eligible": 1,
            "rejected": 1,
            "eligible_percent": 50.0,
        })
        self.assertEqual(eligibility["all"]["denominator_indexed_procedures"], 5)

        called = benchmark.called_eligibility_summary(coverage, {
            "foo.lib::fast", "foo.lib::slow", "foo.lib::hidden",
            "broken.lib::unknown", "missing.lib::unknown",
        })
        self.assertEqual(called["unique_called_procedures"], 5)
        self.assertEqual(called["denominator_analyzed_called_procedures"], 3)
        self.assertEqual(called["eligible_count"], 2)
        self.assertEqual(called["rejected_count"], 1)
        self.assertEqual(called["unknown_count"], 2)
        self.assertEqual(called["eligible"], ["foo.lib::fast", "foo.lib::hidden"])
        self.assertEqual(called["rejected"], ["foo.lib::slow"])
        self.assertEqual(called["unknown"], [
            "broken.lib::unknown", "missing.lib::unknown"])

        scope_args = SimpleNamespace(suite=["short", "absfact-loop"], case="selected",
                                     output=Path("/unused"))
        with mock.patch.object(benchmark, "cases", return_value=[
                ("short", "000_selected", Path("one.tst")),
                ("absfact-loop", "000_absfact_loop", Path("two.tst"))]):
            self.assertEqual(benchmark.report_scope(scope_args), {
                "selected_suites": ["short", "absfact-loop"],
                "case_filter": "selected",
                "selected_cases_by_suite": {"short": 1, "absfact-loop": 1},
                "static_helpers": "all translator-eligible private helpers in selected libraries are built as explicit roots and experimentally rebound",
            })

        builds = {
            "foo.lib": {"modules": [
                {"kind": "public", "prefix": "nb_foo_",
                 "cold_seconds": 2.0, "warm_seconds": 0.25,
                 "cold": {"stats": {"objects_compiled": 1},
                          "native_exports": ["nb_foo_fast"], "aliases": []},
                 "warm": {"stats": {"objects_reused": 1},
                          "native_exports": ["nb_foo_fast"], "aliases": []}},
                {"kind": "helpers", "prefix": "nb_help_",
                 "error": "strict helper build failed"},
            ]},
            "broken.lib": {"error": "library indexing failed"},
        }
        strict = benchmark.strict_build_summary(builds)
        self.assertEqual(strict["mode"], "strict native-only")
        self.assertEqual(strict["successful_modules"], 1)
        self.assertEqual(strict["native_exports"]["total"], 1)
        self.assertEqual(
            strict["native_exports"]["by_module_kind"]["public"],
            {"count": 1, "procedures": ["foo.lib::fast"]})
        self.assertEqual(strict["interpreted_alias_exports"]["total"], 0)
        self.assertEqual(strict["failures"], {
            "broken.lib": "library indexing failed",
            "foo.lib:helpers": "strict helper build failed",
        })
        self.assertFalse(benchmark.rebound_procedure_evidence()["derived"])
        self.assertIsNone(benchmark.rebound_procedure_evidence()["procedures"])
        self.assertIn("not instrumented", benchmark.rebound_procedure_evidence()["reason"])

    def test_scan_cache_uses_versioned_namespace(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            output, prefix = root/"output", root/"prefix"
            library_dir = prefix/"share/singular/LIB"
            library_dir.mkdir(parents=True)
            output.mkdir()
            (library_dir/"tiny.lib").write_text("proc tiny(int n){return(n+1);}\n")
            result = benchmark.scan(SimpleNamespace(prefix=prefix, output=output))
            self.assertTrue(result["tiny.lib"]["procedures"]["tiny"]["native"])
            self.assertTrue((output/"scan-cache"/benchmark.compiler.CACHE_FORMAT/"index").is_dir())
            self.assertFalse((output/"scan-cache"/"index").exists())

    def test_build_uses_only_explicit_native_roots_in_strict_mode(self):
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory)
            (output/"coverage.json").write_text(json.dumps({
                "foo.lib": {
                    "path": "/libraries/foo.lib",
                    "procedures": {
                        "fast": {"native": True, "private": False},
                        "slow": {"native": False, "private": False},
                        "helper": {"native": True, "private": True},
                    },
                },
            }))
            profiles = {("short", "case"): {
                "calls": {"interpreted|foo.lib::fast|public": 1},
            }}
            commands = []

            def compiled(command, **kwargs):
                commands.append(command)
                return SimpleNamespace(returncode=0, stderr="", stdout=json.dumps({
                    "module": "/modules/native.so",
                    "manifest": "/modules/manifest.json",
                    "native_exports": ["native"],
                    "aliases": [],
                    "stats": {},
                }))

            args = SimpleNamespace(output=output, prefix=Path("/prefix"), library=None, jobs=7)
            with mock.patch.object(benchmark, "read_profiles", return_value=profiles), \
                    mock.patch.object(benchmark.subprocess, "run", side_effect=compiled):
                benchmark.build(args)

            self.assertEqual(len(commands), 4)  # cold/warm public and helper variants
            for command in commands:
                self.assertIn("--strict", command)
                self.assertNotIn("slow", command)
                self.assertEqual(command[command.index("--jobs")+1], "7")
            for command in commands[:2]:
                self.assertIn("fast", command)
                self.assertNotIn("helper", command)
            for command in commands[2:]:
                self.assertIn("helper", command)
                self.assertNotIn("fast", command)

    def test_only_native_exports_are_loaded_and_rebound(self):
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory)
            alias_manifest = output/"aliases.json"
            native_manifest = output/"native.json"
            alias_manifest.write_text(json.dumps({
                "module": "/modules/aliases-only.so",
                "exports": ["alias_slow"],
                "native_exports": [],
                "aliases": [],
            }))
            native_manifest.write_text(json.dumps({
                "module": "/modules/native.so",
                "exports": ["native_fast", "native_hidden", "native_special",
                            "native_foreign", "native_slow", "native_method"],
                "native_exports": ["native_fast", "native_hidden", "native_special",
                                   "native_foreign", "native_method"],
                "aliases": [],
                "counters": {
                    "compilerCalls": "native_compilerCalls",
                    "compilerNativeCalls": "native_compilerNativeCalls",
                    "compilerFallbacks": "native_compilerFallbacks",
                    "compilerErrors": "native_compilerErrors",
                },
            }))
            (output/"builds.json").write_text(json.dumps({
                "foo.lib": {"modules": [
                    {"kind": "public", "prefix": "alias_",
                     "warm": {"manifest": str(alias_manifest)}},
                    {"kind": "helpers", "prefix": "native_",
                     "warm": {"manifest": str(native_manifest)}},
                ]},
                "bar.lib": {"modules": [
                    {"kind": "public", "prefix": "alias_",
                     "warm": {"manifest": str(alias_manifest)}},
                ]},
            }))
            (output/"coverage.json").write_text(json.dumps({
                "foo.lib": {"dynamic_dispatch_targets": ["method"], "procedures": {
                    "fast": {"private": False, "parameters": [["list", "value"]]},
                    "hidden": {"private": True, "parameters": []},
                    "special": {"private": False, "parameters": [["intargs", "args"]]},
                    "method": {"private": False, "parameters": []},
                    "slow": {"private": False, "parameters": []},
                }},
                "bar.lib": {"procedures": {
                    "slow": {"private": False, "parameters": []},
                }},
            }))
            args = SimpleNamespace(output=output)

            source = 'LIB "foo.lib";\nfast();\n'
            counter_modules = []
            treated = benchmark.treatment(
                args, source, {"foo.lib"}, counter_modules=counter_modules)
            self.assertIn('load("/modules/native.so");', treated)
            self.assertIn('`"Foo"`::fast=`"Native"`::native_fast;', treated)
            self.assertIn('if(defined(fast)){fast=`"Native"`::native_fast;}', treated)
            self.assertIn('`"Foo"`::hidden=`"Native"`::native_hidden;', treated)
            self.assertNotIn("if(defined(hidden))", treated)
            self.assertNotIn("aliases-only.so", treated)
            self.assertNotIn("native_special", treated)
            self.assertNotIn("native_foreign", treated)
            self.assertNotIn("native_slow", treated)
            self.assertNotIn("native_method", treated)
            self.assertEqual(counter_modules, [{
                "library": "foo.lib", "kind": "helpers", "prefix": "native_",
                "package": '`"Native"`',
                "counters": {
                    "compilerCalls": "native_compilerCalls",
                    "compilerNativeCalls": "native_compilerNativeCalls",
                    "compilerFallbacks": "native_compilerFallbacks",
                    "compilerErrors": "native_compilerErrors",
                },
            }])

            alias_only = 'LIB "bar.lib";\nslow();\n'
            self.assertEqual(benchmark.treatment(args, alias_only, {"bar.lib"}), alias_only)

            legacy = json.loads(native_manifest.read_text())
            legacy["aliases"] = [{"procedure": "slow"}]
            native_manifest.write_text(json.dumps(legacy))
            with self.assertRaisesRegex(RuntimeError, "native-only build stage"):
                benchmark.treatment(args, source, {"foo.lib"})

    def test_synthetic_build_records_serial_parallel_and_warm_runs(self):
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory)
            calls = []

            def compiled(command, **kwargs):
                calls.append(command)
                cache = Path(command[command.index("--cache-dir")+1])
                prefix = command[command.index("--export-prefix")+1]
                module = cache/(prefix+"module.so")
                manifest = cache/(prefix+"manifest.json")
                module.parent.mkdir(parents=True, exist_ok=True)
                module.write_bytes(b"module")
                manifest.write_text("{}")
                return SimpleNamespace(returncode=0, stderr="", stdout=json.dumps({
                    "module": str(module), "manifest": str(manifest),
                    "native_exports": [], "aliases": [], "stats": {},
                }))

            args = SimpleNamespace(output=output, prefix=Path("/prefix"), jobs=4,
                                   timeout=5, synthetic_procedures=3)
            _, prime_source, _ = benchmark.synthetic_definition(args)
            prime = output/"prime.lib"
            prime.write_text(prime_source)
            procedures = benchmark.compiler.library_index(prime_source)["procedures"]
            self.assertEqual(list(procedures), ["syntheticPrime"])
            closure = benchmark.compiler.Closure(
                benchmark.compiler.cache_namespace(output/"analysis-cache"), [])
            benchmark.compiler.analyze_root(closure, str(prime), "syntheticPrime")
            with mock.patch.object(benchmark.subprocess, "run", side_effect=compiled):
                result = benchmark.synthetic_build(args)
            self.assertEqual(len(calls), 6)  # ABI prime + cold/warm for each width
            self.assertEqual([command[command.index("--jobs")+1] for command in calls],
                             ["1", "1", "1", "4", "4", "4"])
            self.assertEqual(result["configuration"]["procedures"], 3)
            self.assertTrue(benchmark.valid_synthetic_receipt(result, args))
            changed_prefix = SimpleNamespace(**vars(args))
            changed_prefix.prefix = Path("/different-prefix")
            self.assertFalse(benchmark.valid_synthetic_receipt(result, changed_prefix))

            original_digest = benchmark.compiler.file_digest
            runtime = benchmark.compiler.HERE/"native_runtime.h"
            with mock.patch.object(
                    benchmark.compiler, "file_digest",
                    side_effect=lambda path: ("changed" if Path(path)==runtime
                                              else original_digest(path))):
                self.assertFalse(benchmark.valid_synthetic_receipt(result, args))
            with mock.patch.dict(os.environ, {"CXX": "different-cxx"}):
                self.assertFalse(benchmark.valid_synthetic_receipt(result, args))
            with mock.patch.dict(os.environ,
                                 {"PATH": os.environ.get("PATH", "")+os.pathsep+"/changed"}):
                self.assertFalse(benchmark.valid_synthetic_receipt(result, args))
            alternate_pkg_config = output/"alternate-pkg-config"
            alternate_pkg_config.write_text("alternate")
            original_which = benchmark.shutil.which
            with mock.patch.object(
                    benchmark.shutil, "which",
                    side_effect=lambda command: (str(alternate_pkg_config)
                                                 if command=="pkg-config"
                                                 else original_which(command))):
                self.assertFalse(benchmark.valid_synthetic_receipt(result, args))
            cached_calls = []
            with mock.patch.object(benchmark.subprocess, "run", side_effect=cached_calls.append):
                self.assertEqual(benchmark.synthetic_build(args), result)
            self.assertEqual(cached_calls, [])

            broken = dict(result)
            broken["runs"] = {}
            self.assertFalse(benchmark.valid_synthetic_receipt(broken, args))


if __name__ == "__main__":
    unittest.main()
