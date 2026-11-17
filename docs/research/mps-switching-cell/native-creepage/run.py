"""Opt-in, fail-closed process-parallel native creepage prototype (not a CI gate)."""
import argparse
from concurrent.futures import ThreadPoolExecutor, as_completed
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import time

PROTOCOL = 1
ENV_KEYS = ("MPS_CREEPAGE_SHARD_INDEX", "MPS_CREEPAGE_SHARD_COUNT", "MPS_CREEPAGE_RECEIPT")


def sha256(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def write_json(path, data):
    Path(path).write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")


def canonical(violation):
    """Compare complete native records, including UUIDs, positions and descriptions."""
    return json.dumps(violation, sort_keys=True, separators=(",", ":"))


def creepage(report):
    rows = report.get("violations")
    if not isinstance(rows, list):
        raise ValueError("Native report missing violations array")
    return [r for r in rows if r.get("type") == "creepage"]


def validate_receipts(receipts, workers):
    if len(receipts) != workers:
        raise ValueError("Missing shard receipt")
    totals = set()
    for index, receipt in enumerate(receipts):
        if (receipt.get("protocol"), receipt.get("index"), receipt.get("count")) != (PROTOCOL, index, workers):
            raise ValueError("Wrong shard identity/protocol")
        total = receipt.get("total_pairs")
        completed = receipt.get("completed_pairs")
        if type(total) is not int or total < 1 or type(completed) is not int:
            raise ValueError("Invalid or empty pair universe")
        expected = total // workers + int(index < total % workers)
        if completed != expected:
            raise ValueError("Incomplete shard")
        totals.add(total)
    if len(totals) != 1:
        raise ValueError("Workers disagree on pair universe")
    return totals.pop()


def execute(cli, board, output, config, workers=2, timeout=600, threads_per_worker=2):
    cli, board, output, config = (Path(x).resolve() for x in (cli, board, output, config))
    if not 1 <= workers <= 64 or timeout <= 0 or not 1 <= threads_per_worker <= 32:
        raise ValueError("workers must be 1..64, threads 1..32; timeout must be positive")
    if not cli.is_file() or not config.is_dir() or board.suffix != ".kicad_pcb":
        raise ValueError("Need executable, board and explicit KiCad config directory")
    if output == board.parent or board.parent in output.parents or config == output or config in output.parents:
        raise ValueError("Output must be outside input board/config directories")
    # Never reuse output: stale receipts or reports must not turn failures into passes.
    output.mkdir(parents=True, exist_ok=False)
    started = time.perf_counter()
    clean_env = {k: v for k, v in os.environ.items() if k not in ENV_KEYS}
    if (cli.parent / 'data').is_dir():
        clean_env['KICAD_STOCK_DATA_HOME'] = str(cli.parent / 'data')
    inputs = [board, board.with_suffix(".kicad_pro"), board.with_suffix(".kicad_dru")]
    try:
        if not all(p.is_file() for p in inputs):
            raise ValueError("Board, full project and rules are required")
        version = subprocess.run([str(cli), "version"], env=clean_env, capture_output=True,
                                 text=True, timeout=30, check=True).stdout.strip()
        if version != "10.0.8":
            raise ValueError("Prototype pinned to KiCad 10.0.8; got " + version)
        before = {str(p): sha256(p) for p in inputs}
        snapshot = output / "snapshot"
        snapshot.mkdir()
        for path in inputs:
            shutil.copy2(path, snapshot / path.name)
        # Capture config once; each worker gets a private copy to avoid shared writes.
        shutil.copytree(config, snapshot / "config")
        snapshot_hashes = {str(p.relative_to(snapshot)): sha256(p)
                           for p in snapshot.rglob("*") if p.is_file()}
        manifest = {"protocol": PROTOCOL, "version": version, "cli": str(cli),
                    "cli_sha256": sha256(cli), "workers": workers,
                    "native_module_sha256": {str(p.resolve()): sha256(p) for p in
                        (cli.parent / "_pcbnew.kiface", cli.parent / "../pcbnew/_pcbnew.kiface")
                        if p.is_file()},
                    "threads_per_worker": threads_per_worker,
                    "input_sha256": before, "snapshot_sha256": snapshot_hashes,
                    "status": "RUNNING", "scope": "creepage-only, experimental"}
        write_json(output / "manifest.json", manifest)

        def worker(index):
            directory = output / ("worker-%02d" % index)
            directory.mkdir()
            for path in inputs:
                shutil.copy2(snapshot / path.name, directory / path.name)
            shutil.copytree(snapshot / "config", directory / "config")
            advanced = directory / "config" / "10.0" / "kicad_advanced"
            advanced.parent.mkdir(parents=True, exist_ok=True)
            settings = advanced.read_text(encoding="utf-8") if advanced.exists() else ""
            # Only alter the resource limit, in private configuration copies. Other
            # advanced options (especially creepage slot geometry) remain untouched.
            settings = re.sub(r"(?m)^[ \t]*MaximumThreads[ \t]*=.*(?:\n|$)", "", settings)
            advanced.write_text("MaximumThreads=%d\n" % threads_per_worker + settings, encoding="utf-8")
            receipt_path = directory / "receipt.json"
            env = dict(clean_env, KICAD_CONFIG_HOME=str(directory / "config"),
                       MPS_CREEPAGE_SHARD_INDEX=str(index), MPS_CREEPAGE_SHARD_COUNT=str(workers),
                       MPS_CREEPAGE_RECEIPT=str(receipt_path))
            command = [str(cli), "pcb", "drc", "--format", "json", "--severity-all",
                       "--exit-code-violations", "--output", str(directory / "native.json"),
                       str(directory / board.name)]
            start = time.perf_counter()
            with (directory / "stdout.log").open("w") as stdout, (directory / "stderr.log").open("w") as stderr:
                # Timeout only kills the child this worker launched, never another KiCad run.
                result = subprocess.run(command, env=env, stdout=stdout, stderr=stderr, timeout=timeout)
            if result.returncode not in (0, 5):
                raise RuntimeError("Worker %d exit %d" % (index, result.returncode))
            receipt = json.loads(receipt_path.read_text(encoding="utf-8"))
            report = json.loads((directory / "native.json").read_text(encoding="utf-8"))
            violations = creepage(report)
            for path in inputs:
                if sha256(directory / path.name) != before[str(path)]:
                    raise RuntimeError("Worker changed input " + path.name)
            return index, receipt, violations, time.perf_counter() - start

        results = {}
        with ThreadPoolExecutor(max_workers=workers) as pool:
            futures = [pool.submit(worker, i) for i in range(workers)]
            for future in as_completed(futures):
                index, receipt, rows, elapsed = future.result()
                results[index] = (receipt, rows, elapsed)
                print("completed worker %d/%d: %d pairs in %.2fs" %
                      (index + 1, workers, receipt["completed_pairs"], elapsed), flush=True)
        total = validate_receipts([results[i][0] for i in range(workers)], workers)
        violations = [row for i in range(workers) for row in results[i][1]]
        # Whole-net-pair ownership retains native cross-layer deduplication. Do not
        # silently discard duplicates: a duplicate would indicate a partitioning bug.
        keys = [canonical(row) for row in violations]
        if len(set(keys)) != len(keys):
            raise RuntimeError("Duplicate native violation across shards")
        if {str(p): sha256(p) for p in inputs} != before:
            raise RuntimeError("Source inputs changed during run")
        manifest.update(status="COMPLETE", total_pairs=total, elapsed_seconds=time.perf_counter()-started,
                        worker_seconds=[results[i][2] for i in range(workers)])
        write_json(output / "manifest.json", manifest)
        combined = {"status": "COMPLETE", "scope": "creepage-only, experimental",
                    "violations": sorted(violations, key=canonical), "provenance": manifest}
        write_json(output / "creepage.json", combined)
        return combined
    except Exception as error:
        if "manifest" in locals():
            manifest.update(status="INCOMPLETE", error=str(error))
            write_json(output / "manifest.json", manifest)
        write_json(output / "failure.json", {"status": "INCOMPLETE", "error": str(error),
                                             "elapsed_seconds": time.perf_counter()-started})
        raise


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("board", type=Path)
    ap.add_argument("--cli", required=True, type=Path)
    ap.add_argument("--config", required=True, type=Path)
    ap.add_argument("--output", required=True, type=Path)
    ap.add_argument("--workers", type=int, default=2)
    ap.add_argument("--timeout", type=float, default=600)
    ap.add_argument("--threads-per-worker", type=int, default=2)
    args = ap.parse_args()
    result = execute(args.cli, args.board, args.output, args.config, args.workers, args.timeout,
                     args.threads_per_worker)
    print("Experimental creepage: %d violation(s)" % len(result["violations"]))
    return 5 if result["violations"] else 0


if __name__ == "__main__":
    raise SystemExit(main())
