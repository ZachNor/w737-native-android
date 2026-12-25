#!/usr/bin/env python3
"""One commit, one vendor.img: the checks behind .github/workflows/vendor-phase2a.yml.

Every check fails closed: an answer that is missing, unclear or not from this run is an error, and
nothing is built or uploaded as a replacement.

Ledger (annotated tags, created through the API, never moved):
  ci/vendor-claim/<commit>  made before the build; says which run may build this commit
  ci/vendor-built/<commit>  made after the upload; says which artifact is the canonical one
Creating a ref is atomic on GitHub, so two runs cannot both get the claim. A tag can still be moved
or deleted by somebody with write access unless a tag ruleset forbids it. For that reason the guard
also looks at the artifacts and at the other runs of the commit.

Standard library only. Needs GH_TOKEN and the GITHUB_* variables of a workflow run.
"""

import argparse
import datetime
import hashlib
import json
import os
import re
import sys
import time
import urllib.error
import urllib.parse
import urllib.request
import zipfile

BRANCH = "phase2a-alpha"
VENDOR_WORKFLOW = "vendor-phase2a.yml"
LINT_WORKFLOW = "lint.yml"
CLAIM_TAG = "ci/vendor-claim/"
BUILT_TAG = "ci/vendor-built/"
ARTIFACT_PREFIX = "w737-vendor-phase2a-"
CANDIDATE_PREFIX = "w737-deployment-candidate-"
LINT_TIMEOUT_S = 600
LOCK_FILE = "vendor-thirdparty.lock"
HANDLE_BINARIES = 7


class CheckError(Exception):
    """A check did not pass, or its answer is unknown."""


def require(condition, message):
    if not condition:
        raise CheckError(message)


def sha256_file(path):
    digest = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def is_sha256(text):
    return re.fullmatch(r"[0-9a-f]{64}", text or "") is not None


def plain_digest(text):
    """GitHub writes the digest with and without the prefix."""
    text = (text or "").removeprefix("sha256:")
    require(is_sha256(text), f"not a SHA-256 digest: {text!r}")
    return text


def write_output(**values):
    with open(os.environ["GITHUB_OUTPUT"], "a", encoding="utf-8") as f:
        for key, value in values.items():
            require("\n" not in str(value), f"output {key} has more than one line")
            f.write(f"{key}={value}\n")


# --- GitHub API ---------------------------------------------------------------------------------


class Api:
    def __init__(self, repo, token, url="https://api.github.com"):
        self.base = f"{url}/repos/{repo}/"
        self.token = token

    def request(self, method, path, body=None):
        data = None if body is None else json.dumps(body).encode()
        req = urllib.request.Request(self.base + path, data=data, method=method)
        req.add_header("Accept", "application/vnd.github+json")
        req.add_header("X-GitHub-Api-Version", "2022-11-28")
        # Not sent again after a redirect: artifact downloads lead to another host.
        req.add_unredirected_header("Authorization", f"Bearer {self.token}")
        return urllib.request.urlopen(req, timeout=60)

    def get(self, path):
        """The JSON answer, or None for 404. Only reading is repeated after an error."""
        for attempt in range(4):
            try:
                with self.request("GET", path) as answer:
                    return json.load(answer)
            except urllib.error.HTTPError as e:
                if e.code == 404:
                    return None
                if e.code < 500 and e.code != 429:
                    raise CheckError(f"GET {path}: HTTP {e.code}") from e
                error = e
            except (urllib.error.URLError, TimeoutError, ConnectionError, ValueError) as e:
                error = e
            time.sleep(2**attempt)
        raise CheckError(f"GET {path}: {error}")

    def get_all(self, path, key):
        """All entries of a list that fits one page. A longer list is an error, not a partial answer."""
        answer = self.get(path + ("&" if "?" in path else "?") + "per_page=100")
        require(answer is not None and key in answer, f"GET {path}: no list")
        require(answer["total_count"] == len(answer[key]), f"GET {path}: incomplete list")
        return answer[key]

    def post(self, path, body):
        """(status, answer). Not repeated: after a lost answer the state is unknown."""
        try:
            with self.request("POST", path, body) as answer:
                return answer.status, json.load(answer)
        except urllib.error.HTTPError as e:
            return e.code, None
        except (urllib.error.URLError, TimeoutError, ConnectionError, ValueError) as e:
            raise CheckError(f"POST {path}: {e}; state unknown") from e

    def delete(self, path):
        with self.request("DELETE", path) as answer:
            return answer.status

    def download(self, path, target):
        for attempt in range(3):
            try:
                with self.request("GET", path) as answer, open(target, "wb") as f:
                    for block in iter(lambda: answer.read(1 << 20), b""):
                        f.write(block)
                return
            except (urllib.error.URLError, TimeoutError, ConnectionError) as e:
                error = e
                time.sleep(2**attempt)
        raise CheckError(f"download {path}: {error}")


