#!/usr/bin/env python3
"""Generate a one-time private bootstrap file; never print the password."""
import argparse
import getpass
import os
from pathlib import Path
import re
import secrets

parser = argparse.ArgumentParser()
parser.add_argument("--output", type=Path, required=True)
parser.add_argument("--username", default="bookstore-admin")
parser.add_argument("--email", default="")
parser.add_argument("--prompt-password", action="store_true")
args = parser.parse_args()
if not re.fullmatch(r"[A-Za-z0-9_.@+-]{1,150}", args.username):
    parser.error("invalid username")
password = getpass.getpass("管理员密码（不显示）: ") if args.prompt_password else secrets.token_urlsafe(24)
if len(password) < 12 or any(c in password + args.email for c in "\r\n"):
    parser.error("password must contain at least 12 characters and no newlines")
descriptor = os.open(args.output, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
with os.fdopen(descriptor, "w") as output:
    output.write(f"BOOKSTORE_ADMIN_USERNAME={args.username}\nBOOKSTORE_ADMIN_PASSWORD={password}\nBOOKSTORE_ADMIN_EMAIL={args.email}\n")
print(f"Created private admin bootstrap file: {args.output}; password was not printed")
