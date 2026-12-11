#!/usr/bin/env python3
"""Exercise the Flow Distribution Console HTTP API against the prescribed
Chinese benchmark sequence and check the supplied anchors/tolerances.

This script uses only the Python standard library.  It is intended to be run
by scripts/verify_sequence.sh after starting the C++ server, but can also be
run directly against a Docker Compose deployment:

    python3 scripts/http_sequence_check.py --base-url http://127.0.0.1:8080 \
        --output-dir "$SOLO_CHECK_OUTPUT_DIR"
"""

from __future__ import annotations

import argparse
import json
import math
import os
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path


def request_json(base_url: str, method: str, path: str, payload=None, timeout: float = 20.0):
    data = None
    headers = {"Accept": "application/json"}
    if payload is not None:
        data = json.dumps(payload, ensure_ascii=False).encode("utf-8")
        headers["Content-Type"] = "application/json"
    req = urllib.request.Request(base_url.rstrip("/") + path, data=data, headers=headers, method=method)
    started = time.perf_counter()
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            raw = resp.read()
            status = resp.status
    except urllib.error.HTTPError as exc:
        raw = exc.read()
        status = exc.code
    wall_ms = (time.perf_counter() - started) * 1000.0
    try:
        body = json.loads(raw.decode("utf-8"))
    except Exception:
        body = {"_raw": raw.decode("utf-8", "replace")}
    return status, body, wall_ms


def wait_for_health(base_url: str, attempts: int = 100, delay: float = 0.05) -> dict:
    last = None
    for _ in range(attempts):
        status, body, _ = request_json(base_url, "GET", "/api/health", timeout=2)
        if status == 200 and body.get("ok") is True:
            return body
        last = body
        time.sleep(delay)
    raise RuntimeError(f"server did not become healthy: {last!r}")


