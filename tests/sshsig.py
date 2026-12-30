"""Linux owner signatures against real ssh-keygen, both directions.

Security keys come from OpenSSH's software authenticator (sk-dummy), so the
touch and PIN flags are exercised without hardware.
"""
import base64
import os
import subprocess as sp
import sys
import tempfile
from pathlib import Path

tool = sys.argv[1]
provider = "/usr/local/lib/sk-dummy.so"
NS = "tgk-owner"


def run(*args, **kw):
    return sp.run(args, capture_output=True, timeout=30, **kw)


def blob_hex(pubfile):
    return base64.b64decode(Path(pubfile).read_text().split()[1]).hex()


def sig_hex(armored):
    lines = [l for l in armored.strip().splitlines() if not l.startswith("-----")]
    return base64.b64decode("".join(lines)).hex()


def verify(key, msgfile, sig):
    return run(tool, "verify", key, msgfile, sig).returncode == 0


with tempfile.TemporaryDirectory() as root:
    d = Path(root)
    msg = d / "msg"
    msg.write_bytes(b"tgk.owner.v1\n" + b"a" * 64 + b"\nroster perm chats 2")
    other = d / "other"
    other.write_bytes(msg.read_bytes() + b"x")
    env = dict(os.environ, SSH_SK_PROVIDER=provider)

    def keygen(name, *opts):
        path = d / name
        r = run("ssh-keygen", "-q", "-N", "", "-f", str(path), *opts, env=env)
        assert r.returncode == 0, r.stderr
        return path

    def sign(path, namespace=NS, data=msg):
        # Sign a file: with no terminal, ssh-keygen reads a PIN from stdin.
        target = d / "to-sign"
        target.write_bytes(data.read_bytes())
        Path(f"{target}.sig").unlink(missing_ok=True)
        r = run("ssh-keygen", "-Y", "sign", "-f", str(path), "-n", namespace,
                str(target), input=b"", env=env)
        assert r.returncode == 0, r.stderr
        return sig_hex(Path(f"{target}.sig").read_text())

    # Ordinary keys: accepted only when pinned as weak.
    for kind in (["-t", "ed25519"], ["-t", "ecdsa", "-b", "256"]):
        k = keygen("plain-" + kind[1], *kind)
        pub, sig = blob_hex(f"{k}.pub"), sign(k)
        assert verify("weak-" + pub, msg, sig), kind
        assert not verify(pub, msg, sig), kind
        assert not verify("uv-" + pub, msg, sig), kind
        assert not verify("weak-" + pub, other, sig), kind
        assert not verify("weak-" + pub, msg, sign(k, "file")), kind
    # Other key types are refused outright.
    rsa = keygen("rsa", "-t", "rsa", "-b", "2048")
    assert not verify("weak-" + blob_hex(f"{rsa}.pub"), msg, sign(rsa))

    # Security keys: touch required by default. Needs OpenSSH's software
    # authenticator, installed in linux/Dockerfile; skipped elsewhere.
    sk_kinds = ("ecdsa-sk", "ed25519-sk") if os.path.exists(provider) else ()
    if not sk_kinds:
        print(f"SKIPPED security-key cases: {provider} not installed (see linux/Dockerfile)")
    for kind in sk_kinds:
        k = keygen("sk-" + kind, "-t", kind, "-w", provider)
        pub, sig = blob_hex(f"{k}.pub"), sign(k)
        assert verify(pub, msg, sig), kind
        assert not verify("weak-" + pub, msg, sig), kind
        assert not verify(pub, other, sig), kind
        # Pinned as uv-, a signature without user verification is refused.
        assert not verify("uv-" + pub, msg, sig), kind
        # A key made without the touch requirement signs without presence.
        lazy = keygen("lazy-" + kind, "-t", kind, "-w", provider, "-O", "no-touch-required")
        assert not verify(blob_hex(f"{lazy}.pub"), msg, sign(lazy)), kind
        # Swapping in another key's signature fails.
        assert not verify(blob_hex(f"{lazy}.pub"), msg, sig), kind
        uv = keygen("uv-" + kind, "-t", kind, "-w", provider, "-O", "verify-required")
        assert verify("uv-" + blob_hex(f"{uv}.pub"), msg, sign(uv)), kind

    # The worker's software signer interoperates with ssh-keygen -Y verify.
    out = run(tool, "sign", str(msg)).stdout.decode().split()
    pub_b64 = base64.b64encode(bytes.fromhex(out[0])).decode()
    (d / "signers").write_text(f'owner namespaces="{NS}" ecdsa-sha2-nistp256 {pub_b64}\n')
    armored = base64.b64encode(bytes.fromhex(out[1])).decode()
    body = "\n".join(armored[i:i + 70] for i in range(0, len(armored), 70))
    (d / "sig").write_text(f"-----BEGIN SSH SIGNATURE-----\n{body}\n-----END SSH SIGNATURE-----\n")
    r = run("ssh-keygen", "-Y", "verify", "-f", str(d / "signers"), "-I", "owner",
            "-n", NS, "-s", str(d / "sig"), input=msg.read_bytes())
    assert r.returncode == 0, r.stderr
    assert verify("weak-" + out[0], msg, out[1])

print("Owner signatures: ssh-keygen keys, security-key touch and PIN flags, interop passed")