class Run:
    """The workflow run that this process belongs to."""

    def __init__(self, env=os.environ):
        self.repo = env["GITHUB_REPOSITORY"]
        self.sha = env["GITHUB_SHA"]
        self.run_id = int(env["GITHUB_RUN_ID"])
        self.attempt = int(env["GITHUB_RUN_ATTEMPT"])
        self.event = env["GITHUB_EVENT_NAME"]
        self.ref = env["GITHUB_REF"]
        require(re.fullmatch(r"[0-9a-f]{40}", self.sha), "GITHUB_SHA is not a commit")

    def require_canonical(self):
        require(
            self.event == "push" and self.ref == f"refs/heads/{BRANCH}",
            f"canonical builds come only from a push to {BRANCH}, not from {self.event} on {self.ref}",
        )


# --- ledger -------------------------------------------------------------------------------------


def read_tag(api, name, commit):
    """The JSON message of an annotated tag on `commit`, or None if there is no such tag."""
    ref = api.get(f"git/ref/tags/{name}")
    if ref is None:
        return None
    require(isinstance(ref, dict) and ref.get("ref") == f"refs/tags/{name}", f"tag {name}: unexpected answer")
    require(ref["object"]["type"] == "tag", f"tag {name} was not made by this tool")
    tag = api.get(f"git/tags/{ref['object']['sha']}")
    require(tag is not None, f"tag {name}: no tag object")
    require(tag["object"]["type"] == "commit" and tag["object"]["sha"] == commit, f"tag {name} is on another commit")
    try:
        return json.loads(tag["message"])
    except ValueError as e:
        raise CheckError(f"tag {name}: no JSON message") from e


def create_tag(api, name, commit, record):
    """True if this call made the tag, False if the name is taken."""
    message = json.dumps(record, sort_keys=True)
    status, tag = api.post("git/tags", {"tag": name, "message": message, "object": commit, "type": "commit"})
    require(status == 201, f"tag object {name}: HTTP {status}")
    status, _ = api.post("git/refs", {"ref": f"refs/tags/{name}", "sha": tag["sha"]})
    if status == 422:
        return False
    require(status == 201, f"ref {name}: HTTP {status}")
    require(read_tag(api, name, commit) == record, f"tag {name} reads back differently")
    return True


def claim_record(run):
    return {"commit": run.sha, "run_id": run.run_id, "run_attempt": run.attempt, "state": "CLAIMED"}


def check_history(api, run):
    """Nothing in the past of this commit may point to another canonical build."""
    require(run.attempt == 1, "vendor.img is built only in the first attempt of a run; push a new commit")
    require(read_tag(api, BUILT_TAG + run.sha, run.sha) is None, "this commit already has a BUILT record")
    name = urllib.parse.quote(ARTIFACT_PREFIX + run.sha)
    old = api.get_all(f"actions/artifacts?name={name}", "artifacts")  # expired ones are listed too
    require(not old, f"this commit already has artifact(s) {[a['id'] for a in old]}")
    runs = api.get_all(f"actions/workflows/{VENDOR_WORKFLOW}/runs?head_sha={run.sha}", "workflow_runs")
    others = [r["id"] for r in runs if r["id"] != run.run_id]
    require(not others, f"other Vendor Image run(s) of this commit: {others}")


