"""Versioned, append-only local records for the Windows OFX build."""
import argparse
import datetime as dt
import hashlib
import importlib.metadata
import json
import os
from pathlib import Path
import platform
import re
import shutil
import subprocess as sp
import sys

ROOT = Path(__file__).resolve().parent
WIN = ROOT / "build/MaxineVFG.ofx.bundle/Contents/Win64"
PLUGIN = WIN / "MaxineVFG.ofx"


def now():
    return dt.datetime.now(dt.timezone.utc)


def sha(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest() if hasattr(hashlib, "file_digest") else hashlib.sha256(stream.read()).hexdigest()


def version():
    text = (ROOT / "MaxineVFGPlugin.cpp").read_text(encoding="utf8")
    return ".".join(re.search(r"#define\s+kPluginVersion" + part + r"\s+(\d+)", text)[1]
                    for part in ("Major", "Minor"))


def git(*args):
    return sp.check_output(["git", *args], cwd=ROOT, text=True).strip()


def snapshot():
    try:
        return dict(commit=git("rev-parse", "HEAD"), changes=git("status", "--porcelain", "--untracked-files=all"))
    except (OSError, sp.CalledProcessError):
        return dict(commit=None, changes="Git unavailable")


def diagnostics(folder, v):
    # Never assign unversioned or other releases' records to this build.
    trace = Path(os.environ["LOCALAPPDATA"]) / "MaxineVFG-trace.log"
    count = 0
    with (folder / "diagnostics.log").open("wb") as out:
        for f in (trace.with_suffix(".log.previous"), trace):
            if f.exists():
                for line in f.read_bytes().splitlines():
                    if ("version=" + v).encode() in line.split():
                        out.write(line + b"\n")
                        count += 1
    return count


def main():
    parser = argparse.ArgumentParser()
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--release", action="store_true")
    mode.add_argument("--capture", action="store_true", help="Archive version-matched Resolve traces only")
    args = parser.parse_args()
    v = version()
    stamp = now().strftime("%Y%m%dT%H%M%S.%fZ")
    folder = ROOT / "logs" / ("v" + v) / stamp
    folder.mkdir(parents=True)
    print("Record:", folder, flush=True)
    (folder/"observations.md").write_text(
        "# Resolve validation (unverified)\n\n"
        "- Clip, trim and rates\n- Settings and cache state\n- Playback, seek and export results\n"
        "- Regressions and issue references\n- Reviewer and date\n", encoding="utf8")
    source = snapshot()
    data = dict(version=v, started=now().isoformat(), source=source,
                operation="capture" if args.capture else "release" if args.release else "build",
                python=platform.python_version(), status="started", tests="not run",
                resolve_validation="unverified", diagnostics_scope="version only, may predate build")
    manifest = folder / "manifest.json"

    def save():
        tmp = manifest.with_suffix(".tmp")
        tmp.write_text(json.dumps(data, indent=2) + "\n", encoding="utf8")
        tmp.replace(manifest)

    save()
    try:
        data["trace_records"] = diagnostics(folder, v)
        if args.capture:
            data["status"] = "captured"
            return 0
        tag = "ofx-v" + v
        if args.release and (source["changes"] or git("tag", "--list", tag)):
            raise RuntimeError("Release requires a clean checkout and an unused tag " + tag)
        try:
            data["nvvfx"] = importlib.metadata.version("nvidia-vfx")
        except importlib.metadata.PackageNotFoundError:
            data["nvvfx"] = "unknown"
        data["inputs"] = {p.name: sha(p) for p in ROOT.iterdir() if p.suffix in (".cpp",".cu",".h",".cmd",".py")}
        testing = False
        with (folder/"build.log").open("w",encoding="utf8") as log, (folder/"tests.log").open("w",encoding="utf8") as tests:
            with sp.Popen(["cmd.exe","/d","/c","BuildCore.cmd"], cwd=ROOT, stdout=sp.PIPE,
                          stderr=sp.STDOUT, text=True, errors="replace") as proc:
                for line in proc.stdout:
                    print(line, end="", flush=True)
                    log.write(line)
                    if line.startswith("TEST_BEGIN"):
                        testing = True
                        data["tests"] = "incomplete"
                    elif line.startswith("TEST_PASS"):
                        testing = False
                        data["tests"] = "passed"
                    elif testing:
                        tests.write(line)
                    elif "Compiler Version" in line or "Cuda compilation tools" in line or line.startswith("OFX_ROOT="):
                        data.setdefault("toolchain", []).append(line.strip())
            data["exit_code"] = proc.returncode
        if proc.returncode or data["tests"] != "passed":
            data["status"] = "failed"
            if testing:
                data["tests"] = "failed"
            return proc.returncode or 1
        data["runtime"] = {p.name:sha(p) for p in (WIN/"nvvfx_libs").glob("*.dll")}
        data["sha256"] = sha(PLUGIN)
        shutil.copy2(PLUGIN, folder/PLUGIN.name)
        if sha(folder/PLUGIN.name) != data["sha256"]:
            raise RuntimeError("Archive verification failed")
        if args.release:
            if snapshot() != source:
                raise RuntimeError("Checkout changed during release")
            git("tag","-a",tag,source["commit"],"-m","Maxine VFG " + v + " SHA256 " + data["sha256"])
            data["tag"] = tag
        data["status"] = "passed"
        return 0
    except BaseException as exc:
        data.update(status="failed", error=str(exc))
        raise
    finally:
        data["finished"] = now().isoformat()
        save()


if __name__ == "__main__":
    sys.exit(main())
