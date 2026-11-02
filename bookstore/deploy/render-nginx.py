#!/usr/bin/env python3
"""Render a reviewable new vhost. Do not install, overwrite, or reload nginx."""
import argparse
import os
from pathlib import Path
import re

parser = argparse.ArgumentParser()
parser.add_argument("--mode", choices=("preview", "https"), required=True)
parser.add_argument("--hostname", default="book.zjy7.top")
parser.add_argument("--upstream", default="127.0.0.1:18080")
parser.add_argument("--docker-dns", action="store_true")
parser.add_argument("--tls-cert")
parser.add_argument("--tls-key")
parser.add_argument("--output", type=Path, required=True)
args = parser.parse_args()
if not re.fullmatch(r"[A-Za-z0-9](?:[A-Za-z0-9.-]*[A-Za-z0-9])?", args.hostname):
    parser.error("invalid hostname")
if not re.fullmatch(r"[A-Za-z0-9.-]+:[0-9]{1,5}", args.upstream):
    parser.error("upstream must be a DNS/IPv4 name and port")
if not 1 <= int(args.upstream.rsplit(":", 1)[1]) <= 65535:
    parser.error("invalid upstream port")
if args.mode == "https":
    for value in (args.tls_cert, args.tls_key):
        if not value or not value.startswith("/") or re.search(r"[\s;{}$]", value):
            parser.error("explicit absolute certificate/key paths are required")
template = Path(__file__).parent / "nginx" / f"bookstore.{args.mode}.conf.in"
text = template.read_text()
replacements = {
    "HOSTNAME": args.hostname,
    "TLS_CERT": args.tls_cert or "",
    "TLS_KEY": args.tls_key or "",
    "RESOLVER": "resolver 127.0.0.11 valid=10s;" if args.docker_dns else "",
    "PROXY_PASS": (f"set $bookstore_upstream http://{args.upstream};\n        proxy_pass $bookstore_upstream;"
                   if args.docker_dns else f"proxy_pass http://{args.upstream};"),
}
for key, value in replacements.items():
    text = text.replace(f"@{key}@", value)
descriptor = os.open(args.output, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o644)
with os.fdopen(descriptor, "w") as output:
    output.write(text)
print(f"Rendered new vhost for review: {args.output}; no nginx files or processes changed")
