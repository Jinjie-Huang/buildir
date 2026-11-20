#!/usr/bin/env python3
"""Force two self-builds and compare final artifacts under a fixed toolchain."""

import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys


def main():
    root = Path(__file__).resolve().parents[2]
    binary = root / "build/bin/buildir"
    environment = dict(os.environ, ZERO_AR_DATE="1")
    snapshots = []
    for stage in (2, 3):
        print(f"[SELF HOST] Building stage {stage}", flush=True)
        subprocess.run([str(binary), "build", "buildir", "--force"],
                       cwd=root, env=environment, check=True)
        graph = json.loads(subprocess.check_output(
            [str(binary), "graph", "buildir", "--format", "json"],
            cwd=root, env=environment, text=True))
        artifacts = [Path(target["output"]) for target in graph["targets"]
                     if target["output"]]
        snapshots.append({
            str(p.relative_to(root)): hashlib.sha256(p.read_bytes()).hexdigest()
            for p in artifacts
        })
    if snapshots[0] != snapshots[1]:
        for name in snapshots[0]:
            if snapshots[0][name] != snapshots[1][name]:
                print(f"Non-convergent artifact: {name}", file=sys.stderr)
        return 1
    print("Stage 2 and stage 3 final artifacts are byte-identical.")
    subprocess.run([str(binary), "build", "buildir"], cwd=root,
                   env=environment, check=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
