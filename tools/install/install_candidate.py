#!/usr/bin/env python3
"""Check one DEPLOYMENT-CANDIDATE.json and, only when told so, put its vendor.img on the tablet.

The operator names the candidate file. Nothing here looks for a newest run or artifact, and no other
artifact is used if the named one is gone. Every missing, unclear or different answer stops the tool.

Without --apply this is a preflight: it reads GitHub, downloads into a new directory on this PC and
does not contact the tablet. With --apply it also needs --confirm-vendor-sha256, --confirm-target and
a typed answer. It then replaces android/vendor.img on W737_A16 through Debian, after a backup. It
never formats, never writes /boot/efi, never sets the GRUB one-shot and never reboots.

Usually started through install-phase2a-android.ps1. See docs/DEPLOYMENT_CANDIDATE.md.
"""

import argparse
import hashlib
import json
import os
import pathlib
import re
import shutil
import subprocess
import sys
import time
import types
import zipfile

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/ci"))
import canonical_vendor as cv  # noqa: E402
from canonical_vendor import CheckError, require  # noqa: E402

REPO = "ZachNor/w737-native-android"
TARGET = "W737_A16"
STAGE_SCRIPT = pathlib.Path(__file__).resolve().parent / "stage-vendor-img.sh"

# Written by cmd_candidate() in tools/ci/canonical_vendor.py
CANDIDATE_KEYS = {
    "schema", "created", "commit", "branch", "vendor_image_run_id", "qemu_run_id", "lint_run_id", "artifact",
    "thirdparty", "aidl_layer", "gralloc_handle", "qemu", "scope", "limits",
}  # fmt: skip
ARTIFACT_KEYS = {"id", "name", "zip_sha256", "vendor_img_sha256"}


def is_id(value):
    return type(value) is int and value > 0


def load_candidate(path):
    """The candidate file, checked by itself. Returns (content, bytes)."""
    raw = pathlib.Path(path).read_bytes()
    c = json.loads(raw)
    require(isinstance(c, dict) and c.get("schema") == 1, "not a DEPLOYMENT-CANDIDATE.json of schema 1")
    require(set(c) == CANDIDATE_KEYS, f"candidate fields differ: {sorted(set(c) ^ CANDIDATE_KEYS)}")
    artifact, qemu, scope = c["artifact"], c["qemu"], c["scope"]
    require(set(artifact) == ARTIFACT_KEYS, f"artifact fields differ: {sorted(set(artifact) ^ ARTIFACT_KEYS)}")
    require(re.fullmatch(r"[0-9a-f]{40}", str(c["commit"])), "candidate: no full commit SHA")
    require(c["branch"] == cv.BRANCH, f"candidate: branch is {c['branch']!r}, not {cv.BRANCH}")
    for name in ("vendor_image_run_id", "qemu_run_id", "lint_run_id"):
        require(is_id(c[name]), f"candidate: {name} is not a run ID")
    require(is_id(artifact["id"]), "candidate: no artifact ID")
    require(artifact["name"] == cv.ARTIFACT_PREFIX + c["commit"], f"candidate: artifact name {artifact['name']!r}")
    for name in ("zip_sha256", "vendor_img_sha256"):
        require(cv.is_sha256(artifact[name]), f"candidate: no {name}")
    require(c["qemu_run_id"] == c["vendor_image_run_id"], "candidate: QEMU ran in another run than the build")
    require(qemu.get("result") == "PASS", f"candidate: QEMU result is {qemu.get('result')!r}")
    require(qemu.get("artifact_id") == str(artifact["id"]), "candidate: QEMU tested another artifact")
    require(qemu.get("tested_vendor_img_sha256") == artifact["vendor_img_sha256"], "candidate: QEMU tested another vendor.img")
    for name in ("artifact_integrity", "host_and_qemu_source_level_tests"):
        require(scope.get(name) == "PASS", f"candidate: {name} is {scope.get(name)!r}")
    require(c["gralloc_handle"]["source_commit"] == c["commit"], "candidate: gralloc binaries of another commit")
    require(len(c["gralloc_handle"]["binaries"]) == cv.HANDLE_BINARIES, "candidate: wrong number of gralloc binaries")
    return c, raw


def check_run(api, run_id, workflow, commit, attempt=None):
    run = api.get(f"actions/runs/{run_id}")
    require(run is not None, f"run {run_id} does not exist in {REPO}")
    require(run["id"] == run_id, "another run was returned")
    expected = {
        "path": f".github/workflows/{workflow}",
        "event": "push",
        "head_branch": cv.BRANCH,
        "head_sha": commit,
        "status": "completed",
        "conclusion": "success",
    }
    for key, value in expected.items():
        got = run[key].split("@")[0] if key == "path" else run[key]
        require(got == value, f"run {run_id}: {key} is {got!r}, expected {value!r}")
    for key in ("repository", "head_repository"):
        require(run[key]["full_name"] == REPO, f"run {run_id}: {key} is {run[key]['full_name']!r}")
    if attempt is not None:
        require(run["run_attempt"] == attempt, f"run {run_id}: attempt {run['run_attempt']}, expected {attempt}")