def cmd_claim(api, run, _args):
    run.require_canonical()
    check_history(api, run)
    require(create_tag(api, CLAIM_TAG + run.sha, run.sha, claim_record(run)), "this commit is already claimed")
    print(f"claimed {run.sha} for run {run.run_id}")


def cmd_guard(api, run, _args):
    run.require_canonical()
    check_history(api, run)
    claim = read_tag(api, CLAIM_TAG + run.sha, run.sha)
    require(claim == claim_record(run), f"the claim is not from this run: {claim}")
    print(f"guard: run {run.run_id} may build and upload {run.sha}")


def check_artifact(api, run, artifact_id, digest):
    """The artifact with this ID belongs to this run and commit and has this digest."""
    require(re.fullmatch(r"[1-9][0-9]*", str(artifact_id)), f"not an artifact ID: {artifact_id!r}")
    artifact = api.get(f"actions/artifacts/{artifact_id}")
    require(artifact is not None, f"artifact {artifact_id} does not exist")
    require(artifact["id"] == int(artifact_id), "another artifact was returned")
    require(not artifact["expired"], f"artifact {artifact_id} has expired")
    require(artifact["workflow_run"]["id"] == run.run_id, f"artifact {artifact_id} is from another run")
    require(artifact["workflow_run"]["head_sha"] == run.sha, f"artifact {artifact_id} is from another commit")
    require(plain_digest(artifact["digest"]) == plain_digest(digest), f"artifact {artifact_id}: other ZIP digest")
    return artifact


def cmd_record_built(api, run, args):
    run.require_canonical()
    artifact = check_artifact(api, run, args.artifact_id, args.artifact_digest)
    require(artifact["name"] == ARTIFACT_PREFIX + run.sha, f"unexpected artifact name {artifact['name']}")
    require(is_sha256(args.vendor_img_sha256), "no SHA-256 of vendor.img")
    claim = read_tag(api, CLAIM_TAG + run.sha, run.sha)
    require(claim is not None and claim["run_id"] == run.run_id, "the claim is not from this run")
    record = {
        "artifact_digest": plain_digest(args.artifact_digest),
        "artifact_id": int(args.artifact_id),
        "commit": run.sha,
        "run_id": run.run_id,
        "state": "BUILT",
        "vendor_img_sha256": args.vendor_img_sha256,
    }
    if not create_tag(api, BUILT_TAG + run.sha, run.sha, record):
        # A repeated ledger job is fine, another record is not.
        require(read_tag(api, BUILT_TAG + run.sha, run.sha) == record, "another BUILT record exists")
    print(f"BUILT {json.dumps(record, sort_keys=True)}")


# --- artifact -----------------------------------------------------------------------------------


def check_sums(directory):
    """Every file is listed in SHA256SUMS and matches."""
    listed = {}
    with open(os.path.join(directory, "SHA256SUMS"), encoding="utf-8") as f:
        for line in f:
            digest, name = line.rstrip("\n").split("  ", 1)
            require(is_sha256(digest) and name not in listed and "/" not in name, f"SHA256SUMS: bad line {line!r}")
            listed[name] = digest
    present = set(os.listdir(directory)) - {"SHA256SUMS"}
    require(present == set(listed), f"SHA256SUMS does not match the files: {sorted(present ^ set(listed))}")
    for name, digest in listed.items():
        require(sha256_file(os.path.join(directory, name)) == digest, f"{name}: SHA-256 mismatch")
    return listed


