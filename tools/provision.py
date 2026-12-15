#!/usr/bin/env python3
"""Set up Chaperone's keys and settings.

Makes a new Ed25519 login key and a random seed, reads this Mac's SSH host
key, and writes config.txt and rng.seed into the app's data folder. Prints
the line to add to ~/.ssh/authorized_keys; it does not add it.

The line it prints limits the key to running the one command, with no
terminal and no forwarding (OpenSSH's "restrict").
"""
import argparse
import base64
import os
import pathlib
import subprocess
import sys
import tempfile


def read_string(buf, at):
    n = int.from_bytes(buf[at:at + 4], "big")
    return buf[at + 4:at + 4 + n], at + 4 + n


def host_key(path):
    kind, b64 = pathlib.Path(path).read_text().split()[:2]
    if kind != "ssh-ed25519":
        sys.exit(f"{path} is not an ssh-ed25519 key")
    blob = base64.b64decode(b64)
    kind2, at = read_string(blob, 0)
    key, _ = read_string(blob, at)
    if kind2 != b"ssh-ed25519" or len(key) != 32:
        sys.exit(f"{path}: unexpected key format")
    return key


def new_login_key(comment):
    """Returns (32-byte seed, public key line) for a fresh Ed25519 key."""
    with tempfile.TemporaryDirectory() as d:
        os.chmod(d, 0o700)
        path = os.path.join(d, "key")
        subprocess.run(["ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-C", comment, "-f", path],
                       check=True)
        pem = pathlib.Path(path).read_text().splitlines()
        public = pathlib.Path(path + ".pub").read_text().strip()
    body = base64.b64decode("".join(l for l in pem if not l.startswith("-----")))
    magic = b"openssh-key-v1\0"
    if not body.startswith(magic):
        sys.exit("ssh-keygen wrote an unexpected key format")
    at = len(magic)
    cipher, at = read_string(body, at)
    _kdf, at = read_string(body, at)
    _kdfopts, at = read_string(body, at)
    if cipher != b"none":
        sys.exit("ssh-keygen encrypted the key")
    at += 4                         # number of keys
    _pub, at = read_string(body, at)
    priv, _ = read_string(body, at)
    p = 8                           # two check integers
    kind, p = read_string(priv, p)
    pub, p = read_string(priv, p)
    secret, p = read_string(priv, p)
    if kind != b"ssh-ed25519" or len(secret) != 64 or secret[32:] != pub:
        sys.exit("unexpected private key layout")
    return secret[:32], public


def main():
    home = pathlib.Path.home()
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--out", required=True, help="the app's data folder to write into")
    ap.add_argument("--host", required=True, help="the Mac's address on your network")
    ap.add_argument("--port", type=int, default=22)
    ap.add_argument("--user", default=os.environ.get("USER"))
    ap.add_argument("--command", default=str(home / ".local/bin/hc") + " connect")
    ap.add_argument("--host-key", default="/etc/ssh/ssh_host_ed25519_key.pub")
    ap.add_argument("--comment", default="chaperone")
    args = ap.parse_args()

    out = pathlib.Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    seed, public = new_login_key(args.comment)
    hk = host_key(args.host_key)

    config = out / "config.txt"
    config.write_text(
        f"host={args.host}\nport={args.port}\nuser={args.user}\ncommand={args.command}\n"
        f"hostkey={hk.hex()}\nkey={seed.hex()}\n")
    (out / "rng.seed").write_bytes(os.urandom(32))
    os.chmod(config, 0o600)

    kind, b64 = public.split()[:2]
    print(f'restrict,command="{args.command}" {kind} {b64} {args.comment}')


if __name__ == "__main__":
    main()
