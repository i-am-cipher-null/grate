#!/usr/bin/env python3
"""Python 3.4 compatible runner for the s69 characterization manifest.

tests/grate/asm_characterize.py needs Python 3.6 or newer; the AC100 image
ships Python 3.4, so it cannot run the manifest on the device. This runner
takes the same manifest schema and writes the same results.tsv columns and
per-run logs, without f-strings or other newer syntax.

Behaviour matches the shared runner: every control runs before the sweep and
again after it, a failed control prevents variants from running, and each run
is checked against the case's expected word both by the assembler and here.
"""

import argparse
import csv
import datetime
import hashlib
import json
import os
import re
import signal
import subprocess
import sys
import time

RESULT_RE = re.compile(r"^result\s+(0x[0-9a-fA-F]{8})\s*$", re.MULTILINE)
FIELDS = [
    "timestamp_utc", "phase", "name", "iteration", "status", "exit_code",
    "timed_out", "result", "expected", "elapsed_ms", "stdout", "stderr",
    "command", "source_sha256",
]


def word(value, where):
    if isinstance(value, bool):
        raise ValueError("%s: expected a 32-bit result word" % where)
    if isinstance(value, int):
        result = value
    elif isinstance(value, str):
        try:
            result = int(value, 0)
        except ValueError:
            raise ValueError("%s: expected an integer or 0x-prefixed word" % where)
    else:
        raise ValueError("%s: expected an integer or 0x-prefixed word" % where)
    if not 0 <= result <= 0xffffffff:
        raise ValueError("%s: result is outside the 32-bit range" % where)
    return result


def slug(value):
    return (re.sub(r"[^A-Za-z0-9_.-]+", "_", value).strip("_.-") or "step")[:64]


def execute(command, timeout):
    start = time.time()
    process = subprocess.Popen(
        command, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        start_new_session=True)
    timed_out = False
    try:
        stdout, stderr = process.communicate(timeout=timeout)
    except subprocess.TimeoutExpired:
        timed_out = True
        try:
            os.killpg(process.pid, signal.SIGTERM)
        except OSError:
            process.terminate()
        try:
            stdout, stderr = process.communicate(timeout=1)
        except subprocess.TimeoutExpired:
            try:
                os.killpg(process.pid, signal.SIGKILL)
            except OSError:
                process.kill()
            stdout, stderr = process.communicate()
    return process.returncode, stdout, stderr, timed_out, (time.time() - start) * 1000.0


def run_step(assembler, program, step, phase, iteration, timeout, output,
             writer, stream):
    name = step.get("name")
    if not isinstance(name, str) or not name:
        raise ValueError("%s: each step needs a name" % phase)
    paths = {}
    for stage in ("vs", "fs", "lnk"):
        path = step.get(stage) or program.get(stage)
        if not isinstance(path, str) or not os.path.isfile(path):
            raise ValueError("%s.%s: file does not exist: %s" % (phase, name, path))
        paths[stage] = path

    command = [assembler, "--vs", paths["vs"], "--fs", paths["fs"],
               "--lnk", paths["lnk"], "--result", "--testonly"]
    expected = None
    if step.get("expected") is not None:
        expected = word(step["expected"], "%s.%s.expected" % (phase, name))
        command.extend(("--expected", "0x%08X" % expected))

    (rc, stdout, stderr, timed_out, elapsed) = execute(command, timeout)
    stdout = stdout.decode("utf-8", "replace")
    stderr = stderr.decode("utf-8", "replace")

    base = "%s-%s-%03d" % (slug(phase), slug(name), iteration)
    stdout_path = os.path.join(output, "logs", base + ".stdout")
    stderr_path = os.path.join(output, "logs", base + ".stderr")
    for path, text in ((stdout_path, stdout), (stderr_path, stderr)):
        stream_handle = open(path, "w")
        stream_handle.write(text)
        stream_handle.close()

    matches = RESULT_RE.findall(stdout)
    result = int(matches[0], 16) if len(matches) == 1 else None
    if timed_out:
        status = "timeout"
    elif rc != 0:
        status = "exit-error"
    elif len(matches) != 1:
        status = "missing-result" if not matches else "multiple-results"
    elif expected is not None and result != expected:
        status = "mismatch"
    else:
        status = "pass"

    hashes = {}
    for stage, path in paths.items():
        handle = open(path, "rb")
        hashes[stage] = hashlib.sha256(handle.read()).hexdigest()
        handle.close()

    row = {
        "timestamp_utc": datetime.datetime.utcnow().isoformat() + "Z",
        "phase": phase,
        "name": name,
        "iteration": iteration,
        "status": status,
        "exit_code": "" if rc is None else rc,
        "timed_out": "true" if timed_out else "false",
        "result": "" if result is None else "0x%08X" % result,
        "expected": "" if expected is None else "0x%08X" % expected,
        "elapsed_ms": "%.3f" % elapsed,
        "stdout": os.path.join("logs", base + ".stdout"),
        "stderr": os.path.join("logs", base + ".stderr"),
        "command": json.dumps(command, separators=(",", ":")),
        "source_sha256": json.dumps(hashes, sort_keys=True, separators=(",", ":")),
    }
    writer.writerow(row)
    stream.flush()
    print("%-14s %-28.28s run %d: %s%s"
          % (phase, name, iteration, status,
             "" if result is None else " result=0x%08X" % result))
    sys.stdout.flush()
    return status