def raw_image_sha256(path):
    """SHA-256 of the decompressed image. The image is not written to disk."""
    digest = hashlib.sha256()
    try:
        from compression import zstd  # Python 3.14
    except ImportError:
        tool = shutil.which("zstd")
        require(tool is not None, "cannot decompress: needs Python 3.14 or the zstd program")
        with subprocess.Popen([tool, "-dcq", "--", str(path)], stdout=subprocess.PIPE) as process:
            for block in iter(lambda: process.stdout.read(1 << 20), b""):
                digest.update(block)
        require(process.returncode == 0, f"zstd failed on {path}")
        return digest.hexdigest()
    try:
        with zstd.open(path, "rb") as f:
            for block in iter(lambda: f.read(1 << 20), b""):
                digest.update(block)
    except (zstd.ZstdError, EOFError) as e:
        raise CheckError(f"cannot decompress {path}: {e}") from e
    return digest.hexdigest()


def verify(api, candidate_path, work_dir):
    """All checks. Returns (candidate, directory with the verified artifact)."""
    c, raw = load_candidate(candidate_path)
    artifact, commit = c["artifact"], c["commit"]
    # What canonical_vendor.py calls a run: here the one that the operator's file names, not the newest.
    build = types.SimpleNamespace(repo=REPO, sha=commit, run_id=c["vendor_image_run_id"])

    # A repeated Vendor Image run is not trusted, whatever its result. Lint may be repeated.
    check_run(api, c["vendor_image_run_id"], cv.VENDOR_WORKFLOW, commit, attempt=1)
    check_run(api, c["lint_run_id"], cv.LINT_WORKFLOW, commit)
    lint = cv.newest_lint_run(api, build)
    require(lint is not None and lint["id"] == c["lint_run_id"], "a newer lint run exists for this commit")

    built = cv.read_tag(api, cv.BUILT_TAG + commit, commit)
    expected = {
        "artifact_digest": artifact["zip_sha256"],
        "artifact_id": artifact["id"],
        "commit": commit,
        "run_id": c["vendor_image_run_id"],
        "state": "BUILT",
        "vendor_img_sha256": artifact["vendor_img_sha256"],
    }
    require(built == expected, f"the ledger tag names another build: {built}")

    vendors = api.get_all(f"actions/artifacts?name={cv.ARTIFACT_PREFIX}{commit}", "artifacts")
    require([a["id"] for a in vendors] == [artifact["id"]], f"vendor artifacts of this commit: {[a['id'] for a in vendors]}")
    candidates = api.get_all(f"actions/artifacts?name={cv.CANDIDATE_PREFIX}{commit}", "artifacts")
    require(len(candidates) == 1, f"{len(candidates)} deployment candidates for this commit, expected exactly one")

    # The operator's file must be the one that CI made in the same run.
    work_dir = pathlib.Path(work_dir)
    published = cv.check_artifact(api, build, candidates[0]["id"], candidates[0]["digest"])
    cv.fetch_artifact(api, build, published["id"], published["digest"], str(work_dir / "candidate"))
    copy = work_dir / "candidate/DEPLOYMENT-CANDIDATE.json"
    require(copy.is_file(), "the candidate artifact has no DEPLOYMENT-CANDIDATE.json")
    require(copy.read_bytes() == raw, "this candidate file is not the one that CI published")

    target = work_dir / "vendor"
    cv.fetch_artifact(api, build, artifact["id"], artifact["zip_sha256"], str(target))
    cv.check_sums(target)
    require(
        (target / "vendor.img.sha256").read_text(encoding="utf-8") == f"{artifact['vendor_img_sha256']}  vendor.img\n",
        "vendor.img.sha256 differs from the candidate",
    )
    provenance = cv.load_provenance(target, build)
    for key in ("thirdparty", "aidl_layer", "gralloc_handle"):
        require(provenance[key] == c[key], f"provenance and candidate differ in {key}")
    digest = raw_image_sha256(target / "vendor.img.zst")
    require(digest == artifact["vendor_img_sha256"], f"vendor.img has SHA-256 {digest}, not the one of the candidate")
    return c, target