def fetch_artifact(api, run, artifact_id, digest, target):
    check_artifact(api, run, artifact_id, digest)
    archive = target.rstrip("/") + ".zip"
    api.download(f"actions/artifacts/{artifact_id}/zip", archive)
    require(sha256_file(archive) == plain_digest(digest), "the downloaded ZIP has another digest")
    os.makedirs(target)
    with zipfile.ZipFile(archive) as z:
        for name in z.namelist():
            require(re.fullmatch(r"[A-Za-z0-9._-]+", name) and name not in (".", ".."), f"bad name in the ZIP: {name!r}")
        z.extractall(target)
    os.remove(archive)


def cmd_fetch(api, run, args):
    fetch_artifact(api, run, args.artifact_id, args.artifact_digest, args.target)
    check_sums(args.target)
    require(is_sha256(args.vendor_img_sha256), "no SHA-256 of vendor.img")
    with open(os.path.join(args.target, "vendor.img.sha256"), encoding="utf-8") as f:
        require(f.read() == f"{args.vendor_img_sha256}  vendor.img\n", "vendor.img.sha256 differs from the build output")
    provenance = load_provenance(args.target, run)
    require(provenance["vendor_img_sha256"] == args.vendor_img_sha256, "provenance names another vendor.img")
    print(f"artifact {args.artifact_id} of run {run.run_id}: verified")


def load_provenance(directory, run):
    with open(os.path.join(directory, "vendor-provenance.json"), encoding="utf-8") as f:
        provenance = json.load(f)
    require(provenance["commit"] == run.sha and provenance["run_id"] == run.run_id, "provenance of another build")
    return provenance


# --- thirdparty layer ---------------------------------------------------------------------------


def layer_manifest(root):
    """One line for each file (mode, size, SHA-256) and symlink of a layer, sorted by path."""
    lines = []
    for directory, names, files in os.walk(root):
        for name in names + files:
            path = os.path.join(directory, name)
            rel = os.path.relpath(path, root).replace(os.sep, "/")
            require(not re.search(r"[\t\n]", rel), f"unsupported file name {rel!r}")
            if os.path.islink(path):
                lines.append((rel, f"link\t{os.readlink(path)}\t{rel}"))
            elif os.path.isfile(path):
                st = os.stat(path)
                lines.append((rel, f"file\t{st.st_mode & 0o7777:04o}\t{st.st_size}\t{sha256_file(path)}\t{rel}"))
            else:
                require(os.path.isdir(path), f"unsupported file type: {rel}")
    return "".join(line + "\n" for _, line in sorted(lines, key=lambda x: x[0].encode()))


def read_lock(repo_root):
    lock = {}
    with open(os.path.join(repo_root, LOCK_FILE), encoding="utf-8") as f:
        for line in f:
            if line.strip() and not line.startswith("#"):
                key, value = line.rstrip("\n").split("=", 1)
                require(key not in lock, f"{LOCK_FILE}: {key} twice")
                lock[key] = value
    require(
        set(lock) == {"CACHE_KEY", "LAYER_INPUT_SHA256", "MANIFEST", "MANIFEST_SHA256", "MANIFEST_ENTRIES"},
        f"{LOCK_FILE}: unexpected keys {sorted(lock)}",
    )
    require(lock["CACHE_KEY"].endswith("-" + lock["LAYER_INPUT_SHA256"]), f"{LOCK_FILE}: key and layer hash differ")
    return lock


def read_baseline(repo_root, lock):
    path = os.path.join(repo_root, lock["MANIFEST"])
    require(sha256_file(path) == lock["MANIFEST_SHA256"], f"{lock['MANIFEST']} is not the one named in {LOCK_FILE}")
    with open(path, encoding="utf-8", newline="") as f:
        text = f.read()
    require(text.count("\n") == int(lock["MANIFEST_ENTRIES"]), f"{lock['MANIFEST']}: wrong number of entries")
    return text


def compare_manifests(expected, actual):
    if expected == actual:
        return
    want = {line.rsplit("\t", 1)[1]: line for line in expected.splitlines()}
    have = {line.rsplit("\t", 1)[1]: line for line in actual.splitlines()}
    problems = [f"missing {p}" for p in want if p not in have]
    problems += [f"unexpected {p}" for p in have if p not in want]
    problems += [f"changed {p}" for p in want if p in have and want[p] != have[p]]
    raise CheckError(f"the thirdparty layer is not the baseline ({len(problems)}): " + "; ".join(problems[:20]))


