#!/usr/bin/env python3
"""
Runs the test program suite by suite, each in a process of its own with a
time limit, and prints the output of those that fail. A test that hangs is
named, with the stacks of its threads and fibers (SIGQUIT), and the rest of
its suite then runs without it. The macOS workflow uses it: one run there
tells of every failure.

    tests/run.py [-j <processes>] [-t <seconds per suite>] <test program> [<gtest filter>]
    tests/run.py --whole [-t <seconds>] <test program>    # every suite, in one process
"""

import argparse
import concurrent.futures
import os
import re
import signal
import subprocess
import sys
import tempfile
import time

MAX_HANGS = 5       # of one suite, after which its other tests don't run
MAX_OUTPUT = 40000  # characters of a run's output to print


def run(program, tests, timeout):
    """ Runs the tests that a filter names: (exit status, or None if it hung; output). """
    with tempfile.TemporaryFile() as out:
        p = subprocess.Popen([program, "--gtest_filter=" + tests], stdin=subprocess.DEVNULL,
                             stdout=out, stderr=subprocess.STDOUT, process_group=0)
        try:
            status = p.wait(timeout)
        except subprocess.TimeoutExpired:
            status = None
            p.send_signal(signal.SIGQUIT)
            try:
                p.wait(15)
            except subprocess.TimeoutExpired:
                pass
        try:
            os.killpg(p.pid, signal.SIGKILL)  # the test program, and what it left running
        except (ProcessLookupError, PermissionError):
            pass
        p.wait()
        out.seek(0)
        return status, out.read().decode(errors="replace")


def shorten(out, failed):
    """ Of a long output, that of the tests that failed, and the end. """
    if len(out) <= MAX_OUTPUT:
        return out
    parts = []
    for t in failed:
        m = re.search(r"^\[ RUN      \] " + re.escape(t) + r"$.*?^\[  FAILED  \] [^\n]*", out, re.M | re.S)
        parts.append(m[0][:MAX_OUTPUT // 4] if m else t)
    return "\n[...]\n".join(parts + [out[-MAX_OUTPUT // 2:]])


def run_suite(program, suite, timeout):
    """ (problems, output to print, seconds) """
    start = time.monotonic()
    problems, output, skip = [], [], []
    while True:
        status, out = run(program, suite + "*" + ("-" + ":".join(skip) if skip else ""), timeout)
        failed = sorted(set(re.findall(r"^\[  FAILED  \] (\S+\.\S+?),? .*\(\d+ ms\)$", out, re.M)))
        problems += [f"FAILED {t}" for t in failed]
        if status != 0:
            output.append(shorten(out, failed))
        started = re.findall(r"^\[ RUN      \] (\S+)", out, re.M)
        ended = re.findall(r"^\[ *(?:OK|FAILED|SKIPPED) *\] (\S+?),? .*\(\d+ ms\)$", out, re.M)
        last = started[-1] if started and started[-1] not in ended else None
        if status is None or (status not in (0, 1) and last):
            problems.append(f"{'HUNG' if status is None else f'DIED (status {status})'} {last or suite or 'the test program'}")
            if last and len(skip) < MAX_HANGS:
                skip += started  # go on after it
                continue
        elif status != 0 and not failed:
            problems.append(f"FAILED {suite or 'the test program'} (status {status})")
        return problems, "\n".join(output), time.monotonic() - start


def main():
    # A shell's background job ignores these, which the signal tests need.
    signal.signal(signal.SIGINT, signal.default_int_handler)
    signal.signal(signal.SIGQUIT, signal.SIG_DFL)
    a = argparse.ArgumentParser()
    a.add_argument("-j", type=int, default=2)
    a.add_argument("-t", type=float, default=180)
    a.add_argument("--whole", action="store_true")
    a.add_argument("program")
    a.add_argument("filter", nargs="?", default="*")
    a = a.parse_args()
    program = os.path.abspath(a.program)
    listed = subprocess.run([program, "--gtest_list_tests", "--gtest_filter=" + a.filter], check=True,
                            stdout=subprocess.PIPE, text=True).stdout
    suites = re.findall(r"^(\S+\.)(?:\s|$)", listed, re.M)
    if a.whole:
        suites = [""]
    if not suites:
        sys.exit("no tests")
    problems = []
    with concurrent.futures.ThreadPoolExecutor(a.j) as pool:
        runs = {pool.submit(run_suite, program, s, a.t): s for s in suites}
        for f in concurrent.futures.as_completed(runs):
            found, output, seconds = f.result()
            print(f"{'FAIL' if found else 'ok'}  {runs[f][:-1] or 'the test program'}  {seconds:.1f} s", flush=True)
            if found:
                print(output, flush=True)
                problems += found
    print(f"\n{len(suites)} suites, {len(problems)} problems")
    for p in problems:
        print("  " + p)
    sys.exit(1 if problems else 0)


main()
