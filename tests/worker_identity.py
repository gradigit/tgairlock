"""Derive the expected hash from a trusted QA build before starting a client."""
import re
import subprocess

from platform_support import MAC


def worker_pin(worker):
    if not MAC:
        return []  # Linux: the worker is identified by its UID only
    subprocess.run(["/usr/bin/codesign","--verify","--strict",worker],check=True,timeout=5)
    info = subprocess.run(["/usr/bin/codesign","-dvvv",worker],capture_output=True,
                          check=True,text=True,timeout=5)
    digest = re.search(r"^CDHash=([a-f0-9]{40})$", info.stderr, re.MULTILINE)
    if not digest:
        raise RuntimeError("Missing test worker identity")
    return ["--worker-cdhash",digest[1]]
