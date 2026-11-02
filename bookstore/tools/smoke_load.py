"""Bounded read-only smoke/latency probe; no credentials or destructive requests.

Example: python bookstore/tools/smoke_load.py http://127.0.0.1:18080
For HTTPS use a valid certificate; this tool never disables TLS verification.
"""
from __future__ import annotations

import argparse
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
import json
import math
import statistics
import time
from urllib.error import HTTPError, URLError
from urllib.parse import urlparse
from urllib.request import ProxyHandler, Request, build_opener


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("url")
    parser.add_argument("--requests", type=int, default=24)
    parser.add_argument("--concurrency", type=int, default=4)
    parser.add_argument("--host", help="Host header for a local reverse-proxy test")
    args = parser.parse_args()
    parsed = urlparse(args.url)
    if parsed.scheme not in {"http", "https"} or not parsed.hostname or parsed.username or parsed.password:
        parser.error("Provide an HTTP(S) origin without embedded credentials")
    if not 1 <= args.requests <= 100 or not 1 <= args.concurrency <= 8:
        parser.error("Probe is limited to 100 requests and 8 concurrent readers")
    base = args.url.rstrip("/")
    # Only loopback tests bypass the deployment HTTP proxy; remote destinations
    # retain the configured platform proxy and its policy.
    handlers = [ProxyHandler({})] if parsed.hostname in {"localhost", "127.0.0.1", "::1"} else []
    paths = ["/api/v1/health/", "/api/v1/contents/?kind=book&status=published", "/api/v1/tenants/", "/"]

    def request(index: int) -> dict:
        path = paths[index % len(paths)]
        headers = {"User-Agent": "epdiy-bookstore-readonly-smoke/1.0", "Accept": "application/json" if path.startswith("/api/") else "text/html"}
        if args.host:
            headers["Host"] = args.host
        start = time.monotonic()
        try:
            with build_opener(*handlers).open(Request(base + path, headers=headers), timeout=12) as response:
                body = response.read(2 * 1024 * 1024 + 1)
                if response.status != 200 or len(body) > 2 * 1024 * 1024:
                    raise ValueError("unexpected response status/size")
                if path.startswith("/api/"):
                    payload = json.loads(body)
                    if path.endswith("health/"):
                        if payload.get("ok") is not True:
                            raise ValueError("database health is not ready")
                    elif not isinstance(payload.get("results"), list):
                        raise ValueError("API response lacks paginated results")
                elif b'<div id="app"' not in body or b'<script' not in body:
                    raise ValueError("frontend bundle entry is missing")
                return {"path": path, "status": 200, "ms": (time.monotonic() - start) * 1000}
        except (HTTPError, URLError, TimeoutError, ValueError, OSError) as error:
            return {"path": path, "status": getattr(error, "code", "error"), "ms": (time.monotonic() - start) * 1000, "error": str(error)[:160]}

    with ThreadPoolExecutor(max_workers=args.concurrency) as executor:
        results = list(executor.map(request, range(args.requests)))
    milliseconds = sorted(result["ms"] for result in results)
    failed = [result for result in results if result["status"] != 200]
    report = {
        "status": "failed" if failed else "passed",
        "requests": args.requests,
        "concurrency": args.concurrency,
        "response_statuses": dict(Counter(str(result["status"]) for result in results)),
        "latency_ms": {
            "p50": round(statistics.median(milliseconds), 2),
            "p95": round(milliseconds[max(0, math.ceil(len(milliseconds) * 0.95) - 1)], 2),
            "maximum": round(max(milliseconds), 2),
        },
        "failures": failed,
        "scope": "small read-only probe, not a capacity or production-load certification",
    }
    print(json.dumps(report, indent=2, ensure_ascii=False))
    if failed:
        raise SystemExit(1)


if __name__ == "__main__":
    main()