def cmd_lock_key(_api, _run, args):
    write_output(key=read_lock(args.repo_root)["CACHE_KEY"])


def cmd_layer_manifest(_api, _run, args):
    sys.stdout.write(layer_manifest(args.layer))


def cmd_verify_thirdparty(_api, _run, args):
    lock = read_lock(args.repo_root)
    baseline = read_baseline(args.repo_root, lock)
    require(args.matched_key == lock["CACHE_KEY"], f"restored {args.matched_key!r}, not the locked cache")
    require(args.input_hash == lock["LAYER_INPUT_SHA256"], f"the layer inputs or the toolchain changed: {args.input_hash}")
    compare_manifests(baseline, layer_manifest(args.layer))
    print(f"thirdparty layer: all {lock['MANIFEST_ENTRIES']} entries equal the baseline")


def cmd_verify_staged(_api, _run, args):
    """What goes into vendor.img is byte for byte what the baseline has in stage/."""
    baseline = read_baseline(args.repo_root, read_lock(args.repo_root))
    count = 0
    for line in baseline.splitlines():
        kind, *fields, rel = line.split("\t")
        if not rel.startswith("stage/"):
            continue
        path = os.path.join(args.stage, rel.removeprefix("stage/"))
        if kind == "link":
            require(os.path.islink(path) and os.readlink(path) == fields[0], f"staged link differs: {rel}")
        else:
            require(os.path.isfile(path) and not os.path.islink(path), f"not staged: {rel}")
            require(sha256_file(path) == fields[2], f"staged file differs from the baseline: {rel}")
        count += 1
    require(count > 0, "the baseline has no staged files")
    print(f"vendor stage: {count} thirdparty files equal the baseline")


# --- provenance ---------------------------------------------------------------------------------


def cmd_provenance(_api, run, args):
    lock = read_lock(args.repo_root)
    with open(os.path.join(args.out_dir, "vendor.img.sha256"), encoding="utf-8") as f:
        vendor_img, name = f.read().split()
    require(is_sha256(vendor_img) and name == "vendor.img", "vendor.img.sha256 is malformed")
    binaries = {}
    with open(os.path.join(args.out_dir, "gralloc-handle-binaries.txt"), encoding="utf-8") as f:
        abi = f.readline().strip()
        for line in f:
            digest, path = line.split()
            require(is_sha256(digest), f"bad digest of {path}")
            binaries[path] = digest
    require(len(binaries) == HANDLE_BINARIES, f"{len(binaries)} gralloc handle binaries, expected {HANDLE_BINARIES}")
    aidl = os.path.join(args.layers, "aidl")
    with open(os.path.join(aidl, ".layer-origin"), encoding="utf-8") as f:
        origin = json.load(f)
    expected = {"commit": run.sha, "run_attempt": run.attempt, "run_id": run.run_id}
    require(origin == expected, f"the AIDL layer was not built in this run: {origin}")
    with open(os.path.join(aidl, ".layer-hash"), encoding="utf-8") as f:
        aidl_hash = f.read().strip()
    provenance = {
        "commit": run.sha,
        "branch": BRANCH,
        "run_id": run.run_id,
        "run_attempt": run.attempt,
        "vendor_img_sha256": vendor_img,
        "thirdparty": {
            "source": "locked cache",
            "cache_key": lock["CACHE_KEY"],
            "lock_sha256": sha256_file(os.path.join(args.repo_root, LOCK_FILE)),
            "manifest_sha256": lock["MANIFEST_SHA256"],
        },
        "aidl_layer": {"source": "built in this run", "input_sha256": aidl_hash, "source_commit": run.sha},
        "gralloc_handle": {"abi": abi, "source_commit": run.sha, "binaries": binaries},
        "toolchain": args.toolchain,
    }
    path = os.path.join(args.out_dir, "vendor-provenance.json")
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        json.dump(provenance, f, indent=2, sort_keys=True)
        f.write("\n")
    with open(os.path.join(args.out_dir, "SHA256SUMS"), "a", encoding="utf-8", newline="\n") as f:
        f.write(f"{sha256_file(path)}  vendor-provenance.json\n")
    check_sums(args.out_dir)
    write_output(vendor_img_sha256=vendor_img)
    print(json.dumps(provenance, indent=2, sort_keys=True))