def print_table(c, directory):
    rows = [
        ("Repository, branch", f"{REPO}, {c['branch']}"),
        ("Commit", c["commit"]),
        ("Vendor Image + QEMU run", f"{c['vendor_image_run_id']} (success)"),
        ("Lint run", f"{c['lint_run_id']} (success, newest)"),
        ("Artifact ID", c["artifact"]["id"]),
        ("ZIP SHA-256", c["artifact"]["zip_sha256"]),
        ("vendor.img SHA-256", c["artifact"]["vendor_img_sha256"]),
        ("QEMU", f"PASS, kernel {c['qemu']['kernel_release']}"),
        *((f"Scope: {name}", state) for name, state in sorted(c["scope"].items())),
        ("Verified files", directory),
    ]
    width = max(len(name) for name, _ in rows)
    print("\n=== DEPLOYMENT CANDIDATE, all checks passed ===")
    for name, value in rows:
        print(f"  {name:<{width}}  {value}")
    print()


def check_write_flags(args):
    """Before any work: a write needs all of its flags, and the flags mean nothing without --apply."""
    given = [args.confirm_vendor_sha256 is not None, args.confirm_target is not None]
    if not args.apply:
        require(not any(given), "--confirm-... was given without --apply")
        return
    require(all(given), "--apply also needs --confirm-vendor-sha256 and --confirm-target")
    require(args.confirm_target == TARGET, f"--confirm-target must be {TARGET}")
    require(cv.is_sha256(args.confirm_vendor_sha256), "--confirm-vendor-sha256 must be the full SHA-256 of vendor.img")


def stage_on_tablet(c, directory, host, run=subprocess.run):
    """The only place that contacts the tablet."""
    require(re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._-]*", host), f"bad host name {host!r}")
    image = directory / "vendor.img.zst"
    remote = f"/var/tmp/w737-candidate-{c['commit']}.img.zst"
    options = ["-o", "BatchMode=yes", "-o", "ConnectTimeout=10"]
    run(["scp", *options, str(image), f"{host}:{remote}"], check=True)
    arguments = [c["commit"], cv.sha256_file(image), c["artifact"]["vendor_img_sha256"], remote]
    script = STAGE_SCRIPT.read_bytes().replace(b"\r\n", b"\n")
    run(["ssh", *options, host, "sudo", "bash", "-s", "--", *arguments], input=script, check=True)


def github_token():
    if os.environ.get("GH_TOKEN"):
        return os.environ["GH_TOKEN"]
    result = subprocess.run(["gh", "auth", "token"], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
    require(result.returncode == 0 and result.stdout.strip(), "no GitHub login (gh auth login)")
    return result.stdout.strip()


def main(argv=None, api=None, ask=input, stage=stage_on_tablet):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--candidate", required=True, help="path of the DEPLOYMENT-CANDIDATE.json to use")
    parser.add_argument("--work-dir", help="new directory for the downloads (default: below out/install)")
    parser.add_argument("--apply", action="store_true", help="write vendor.img to the tablet")
    parser.add_argument("--confirm-vendor-sha256", help="with --apply: full SHA-256 of vendor.img")
    parser.add_argument("--confirm-target", help=f"with --apply: {TARGET}")
    parser.add_argument("--host", default="w737", help="SSH name of the tablet's Debian")
    args = parser.parse_args(argv)
    try:
        check_write_flags(args)
        c, _ = load_candidate(args.candidate)
        if args.apply:
            require(args.confirm_vendor_sha256 == c["artifact"]["vendor_img_sha256"], "--confirm-vendor-sha256 is not this candidate")
        name = f"candidate-{c['commit'][:7]}-{time.strftime('%Y%m%d-%H%M%S')}"
        work_dir = pathlib.Path(args.work_dir) if args.work_dir else ROOT / "out/install" / name
        work_dir.mkdir(parents=True)  # never an existing one
        c, directory = verify(api or cv.Api(REPO, github_token()), args.candidate, work_dir)
        print_table(c, directory)
        if not args.apply:
            print("PREFLIGHT PASS. The tablet was not contacted and nothing was written to it.")
            return 0
        phrase = f"WRITE {c['artifact']['vendor_img_sha256'][:12]} TO {TARGET}"
        print(f"This replaces android/vendor.img on {TARGET} of {args.host}, after a backup in /root.")
        try:
            answer = ask(f"Type exactly '{phrase}' to go on: ")
        except EOFError:
            answer = ""
        require(answer == phrase, "not confirmed")
        stage(c, directory, args.host)
        print("vendor.img is in place. The GRUB one-shot was not set and nothing was rebooted.")
        return 0
    except (CheckError, KeyError, TypeError, AttributeError, ValueError, OSError, zipfile.BadZipFile) as e:
        print(f"REFUSED: {type(e).__name__}: {e}", file=sys.stderr)
    except subprocess.CalledProcessError as e:
        print(f"FAILED on the tablet, look at the output above: exit {e.returncode}", file=sys.stderr)
    return 1


if __name__ == "__main__":
    sys.exit(main())
