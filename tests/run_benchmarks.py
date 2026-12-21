#!/usr/bin/env python3
"""
RelBounds Benchmark, Ablation, and Baseline Comparison Suite.
Runs:
  1. Level 1-8 competitive programming benchmarks with RelBounds (--domain=product, --interproc)
  2. Domain ablation (interval vs octagon vs tvpi vs product, intraprocedural vs interprocedural)
  3. Baseline comparison against Clang -Warray-bounds, Clang Static Analyzer, and Cppcheck
"""

import argparse
import glob
import json
import os
import re
import subprocess
import sys
import time


def run_relbounds(binary, cpp_file, domain="product", interproc=True, extra_flags=None):
    cmd = [binary, cpp_file, f"--domain={domain}", "--audit-redundant", "--format=json"]
    cmd.append("--interproc" if interproc else "--no-interproc")
    if extra_flags:
        cmd.extend(extra_flags)
    cmd.extend(["--", "-std=c++20"])
    t0 = time.perf_counter()
    p = subprocess.run(cmd, capture_output=True, text=True)
    dt_ms = (time.perf_counter() - t0) * 1000.0
    if p.returncode != 0:
        return None, dt_ms, p.stderr
    try:
        data = json.loads(p.stdout)
        return data, dt_ms, p.stderr
    except json.JSONDecodeError:
        return None, dt_ms, p.stdout + "\n" + p.stderr


def run_clang_warray_bounds(cpp_file):
    cmd = ["clang++", "-std=c++20", "-O2", "-Wall", "-Wextra", "-Warray-bounds", "-fsyntax-only", cpp_file]
    p = subprocess.run(cmd, capture_output=True, text=True)
    warns = [l for l in p.stderr.splitlines() if "warning:" in l and ("bounds" in l or "array" in l or "index" in l)]
    return len(warns), p.stderr


def run_clang_static_analyzer(cpp_file):
    cmd = [
        "clang++", "--analyze", "-std=c++20",
        "-Xanalyzer", "-analyzer-checker=core,security.ArrayBound",
        "-o", "/tmp/csa_out.plist", cpp_file
    ]
    p = subprocess.run(cmd, capture_output=True, text=True)
    warns = [
        l for l in p.stderr.splitlines()
        if "warning:" in l and "Path diagnostic report is not generated" not in l
    ]
    return len(warns), p.stderr


def run_cppcheck(cpp_file):
    cmd = ["cppcheck", "--enable=all", "--std=c++20", "--suppress=missingIncludeSystem",
           "--suppress=unusedFunction", "--suppress=constParameterReference",
           "--suppress=constVariableReference", "--quiet", cpp_file]
    p = subprocess.run(cmd, capture_output=True, text=True)
    warns = [l for l in p.stderr.splitlines() if "error:" in l or "warning:" in l]
    return len(warns), p.stderr


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--binary", default="/build/relbounds")
    parser.add_argument("--bench-dir", default="/workspace/tests/cp_benchmarks")
    parser.add_argument("--mode", choices=["detailed", "ablation", "baseline", "all"], default="detailed")
    args = parser.parse_args()

    files = sorted(glob.glob(os.path.join(args.bench_dir, "level*.cpp")))
    if not files:
        print("No level*.cpp files found in", args.bench_dir, file=sys.stderr)
        sys.exit(1)

    if args.mode in ("detailed", "all"):
        print("=== RelBounds Detailed Results on Level 1-8 CP Benchmarks ===")
        for f in files:
            name = os.path.basename(f)
            data, dt_ms, err = run_relbounds(args.binary, f, "product", True)
            if not data:
                print(f"[ERROR] {name}: {err}")
                continue
            s = data["summary"]
            print(f"\n--- {name} ({s['total_access_checks']} accesses, {data['elapsed_ms']:.1f} ms) ---")
            print(f"  SAFE={s['proved_safe']}  PROVED_OOB={s['proved_oob']}  "
                  f"POTENTIAL_OOB={s['potential_oob']}  UNPROVEN={s['unproven']}  "
                  f"REDUNDANT={s['redundant_checks']}/{s['total_bounds_checks']}  "
                  f"CALL_WARNS={s['callsite_warnings']}")
            for w in data.get("callsite_warnings", []):
                print(f"    [CALLSITE L{w['line']}] {w['message']} | inv={w['invariants']}")
            for item in data.get("findings", []):
                red = " [REDUNDANT]" if item["redundant_check"] else ""
                print(f"    [L{item['line']} {item['function']}] {item['verdict']}{red}: {item['expr']} | inv={item['invariants']}")

    if args.mode in ("ablation", "all"):
        print("\n=== Domain & Interprocedural Ablation Table ===")
        configs = [
            ("interval", False, "Interval (Intra)"),
            ("octagon", False, "Octagon (Intra)"),
            ("tvpi", False, "TVPI (Intra)"),
            ("product", False, "Product (Intra)"),
            ("product", True, "Product (Interproc)"),
        ]
        header = f"{'Config':<22} | {'Safe':>5} | {'ProvedOOB':>9} | {'PotOOB':>6} | {'Unproven':>8} | {'Redundant':>9} | {'CallWarn':>8} | {'Time(ms)':>8}"
        print(header)
        print("-" * len(header))
        for dom, ip, label in configs:
            tot_safe = tot_poob = tot_potoob = tot_unp = tot_red = tot_cw = 0
            tot_ms = 0.0
            for f in files:
                data, _, _ = run_relbounds(args.binary, f, dom, ip)
                if not data:
                    continue
                s = data["summary"]
                tot_safe += s["proved_safe"]
                tot_poob += s["proved_oob"]
                tot_potoob += s["potential_oob"]
                tot_unp += s["unproven"]
                tot_red += s["redundant_checks"]
                tot_cw += s["callsite_warnings"]
                tot_ms += data["elapsed_ms"]
            print(f"{label:<22} | {tot_safe:>5} | {tot_poob:>9} | {tot_potoob:>6} | {tot_unp:>8} | {tot_red:>9} | {tot_cw:>8} | {tot_ms:>8.1f}")

    if args.mode in ("baseline", "all"):
        print("\n=== Baseline Tool Comparison on Level 1-8 CP Benchmarks ===")
        header = f"{'Benchmark':<30} | {'Clang -Wab':>10} | {'CSA':>5} | {'Cppcheck':>8} | {'RelBounds Safe':>14} | {'RelBounds Alerts':>16} | {'Redundant .at':>13}"
        print(header)
        print("-" * len(header))
        for f in files:
            name = os.path.basename(f)
            c_w, _ = run_clang_warray_bounds(f)
            csa_w, _ = run_clang_static_analyzer(f)
            cpp_w, _ = run_cppcheck(f)
            data, _, _ = run_relbounds(args.binary, f, "product", True)
            s = data["summary"]
            rb_alerts = s["proved_oob"] + s["potential_oob"] + s["callsite_warnings"]
            print(f"{name:<30} | {c_w:>10} | {csa_w:>5} | {cpp_w:>8} | {s['proved_safe']:>7}/{s['total_access_checks']:<6} | {rb_alerts:>16} | {s['redundant_checks']:>6}/{s['total_bounds_checks']:<6}")


if __name__ == "__main__":
    main()
