#!/usr/bin/env python3
"""Read one non-secret deploy setting; never source a dotenv file as shell code."""
import os
from pathlib import Path
import sys

ALLOWED = {"BOOKSTORE_IMAGE", "BOOKSTORE_PORT", "BOOKSTORE_DATA_DIR", "NGINX_PROXY_NETWORK"}


def read_config(path):
    result = {}
    for line in Path(path).read_text().splitlines():
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        key, separator, value = line.partition("=")
        if not separator:
            raise ValueError("invalid dotenv line")
        value = value.strip()
        if len(value) > 1 and value[0] == value[-1] and value[0] in "\"'":
            value = value[1:-1]
        result[key.strip()] = value
    return result


if __name__ == "__main__":
    if len(sys.argv) != 3 or sys.argv[2] not in ALLOWED:
        raise SystemExit("Only deployment paths/image/port may be queried")
    key = sys.argv[2]
    print(os.environ.get(key, read_config(sys.argv[1]).get(key, "")))
