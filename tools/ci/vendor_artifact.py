#!/usr/bin/env python3
"""Checks of the Vendor Image workflow (.github/workflows/vendor-phase2a.yml).

  fetch       the QEMU job gets the artifact of the build job of the same run, by ID and hash
  provenance  vendor-provenance.json: what this vendor.img was made of

Standard library only.
"""

import argparse
import hashlib
import json
import os
import re
import sys
import time
import urllib.error
import urllib.request
import zipfile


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

    def request(self, path):
        req = urllib.request.Request(self.base + path)
        req.add_header("Accept", "application/vnd.github+json")
        req.add_header("X-GitHub-Api-Version", "2022-11-28")
        # Not sent again after a redirect: artifact downloads lead to another host.
        req.add_unredirected_header("Authorization", f"Bearer {self.token}")
        return urllib.request.urlopen(req, timeout=60)

    def get(self, path):
        """The JSON answer, or None for 404."""
        for attempt in range(4):
            try:
                with self.request(path) as answer:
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

    def download(self, path, target):
        for attempt in range(3):
            try:
                with self.request(path) as answer, open(target, "wb") as f:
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
        require(re.fullmatch(r"[0-9a-f]{40}", self.sha), "GITHUB_SHA is not a commit")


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


# --- provenance ---------------------------------------------------------------------------------


def layer_input_hash(layers, layer):
    with open(os.path.join(layers, layer, ".layer-hash"), encoding="utf-8") as f:
        return f.read().strip()


def cmd_provenance(_api, run, args):
    with open(os.path.join(args.out_dir, "vendor.img.sha256"), encoding="utf-8") as f:
        vendor_img, name = f.read().split()
    require(is_sha256(vendor_img) and name == "vendor.img", "vendor.img.sha256 is malformed")
    with open(os.path.join(args.out_dir, "gralloc-handle-binaries.txt"), encoding="utf-8") as f:
        abi, *binaries = f.read().splitlines()
    provenance = {
        "commit": run.sha,
        "run_id": run.run_id,
        "run_attempt": run.attempt,
        "vendor_img_sha256": vendor_img,
        "layer_input_sha256": {layer: layer_input_hash(args.layers, layer) for layer in ("aidl", "thirdparty")},
        "gralloc_handle": {"abi": abi, "binaries": dict(reversed(line.split()) for line in binaries)},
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


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)

    def command(name, function, *arguments, needs_api=True):
        sub = commands.add_parser(name)
        for argument in arguments:
            sub.add_argument(argument, **({"required": True} if argument.startswith("--") else {}))
        sub.set_defaults(function=function, needs_api=needs_api)

    artifact = ("--artifact-id", "--artifact-digest", "--vendor-img-sha256")
    command("fetch", cmd_fetch, *artifact, "target")
    command("provenance", cmd_provenance, "--toolchain", "layers", "out_dir")
    args = parser.parse_args()

    try:
        api = run = None
        if args.needs_api:
            run = Run()
            api = Api(run.repo, os.environ["GH_TOKEN"])
        args.function(api, run, args)
    except (CheckError, KeyError, TypeError, OSError, ValueError, zipfile.BadZipFile) as e:
        print(f"vendor_artifact {args.command}: REFUSED: {type(e).__name__}: {e}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