# --- lint and candidate -------------------------------------------------------------------------


def newest_lint_run(api, run):
    """The newest push run of lint.yml for this commit and branch, or None."""
    workflow = api.get(f"actions/workflows/{LINT_WORKFLOW}")
    require(workflow is not None and workflow["path"] == f".github/workflows/{LINT_WORKFLOW}", "lint.yml not found")
    query = urllib.parse.urlencode({"head_sha": run.sha, "event": "push", "branch": BRANCH})
    runs = api.get_all(f"actions/workflows/{workflow['id']}/runs?{query}", "workflow_runs")
    valid = [
        r
        for r in runs
        if r["workflow_id"] == workflow["id"]
        and r["path"].split("@")[0] == workflow["path"]
        and r["event"] == "push"
        and r["head_branch"] == BRANCH
        and r["head_sha"] == run.sha
        and r["head_repository"]["full_name"] == run.repo
    ]
    return max(valid, key=lambda r: r["run_number"], default=None)


def wait_for_lint(api, run, timeout=LINT_TIMEOUT_S, clock=time.monotonic, sleep=time.sleep):
    end = clock() + timeout
    while True:
        lint = newest_lint_run(api, run)
        if lint is not None and lint["status"] == "completed":
            require(lint["conclusion"] == "success", f"lint run {lint['id']}: {lint['conclusion']}")
            return lint
        require(clock() < end, f"no finished lint run for {run.sha} after {timeout} s")
        sleep(10)


def cmd_wait_lint(api, run, _args):
    lint = wait_for_lint(api, run)
    print(f"lint: run {lint['id']} success for {run.sha}")


def cmd_candidate(api, run, args):
    run.require_canonical()
    require(is_sha256(args.vendor_img_sha256), "no SHA-256 of vendor.img")
    qemu = json.loads(args.qemu_result)
    require(qemu["result"] == "PASS", "QEMU did not pass")
    require(qemu["tested_vendor_img_sha256"] == args.vendor_img_sha256, "QEMU tested another vendor.img")
    require(str(qemu["artifact_id"]) == str(args.artifact_id), "QEMU tested another artifact")

    built = read_tag(api, BUILT_TAG + run.sha, run.sha)
    require(built is not None and built["state"] == "BUILT", "no BUILT record")
    require(
        built["run_id"] == run.run_id
        and str(built["artifact_id"]) == str(args.artifact_id)
        and built["artifact_digest"] == plain_digest(args.artifact_digest)
        and built["vendor_img_sha256"] == args.vendor_img_sha256,
        f"the BUILT record names another build: {built}",
    )
    names = [ARTIFACT_PREFIX + run.sha, CANDIDATE_PREFIX + run.sha]
    vendor, candidates = (api.get_all(f"actions/artifacts?name={urllib.parse.quote(n)}", "artifacts") for n in names)
    require([str(a["id"]) for a in vendor] == [str(args.artifact_id)], "not exactly one vendor artifact for this commit")
    require(not candidates, "this commit already has a deployment candidate")

    fetch_artifact(api, run, args.artifact_id, args.artifact_digest, args.work_dir)
    check_sums(args.work_dir)
    provenance = load_provenance(args.work_dir, run)
    require(provenance["vendor_img_sha256"] == args.vendor_img_sha256, "provenance names another vendor.img")
    lint = wait_for_lint(api, run)

    candidate = {
        "schema": 1,
        "created": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "commit": run.sha,
        "branch": BRANCH,
        "vendor_image_run_id": run.run_id,
        "qemu_run_id": run.run_id,
        "lint_run_id": lint["id"],
        "artifact": {
            "id": int(args.artifact_id),
            "name": names[0],
            "zip_sha256": plain_digest(args.artifact_digest),
            "vendor_img_sha256": args.vendor_img_sha256,
        },
        "thirdparty": provenance["thirdparty"],
        "aidl_layer": provenance["aidl_layer"],
        "gralloc_handle": provenance["gralloc_handle"],
        "qemu": qemu,
        "scope": {
            "artifact_integrity": "PASS",
            "host_and_qemu_source_level_tests": "PASS",
            "packaged_android_runtime": "NOT TESTED",
            "binder": "NOT TESTED",
            "surfaceflinger_hwc_gpu": "NOT TESTED",
        },
        "limits": [
            "QEMU mounts this vendor.img and checks its files; the packaged allocator and mapper are not run.",
            "The gralloc test in QEMU is a static program built from the same sources.",
            "The initramfs in QEMU is built from this commit; the one on the tablet may differ.",
            "A candidate may be proposed for deployment. Flashing needs a separate approval by the user.",
        ],
    }
    with open(args.output, "w", encoding="utf-8", newline="\n") as f:
        json.dump(candidate, f, indent=2, sort_keys=True)
        f.write("\n")
    print(json.dumps(candidate, indent=2, sort_keys=True))