def close_enough(actual: float, expected: float, tol: float) -> bool:
    return isinstance(actual, (int, float)) and math.isfinite(actual) and abs(actual - expected) <= tol


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--base-url", default=os.environ.get("FLOW_BASE_URL", "http://127.0.0.1:18080"))
    parser.add_argument("--output-dir", default=os.environ.get("SOLO_CHECK_OUTPUT_DIR", "/tmp/solo-check"))
    args = parser.parse_args()

    out_dir = Path(args.output_dir)
    out_dir.mkdir(parents=True, exist_ok=True)

    health = wait_for_health(args.base_url)
    evidence = {"baseUrl": args.base_url, "health": health, "calls": []}
    checks = []

    def record(name: str, ok: bool, detail: str, expected=None, actual=None, tol=None):
        item = {"name": name, "pass": bool(ok), "detail": detail,
                "expected": expected, "actual": actual, "tolerance": tol}
        checks.append(item)
        print(f"[{'PASS' if ok else 'FAIL'}] {name}: {detail}")
        return ok

    def call(name: str, method: str, path: str, payload=None):
        status, body, wall_ms = request_json(args.base_url, method, path, payload)
        evidence["calls"].append({"name": name, "method": method, "path": path,
                                  "httpStatus": status, "wallMs": wall_ms, "response": body})
        print(f"CALL {name}: HTTP {status}, wall {wall_ms:.1f} ms")
        if status != 200:
            raise RuntimeError(f"{name} failed HTTP {status}: {body}")
        return body

    call("reset", "POST", "/api/reset", {})
    r1 = call("solve_0.16_0.8_1.5", "POST", "/api/solve",
              {"m": 0.16, "U": 0.8, "tau": 1.5})
    state1 = call("state_after_first", "GET", "/api/state")
    r2 = call("continue_0.6_1_reject", "POST", "/api/solve",
              {"m": 0.16, "U": 0.6, "tau": 1.0})
    state2 = call("state_after_rejection", "GET", "/api/state")
    refill = call("refill_tank", "POST", "/api/refill", {})
    state_refill = call("state_after_refill", "GET", "/api/state")
    r3 = call("solve_refill_0.8_1", "POST", "/api/solve",
              {"m": 0.16, "U": 0.8, "tau": 1.0})
    state3 = call("state_after_final", "GET", "/api/state")

    g1_64 = (r1.get("grids") or {}).get("64") or {}
    g1_32 = (r1.get("grids") or {}).get("32") or {}
    g3_64 = (r3.get("grids") or {}).get("64") or {}
    g3_32 = (r3.get("grids") or {}).get("32") or {}

    q_tol = 0.02
    metric_tol = 6e-3

    record("first accepted", r1.get("accepted") is True,
           f"status={r1.get('status')}", True, r1.get("accepted"))
    record("first q*=0.78 ±0.02", close_enough(r1.get("qStar"), 0.78, q_tol),
           f"qStar={r1.get('qStar'):.6f}", 0.78, r1.get("qStar"), q_tol)
    record("first fine ΔE=0.721 ±0.006", close_enough(g1_64.get("deltaE"), 0.721, metric_tol),
           f"N64 deltaE={g1_64.get('deltaE'):.9f}; N32={g1_32.get('deltaE'):.9f}",
           0.721, g1_64.get("deltaE"), metric_tol)
    record("first fine s=0.822 ±0.006", close_enough(g1_64.get("s"), 0.822, metric_tol),
           f"N64 s={g1_64.get('s'):.9f}; N32={g1_32.get('s'):.9f}",
           0.822, g1_64.get("s"), metric_tol)
    record("first 32/64 conservation <=1e-7",
           g1_32.get("conservationError", 1) <= 1e-7 and g1_64.get("conservationError", 1) <= 1e-7,
           f"err32={g1_32.get('conservationError'):.3e}, err64={g1_64.get('conservationError'):.3e}")
    record("first backend elapsed <=1500 ms", r1.get("elapsedMs", 1e9) <= 1500,
           f"elapsedMs={r1.get('elapsedMs'):.1f}", 1500, r1.get("elapsedMs"))

    record("continuation rejected", r2.get("accepted") is False and r2.get("status") == "no_feasible_q",
           f"accepted={r2.get('accepted')}, status={r2.get('status')}", False, r2.get("accepted"))
    preserved = (state1.get("E") == state2.get("E") and state1.get("s") == state2.get("s")
                 and state1.get("cMin") == state2.get("cMin"))
    record("rejection preserves c/s/E", preserved,
           f"before E={state1.get('E')} s={state1.get('s')} cMin={state1.get('cMin')}; "
           f"after E={state2.get('E')} s={state2.get('s')} cMin={state2.get('cMin')}")

    record("refill sets s=1 and retains E/c",
           refill.get("state", {}).get("s") == 1.0 and state_refill.get("s") == 1.0
           and state_refill.get("E") == state1.get("E")
           and state_refill.get("cMin") == state1.get("cMin"),
           f"refill s={state_refill.get('s')}, E={state_refill.get('E')}, cMin={state_refill.get('cMin')}")

    record("final accepted", r3.get("accepted") is True,
           f"status={r3.get('status')}", True, r3.get("accepted"))
    record("refill q*=1.05 ±0.02", close_enough(r3.get("qStar"), 1.05, q_tol),
           f"qStar={r3.get('qStar'):.6f}", 1.05, r3.get("qStar"), q_tol)
    record("refill ΔE=0.296 ±0.006", close_enough(g3_64.get("deltaE"), 0.296, metric_tol),
           f"N64 deltaE={g3_64.get('deltaE'):.9f}; N32={g3_32.get('deltaE'):.9f}",
           0.296, g3_64.get("deltaE"), metric_tol)
    record("refill s=0.783 ±0.006", close_enough(g3_64.get("s"), 0.783, metric_tol),
           f"N64 s={g3_64.get('s'):.9f}; N32={g3_32.get('s'):.9f}",
           0.783, g3_64.get("s"), metric_tol)
    record("final cMin >= m", (g3_64.get("cMin") or 0) >= 0.16 - 1e-9,
           f"N64 cMin={g3_64.get('cMin'):.9f}")
    record("final conservation <=1e-7",
           g3_32.get("conservationError", 1) <= 1e-7 and g3_64.get("conservationError", 1) <= 1e-7,
           f"err32={g3_32.get('conservationError'):.3e}, err64={g3_64.get('conservationError'):.3e}")
    record("final backend elapsed <=1500 ms", r3.get("elapsedMs", 1e9) <= 1500,
           f"elapsedMs={r3.get('elapsedMs'):.1f}", 1500, r3.get("elapsedMs"))

    summary = {
        "allPass": all(c["pass"] for c in checks),
        "checks": checks,
        "anchors": {
            "first": {"qStar": r1.get("qStar"), "grid32": g1_32, "grid64": g1_64},
            "continuation": {"accepted": r2.get("accepted"), "status": r2.get("status")},
            "refill": {"qStar": r3.get("qStar"), "grid32": g3_32, "grid64": g3_64},
            "finalState": state3,
        },
    }
    (out_dir / "http-sequence-evidence.json").write_text(
        json.dumps(evidence, ensure_ascii=False, indent=2, sort_keys=True), encoding="utf-8")
    (out_dir / "http-sequence-summary.json").write_text(
        json.dumps(summary, ensure_ascii=False, indent=2, sort_keys=True), encoding="utf-8")
    print(f"\nWrote {out_dir / 'http-sequence-summary.json'}")
    print("HTTP_SEQUENCE_CHECK=" + ("PASS" if summary["allPass"] else "FAIL"))
    return 0 if summary["allPass"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
