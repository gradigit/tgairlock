"""Emit compile-time requirements for explicitly selected local worker builds."""
from pathlib import Path
import argparse
import re
import subprocess
import sys

modes = {"tgairlockd": "simulation", "td_daemon_fixture": "simulation",
         "td_reader": "reader", "td_pilot": "pilot"}
parser = argparse.ArgumentParser()
parser.add_argument("--output", type=Path)
parser.add_argument("workers", nargs="+")
args = parser.parse_args()
pins = {}
for item in args.workers:
    mode = modes[Path(item).name]
    subprocess.run(["/usr/bin/codesign", "--verify", "--strict", item], check=True)
    info = subprocess.run(["/usr/bin/codesign", "-dvvv", item], capture_output=True,
                          check=True, text=True)
    digest = re.search(r"^CDHash=([a-f0-9]{40})$", info.stderr, re.MULTILINE)
    if not digest:
        raise SystemExit("No supported worker code hash")
    pins.setdefault(mode, set()).add(digest[1])
if args.output:
    sys.stdout = args.output.open("x")
print("enum WorkerPins { static let requirements: [String:String] = [")
for mode, hashes in pins.items():
    expression = " or ".join(f'cdhash H"{value}"' for value in sorted(hashes))
    print(f'    "--attach-{mode}": #"{expression}"#,')
print("] }")
