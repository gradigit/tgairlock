"""What differs between macOS and Linux in the tests."""
import subprocess
import sys

MAC = sys.platform == "darwin"
# macOS /tmp is a symlink; tests that reject symlinked paths use the real one.
TMP = "/private/tmp" if MAC else "/tmp"


def add_acl(path):
    """Grant someone else an extra ACL entry, which the worker must refuse."""
    if MAC:
        subprocess.run(["chmod", "+a", "everyone deny writeextattr", str(path)], check=True)
    else:
        subprocess.run(["setfacl", "-m", "u:nobody:r", str(path)], check=True)


def clear_acl(path):
    if MAC:
        subprocess.run(["chmod", "-N", str(path)], check=True)
    else:
        subprocess.run(["setfacl", "-b", str(path)], check=True)