def git_value(*args):
    try:
        process = subprocess.Popen(["git", "rev-parse"] + list(args),
                                   stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
        return process.communicate()[0].decode("utf-8", "replace").strip()
    except OSError:
        return None


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("manifest")
    parser.add_argument("--assembler", required=True)
    parser.add_argument("--output", required=True)
    parser.add_argument("--repeat", type=int)
    parser.add_argument("--control-repeat", type=int, default=1)
    parser.add_argument("--timeout", type=float)
    args = parser.parse_args(argv[1:])

    manifest_path = os.path.abspath(args.manifest)
    handle = open(manifest_path, "rb")
    manifest_bytes = handle.read()
    handle.close()
    manifest = json.loads(manifest_bytes.decode("utf-8"))
    program = manifest["program"]
    controls = manifest["controls"]
    variants = manifest["variants"]
    repeat = args.repeat if args.repeat is not None else manifest.get("repeat", 3)
    timeout = args.timeout if args.timeout is not None else manifest.get("timeout", 20)

    assembler = os.path.abspath(args.assembler)
    if not os.access(assembler, os.X_OK):
        parser.error("assembler is missing or not executable: %s" % assembler)

    output = os.path.abspath(args.output)
    if os.path.isdir(output) and os.listdir(output):
        parser.error("output directory is not empty: %s" % output)
    if not os.path.isdir(output):
        os.makedirs(output)
    if not os.path.isdir(os.path.join(output, "logs")):
        os.makedirs(os.path.join(output, "logs"))

    metadata = {
        "name": manifest.get("name"),
        "created_utc": datetime.datetime.utcnow().isoformat() + "Z",
        "manifest": manifest_path,
        "manifest_sha256": hashlib.sha256(manifest_bytes).hexdigest(),
        "assembler": assembler,
        "git_commit": git_value("HEAD"),
        "python": sys.version.split()[0],
        "platform": sys.platform,
        "repeat": repeat,
        "control_repeat": args.control_repeat,
        "timeout_seconds": timeout,
        "runner": "tests/grate/asm/s69/s69_runner.py (Python 3.4 compatible)",
    }

    statuses = []
    variants_started = False
    stream = open(os.path.join(output, "results.tsv"), "w")
    writer = csv.DictWriter(stream, fieldnames=FIELDS, delimiter="\t",
                            lineterminator="\n")
    writer.writeheader()
    stream.flush()
    try:
        for control in controls:
            for iteration in range(1, args.control_repeat + 1):
                statuses.append(run_step(assembler, program, control, "control-before",
                                         iteration, timeout, output, writer, stream))
        if all(status == "pass" for status in statuses):
            variants_started = True
            for variant in variants:
                count = variant.get("repeat", repeat)
                for iteration in range(1, count + 1):
                    statuses.append(run_step(assembler, program, variant, "variant",
                                             iteration, timeout, output, writer, stream))
        if variants_started:
            for control in controls:
                for iteration in range(1, args.control_repeat + 1):
                    statuses.append(run_step(assembler, program, control, "control-after",
                                             iteration, timeout, output, writer, stream))
    finally:
        stream.close()

    summary = {
        "success": bool(statuses) and all(status == "pass" for status in statuses),
        "variants_started": variants_started,
        "runs": len(statuses),
        "passed": sum(1 for status in statuses if status == "pass"),
        "failed": sum(1 for status in statuses if status != "pass"),
        "results_file": "results.tsv",
        "logs_directory": "logs/",
    }
    metadata["summary"] = summary
    handle = open(os.path.join(output, "metadata.json"), "w")
    json.dump(metadata, handle, indent=2)
    handle.write("\n")
    handle.close()
    print(json.dumps(summary, indent=2))
    return 0 if summary["success"] else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
