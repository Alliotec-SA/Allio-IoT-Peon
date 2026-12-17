#!/usr/bin/env python3
"""Compute the Diagnostics unlock code for a Peon board.

Usage:
    python tools/service_code.py K1-1.4.1-A4CF12B3C4D5-5F3A9C21

The secrets are read from service_secrets.ini at the repository root (never committed). The
algorithm must match ServiceAccess::expectedCode in src/ServiceAccess.cpp:

    code = first 4 bytes of HMAC-SHA256(secret, challenge), big-endian, mod 10^8, 8 digits
"""
import hashlib
import hmac
import re
import sys
from pathlib import Path

SECRETS_FILE = Path(__file__).resolve().parent.parent / "service_secrets.ini"
CHALLENGE_PATTERN = re.compile(r"^K(\d)-[^-]+-[0-9A-F]{12}-[0-9A-F]{8}$")


def load_secrets(path: Path) -> dict:
    """Map key number to secret, from the -D SERVICE_SECRET_K<n>=\\"...\\" build flags."""
    if not path.exists():
        sys.exit(f"Missing {path}. Copy service_secrets.ini.example and set the secrets.")
    found = re.findall(r'SERVICE_SECRET_K(\d)=\\?"([^"\\]+)\\?"', path.read_text())
    return {int(key): secret for key, secret in found}


def service_code(secret: str, challenge: str) -> str:
    digest = hmac.new(secret.encode(), challenge.encode(), hashlib.sha256).digest()
    return f"{int.from_bytes(digest[:4], 'big') % 100_000_000:08d}"


def main() -> None:
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    challenge = sys.argv[1].strip()
    match = CHALLENGE_PATTERN.match(challenge)
    if not match:
        sys.exit("Not a valid challenge. Copy it exactly as the Diagnostics page shows it.")
    key = int(match.group(1))
    secrets = load_secrets(SECRETS_FILE)
    if key not in secrets:
        sys.exit(f"No secret K{key} in {SECRETS_FILE}.")
    print(service_code(secrets[key], challenge))


if __name__ == "__main__":
    main()