def cmd_ledger_probe(api, run, _args):
    """Shows on the real repository that a tag can be made once, and only once. Removes its own tag."""
    name = f"ci/ledger-probe/{run.run_id}-{run.attempt}"
    record = {"commit": run.sha, "state": "PROBE"}
    require(read_tag(api, name, run.sha) is None, f"{name} already exists")
    require(create_tag(api, name, run.sha, record), f"{name} is taken")
    require(not create_tag(api, name, run.sha, {"commit": run.sha, "state": "SECOND"}), "a tag could be made twice")
    require(read_tag(api, name, run.sha) == record, "the first record was replaced")
    require(api.delete(f"git/refs/tags/{name}") == 204, f"could not delete {name}")
    print("ledger probe: created once, second creation refused, removed")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)

    def command(name, function, *arguments, needs_api=True):
        sub = commands.add_parser(name)
        for argument in arguments:
            sub.add_argument(argument, **({"required": True} if argument.startswith("--") else {}))
        sub.set_defaults(function=function, needs_api=needs_api)

    artifact = ("--artifact-id", "--artifact-digest", "--vendor-img-sha256")
    command("claim", cmd_claim)
    command("guard", cmd_guard)
    command("record-built", cmd_record_built, *artifact)
    command("fetch", cmd_fetch, *artifact, "target")
    command("lock-key", cmd_lock_key, "repo_root", needs_api=False)
    command("layer-manifest", cmd_layer_manifest, "layer", needs_api=False)
    command("verify-thirdparty", cmd_verify_thirdparty, "--matched-key", "--input-hash", "repo_root", "layer", needs_api=False)
    command("verify-staged", cmd_verify_staged, "repo_root", "stage", needs_api=False)
    command("provenance", cmd_provenance, "--toolchain", "repo_root", "layers", "out_dir")
    command("wait-lint", cmd_wait_lint)
    command("candidate", cmd_candidate, *artifact, "--qemu-result", "--work-dir", "output")
    command("ledger-probe", cmd_ledger_probe)
    args = parser.parse_args()

    try:
        api = run = None
        if args.needs_api:
            run = Run()
            api = Api(run.repo, os.environ["GH_TOKEN"])
        args.function(api, run, args)
    except (CheckError, KeyError, TypeError, OSError, ValueError, zipfile.BadZipFile) as e:
        print(f"canonical_vendor {args.command}: REFUSED: {type(e).__name__}: {e}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
