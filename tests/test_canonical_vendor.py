"""Tests of tools/ci/canonical_vendor.py against a simulated GitHub API, and of the workflow rules."""

import json
import os
import pathlib
import re
import shutil
import subprocess
import sys
import types
import urllib.error
import zipfile

import pytest
import yaml

ROOT = pathlib.Path(__file__).resolve().parent.parent
sys.path[:0] = [str(ROOT / "tools/ci"), str(ROOT / "tools/install")]
import canonical_vendor as cv  # noqa: E402
import install_candidate as ic  # noqa: E402



def unavailable(tool):
    """CI has every tool. A test that cannot run there is a failure, not a skip."""
    if os.environ.get("CI"):
        pytest.fail(f"{tool} is missing on CI")
    pytest.skip(f"no {tool}")


SHA = "a" * 40
OTHER = "b" * 40
IMG = "1" * 64
RUN = 1000


class FakeApi(cv.Api):
    """Enough of the GitHub API, with the same rules: refs are unique, lists have a total_count."""

    def __init__(self):
        self.tags, self.refs, self.artifacts, self.runs, self.lint = {}, {}, {}, [], []
        self.broken = None

    def get(self, path):
        if self.broken and self.broken in path:
            raise cv.CheckError("HTTP 500")
        path, _, query = path.partition("?")
        query = dict(q.split("=", 1) for q in query.split("&") if q)
        if path.startswith("git/ref/"):
            sha = self.refs.get("refs/" + path.removeprefix("git/ref/"))
            return sha and {"ref": "refs/" + path.removeprefix("git/ref/"), "object": {"type": "tag", "sha": sha}}
        if path.startswith("git/tags/"):
            return self.tags[path.removeprefix("git/tags/")]
        if path == "actions/artifacts":
            found = [a for a in self.artifacts.values() if a["name"] == query["name"]]
            return {"total_count": len(found), "artifacts": found}
        if path.startswith("actions/artifacts/"):
            return self.artifacts.get(int(path.rsplit("/", 1)[1]))
        if path == "actions/workflows/lint.yml":
            return {"id": 7, "path": ".github/workflows/lint.yml"}
        runs = self.lint if "/7/" in path else [r for r in self.runs if r["head_sha"] == query["head_sha"]]
        return {"total_count": len(runs), "workflow_runs": runs}

    def post(self, path, body):
        if path == "git/tags":
            sha = f"{len(self.tags) + 1:040x}"
            self.tags[sha] = {"message": body["message"], "object": {"type": body["type"], "sha": body["object"]}}
            return 201, {"sha": sha}
        if body["ref"] in self.refs:
            return 422, None
        self.refs[body["ref"]] = body["sha"]
        return 201, {}

    def download(self, path, target):
        pathlib.Path(target).write_bytes(self.artifacts[int(path.split("/")[-2])]["zip"])


def make_run(sha=SHA, run_id=RUN, attempt=1, event="push", ref="refs/heads/phase2a-alpha"):
    return cv.Run(
        {
            "GITHUB_REPOSITORY": "o/r",
            "GITHUB_SHA": sha,
            "GITHUB_RUN_ID": str(run_id),
            "GITHUB_RUN_ATTEMPT": str(attempt),
            "GITHUB_EVENT_NAME": event,
            "GITHUB_REF": ref,
        }
    )


def lint_run(number=1, conclusion="success", status="completed", **changes):
    run = {
        "id": 500 + number,
        "run_number": number,
        "workflow_id": 7,
        "path": ".github/workflows/lint.yml",
        "event": "push",
        "head_branch": "phase2a-alpha",
        "head_sha": SHA,
        "head_repository": {"full_name": "o/r"},
        "status": status,
        "conclusion": conclusion,
    }
    return {**run, **changes}


@pytest.fixture
def api():
    api = FakeApi()
    api.runs.append({"id": RUN, "head_sha": SHA})
    return api


def add_artifact(api, tmp_path, name=cv.ARTIFACT_PREFIX + SHA, artifact_id=42, run_id=RUN, sha=SHA, **files):
    source = tmp_path / f"src{artifact_id}"
    source.mkdir()
    provenance = {"commit": SHA, "run_id": RUN, "vendor_img_sha256": IMG, "thirdparty": {}, "aidl_layer": {}, "gralloc_handle": {}}
    content = {
        "vendor.img.zst": "image",
        "vendor.img.sha256": f"{IMG}  vendor.img\n",
        "vendor-provenance.json": json.dumps(provenance),
        **{k.replace("__", "."): v for k, v in files.items()},
    }
    for file, text in content.items():
        (source / file).write_bytes(text.encode())
    sums = "".join(f"{cv.sha256_file(source / f)}  {f}\n" for f in content)
    (source / "SHA256SUMS").write_bytes(sums.encode())
    archive = tmp_path / f"{artifact_id}.zip"
    with zipfile.ZipFile(archive, "w") as z:
        for f in source.iterdir():
            z.write(f, f.name)
    digest = cv.sha256_file(archive)
    api.artifacts[artifact_id] = {
        "id": artifact_id,
        "name": name,
        "expired": False,
        "digest": "sha256:" + digest,
        "workflow_run": {"id": run_id, "head_sha": sha},
        "zip": archive.read_bytes(),
    }
    return types.SimpleNamespace(artifact_id=str(artifact_id), artifact_digest=digest, vendor_img_sha256=IMG)


def refused(function, *args, match):
    with pytest.raises(cv.CheckError, match=match):
        function(*args)


# --- guard and ledger


def test_claim_then_guard(api):
    cv.cmd_claim(api, make_run(), None)
    cv.cmd_guard(api, make_run(), None)


def test_guard_needs_a_claim_of_this_run(api):
    refused(cv.cmd_guard, api, make_run(), None, match="claim is not from this run")
    api.runs.clear()
    cv.cmd_claim(api, make_run(run_id=999), None)
    refused(cv.cmd_guard, api, make_run(), None, match="claim is not from this run")


def test_only_one_run_gets_the_claim(api):
    api.runs.clear()  # both runs looked at the history before either was listed
    cv.cmd_claim(api, make_run(), None)
    refused(cv.cmd_claim, api, make_run(run_id=1001), None, match="already claimed")


@pytest.mark.parametrize("function", [cv.cmd_claim, cv.cmd_guard])
def test_second_attempt_never_builds(api, function):
    cv.cmd_claim(api, make_run(), None)
    refused(function, api, make_run(attempt=2), None, match="first attempt")


def test_other_run_of_the_commit(api):
    api.runs.append({"id": 999, "head_sha": SHA})
    refused(cv.cmd_claim, api, make_run(), None, match="other Vendor Image run")


def test_existing_artifact_even_if_expired(api, tmp_path):
    cv.cmd_claim(api, make_run(), None)
    add_artifact(api, tmp_path)
    api.artifacts[42]["expired"] = True
    refused(cv.cmd_guard, api, make_run(), None, match="already has artifact")


@pytest.mark.parametrize("what", ["git/ref/", "actions/artifacts", "/runs"])
def test_unknown_history_is_refused(api, what):
    api.broken = what
    refused(cv.cmd_claim, api, make_run(), None, match="500")
    assert not api.refs


def test_incomplete_list_is_refused(api, monkeypatch):
    monkeypatch.setattr(api, "get", lambda path: {"total_count": 101, "artifacts": []})
    refused(api.get_all, "actions/artifacts?name=x", "artifacts", match="incomplete")


@pytest.mark.parametrize("changes", [{"event": "workflow_dispatch"}, {"event": "pull_request"}, {"ref": "refs/heads/main"}])
def test_only_pushes_to_the_branch(api, changes):
    refused(cv.cmd_claim, api, make_run(**changes), None, match="canonical builds")


def test_record_built(api, tmp_path):
    cv.cmd_claim(api, make_run(), None)
    args = add_artifact(api, tmp_path)
    cv.cmd_record_built(api, make_run(), args)
    cv.cmd_record_built(api, make_run(attempt=2), args)  # a repeated ledger job
    refused(cv.cmd_guard, api, make_run(), None, match="BUILT record")
    args.vendor_img_sha256 = "2" * 64
    refused(cv.cmd_record_built, api, make_run(), args, match="another BUILT record")


def test_claimed_or_built_commit_is_refused_when_its_artifact_is_gone(api, tmp_path):
    """GitHub deletes artifacts and old runs. The ledger tags stay, and so does the refusal."""
    cv.cmd_claim(api, make_run(), None)
    cv.cmd_record_built(api, make_run(), add_artifact(api, tmp_path))
    api.artifacts.clear()
    api.runs.clear()
    refused(cv.cmd_claim, api, make_run(run_id=1001), None, match="BUILT record")
    del api.refs[f"refs/tags/{cv.BUILT_TAG}{SHA}"]
    refused(cv.cmd_claim, api, make_run(run_id=1001), None, match="already claimed")
    refused(cv.cmd_guard, api, make_run(run_id=1001), None, match="claim is not from this run")


@pytest.mark.parametrize("status, conclusion", [("completed", "failure"), ("completed", "success"), ("completed", "cancelled"), ("in_progress", None), ("queued", None)])
def test_any_other_run_blocks_whatever_its_state(api, status, conclusion):
    api.runs.append({"id": 1001, "head_sha": SHA, "status": status, "conclusion": conclusion})
    refused(cv.cmd_claim, api, make_run(), None, match="other Vendor Image run")
    refused(cv.cmd_guard, api, make_run(), None, match="other Vendor Image run")
    assert not api.refs


@pytest.mark.parametrize("answer", [None, {}, {"total_count": 0}, {"artifacts": []}, {"total_count": 1, "artifacts": []}])
def test_malformed_lists_are_never_read_as_empty(api, monkeypatch, answer):
    monkeypatch.setattr(api, "get", lambda path: answer)
    with pytest.raises((cv.CheckError, KeyError)):
        api.get_all("actions/artifacts?name=x", "artifacts")


@pytest.mark.parametrize("code", [401, 403, 500, 503])
def test_http_errors_are_not_a_missing_tag(monkeypatch, code):
    """Only 404 means "there is none"."""
    api = cv.Api("o/r", "token")

    def fail(*_args):
        raise urllib.error.HTTPError("url", code, "error", None, None)

    monkeypatch.setattr(api, "request", fail)
    monkeypatch.setattr(cv.time, "sleep", lambda _: None)
    refused(cv.cmd_claim, api, make_run(), None, match=str(code))


def test_no_network(monkeypatch):
    api = cv.Api("o/r", "token")

    def fail(*_args):
        raise urllib.error.URLError("no route")

    monkeypatch.setattr(api, "request", fail)
    monkeypatch.setattr(cv.time, "sleep", lambda _: None)
    refused(cv.cmd_guard, api, make_run(), None, match="no route")


def test_foreign_tag_is_refused(api):
    api.tags["f" * 40] = {"message": "hello", "object": {"type": "commit", "sha": SHA}}
    api.refs[f"refs/tags/{cv.BUILT_TAG}{SHA}"] = "f" * 40
    refused(cv.cmd_claim, api, make_run(), None, match="no JSON message")


# --- artifact


def fetch(api, args, tmp_path, run=None):
    args.target = str(tmp_path / "got")
    cv.cmd_fetch(api, run or make_run(), args)


def test_fetch(api, tmp_path):
    args = add_artifact(api, tmp_path)
    fetch(api, args, tmp_path)
    assert (tmp_path / "got/vendor.img.zst").read_text() == "image"


@pytest.mark.parametrize(
    "change, match",
    [
        ({"artifact_id": "43"}, "does not exist"),
        ({"artifact_id": "latest"}, "not an artifact ID"),
        ({"artifact_digest": "2" * 64}, "other ZIP digest"),
        ({"vendor_img_sha256": "2" * 64}, "differs from the build output"),
        ({"vendor_img_sha256": ""}, "no SHA-256"),
    ],
)
def test_fetch_wrong_arguments(api, tmp_path, change, match):
    args = add_artifact(api, tmp_path)
    vars(args).update(change)
    refused(fetch, api, args, tmp_path, match=match)


def test_fetch_from_another_run_or_commit(api, tmp_path):
    refused(fetch, api, add_artifact(api, tmp_path, run_id=999), tmp_path, match="another run")
    refused(fetch, api, add_artifact(api, tmp_path, artifact_id=44, sha=OTHER), tmp_path, match="another commit")


def test_fetch_changed_zip(api, tmp_path):
    args = add_artifact(api, tmp_path)
    api.artifacts[42]["zip"] += b"x"
    refused(fetch, api, args, tmp_path, match="downloaded ZIP")


def test_sums_cover_every_file(tmp_path):
    (tmp_path / "a").write_bytes(b"a")
    (tmp_path / "SHA256SUMS").write_bytes(f"{cv.sha256_file(tmp_path / 'a')}  a\n".encode())
    cv.check_sums(tmp_path)
    (tmp_path / "b").write_bytes(b"b")
    refused(cv.check_sums, tmp_path, match="does not match the files")


# --- lint gate


def wait(api, times=(0, 1, 700)):
    ticks = iter(times)
    return cv.wait_for_lint(api, make_run(), clock=lambda: next(ticks), sleep=lambda _: None)


def test_lint_success(api):
    api.lint = [lint_run()]
    assert wait(api)["id"] == 501


@pytest.mark.parametrize("conclusion", ["failure", "cancelled", "skipped", "timed_out", "neutral", None])
def test_newest_lint_run_counts(api, conclusion):
    api.lint = [lint_run(1), lint_run(2, conclusion)]
    refused(wait, api, match="lint run 502")


@pytest.mark.parametrize(
    "change",
    [
        {"event": "pull_request"},
        {"event": "workflow_dispatch"},
        {"head_sha": OTHER},
        {"head_branch": "main"},
        {"workflow_id": 8},
        {"path": ".github/workflows/other.yml"},
        {"head_repository": {"full_name": "fork/r"}},
    ],
)
def test_foreign_lint_runs_do_not_count(api, change):
    api.lint = [lint_run(**change)]
    refused(wait, api, match="no finished lint run")


def test_lint_timeout(api):
    api.lint = [lint_run(status="in_progress", conclusion=None)]
    refused(wait, api, match="no finished lint run")


# --- candidate


@pytest.fixture
def ready(api, tmp_path):
    cv.cmd_claim(api, make_run(), None)
    args = add_artifact(api, tmp_path)
    cv.cmd_record_built(api, make_run(), args)
    api.lint = [lint_run()]
    qemu = {"result": "PASS", "tested_vendor_img_sha256": IMG, "artifact_id": args.artifact_id}
    args.qemu_result, args.work_dir, args.output = json.dumps(qemu), str(tmp_path / "work"), str(tmp_path / "c.json")
    return args


def test_candidate(api, ready):
    cv.cmd_candidate(api, make_run(attempt=2), ready)
    candidate = json.loads(pathlib.Path(ready.output).read_text())
    assert candidate["artifact"]["vendor_img_sha256"] == IMG and candidate["lint_run_id"] == 501
    assert candidate["scope"]["binder"] == "NOT TESTED"


@pytest.mark.parametrize("change", [{"result": "FAIL"}, {"tested_vendor_img_sha256": "2" * 64}, {"artifact_id": "43"}])
def test_candidate_needs_this_image_tested(api, ready, change):
    ready.qemu_result = json.dumps({**json.loads(ready.qemu_result), **change})
    refused(cv.cmd_candidate, api, make_run(), ready, match="QEMU")
    assert not os.path.exists(ready.output)


def test_candidate_needs_lint_and_ledger(api, ready):
    api.lint = [lint_run(conclusion="failure")]
    refused(cv.cmd_candidate, api, make_run(), ready, match="lint run")
    del api.refs[f"refs/tags/{cv.BUILT_TAG}{SHA}"]
    refused(cv.cmd_candidate, api, make_run(), ready, match="no BUILT record")
    assert not os.path.exists(ready.output)


def test_candidate_needs_exactly_one_artifact(api, ready, tmp_path):
    add_artifact(api, tmp_path, artifact_id=45)
    refused(cv.cmd_candidate, api, make_run(), ready, match="not exactly one")


def test_second_candidate(api, ready, tmp_path):
    add_artifact(api, tmp_path, name=cv.CANDIDATE_PREFIX + SHA, artifact_id=46)
    refused(cv.cmd_candidate, api, make_run(), ready, match="already has a deployment candidate")


# --- thirdparty lock


@pytest.fixture
def layer(tmp_path):
    root = tmp_path / "layer"
    (root / "stage/lib64").mkdir(parents=True)
    (root / "prefix/lib").mkdir(parents=True)
    (root / "stage/lib64/libx.so").write_bytes(b"x")
    (root / "prefix/lib/libx.a").write_bytes(b"a")
    manifest = cv.layer_manifest(root)
    (tmp_path / "m").write_bytes(manifest.encode())
    lock = {
        "CACHE_KEY": "key-" + "c" * 64,
        "LAYER_INPUT_SHA256": "c" * 64,
        "MANIFEST": "m",
        "MANIFEST_SHA256": cv.sha256_file(tmp_path / "m"),
        "MANIFEST_ENTRIES": "2",
    }
    (tmp_path / cv.LOCK_FILE).write_text("# comment\n" + "".join(f"{k}={v}\n" for k, v in lock.items()))
    return types.SimpleNamespace(
        repo_root=str(tmp_path), layer=str(root), stage=str(root / "stage"), matched_key=lock["CACHE_KEY"], input_hash="c" * 64
    )


def test_locked_layer(layer):
    cv.cmd_verify_thirdparty(None, None, layer)
    cv.cmd_verify_staged(None, None, layer)


def test_changed_missing_and_additional_files(layer):
    static_library = pathlib.Path(layer.layer, "prefix/lib/libx.a")
    static_library.write_bytes(b"b")
    refused(cv.cmd_verify_thirdparty, None, None, layer, match="changed prefix/lib/libx.a")
    static_library.unlink()
    refused(cv.cmd_verify_thirdparty, None, None, layer, match="missing prefix/lib/libx.a")
    static_library.write_bytes(b"a")
    pathlib.Path(layer.layer, "extra").write_bytes(b"")
    refused(cv.cmd_verify_thirdparty, None, None, layer, match="unexpected extra")


def test_other_cache_toolchain_or_manifest(layer):
    layer.matched_key = "key-near"
    refused(cv.cmd_verify_thirdparty, None, None, layer, match="not the locked cache")
    layer.matched_key, layer.input_hash = "key-" + "c" * 64, "d" * 64
    refused(cv.cmd_verify_thirdparty, None, None, layer, match="toolchain changed")
    pathlib.Path(layer.repo_root, "m").write_bytes(b"other\n")
    refused(cv.cmd_verify_thirdparty, None, None, layer, match="not the one named")


def test_staged_file_differs(layer):
    pathlib.Path(layer.stage, "lib64/libx.so").write_bytes(b"y")
    refused(cv.cmd_verify_staged, None, None, layer, match="differs from the baseline")


# --- the repository itself: lock, workflows, handle users

WORKFLOWS = {p.name: yaml.safe_load(p.read_text(encoding="utf-8")) for p in (ROOT / ".github/workflows").glob("*.yml")}
ACTION = yaml.safe_load((ROOT / ".github/actions/build-vendor-image/action.yml").read_text(encoding="utf-8"))
VENDOR = WORKFLOWS["vendor-phase2a.yml"]
QEMU = WORKFLOWS["qemu-phase2a-smoke.yml"]


def triggers(workflow):
    return workflow[True]  # YAML 1.1 reads the key "on" as true


def steps(workflow):
    return [s for job in workflow["jobs"].values() for s in job.get("steps", [])]


def test_committed_lock_and_manifest():
    lock = cv.read_lock(ROOT)
    lines = cv.read_baseline(ROOT, lock).splitlines()
    names = [line.rsplit("\t", 1)[1] for line in lines]
    assert names == sorted(set(names), key=str.encode)
    assert {"stage/lib64/libgallium_dri.so", "stage/lib64/hw/vulkan.freedreno.so", "prefix/lib/libcrypto.a"} <= set(names)
    assert [line for line in lines if line.endswith("\t.layer-hash")][0].split("\t")[2] == "65"


def test_only_one_workflow_builds_vendor_img():
    for name, workflow in WORKFLOWS.items():
        text = json.dumps(workflow)
        uses = [s for s in steps(workflow) if "build-vendor-image" in s.get("uses", "")]
        assert len(uses) == (name == "vendor-phase2a.yml"), name
        for script in ("build-vendor-img.sh", "build-vendor-components.sh", "build-vendor-layer.sh ensure"):
            assert script not in text, f"{name} runs {script}"


def test_vendor_workflow_starts_only_from_a_push():
    assert set(triggers(VENDOR)) == {"push"}
    push = triggers(VENDOR)["push"]
    assert push["branches"] == ["phase2a-alpha"]
    for path in (
        "tools/phase2a/**",
        "tools/ci/**",
        "tools/pe/**",
        "tools/fetch-kernel-dist.sh",
        "kernel-dist.lock",
        "vendor-thirdparty.lock",
        "vendor-thirdparty.manifest",
        ".github/workflows/qemu-phase2a-smoke.yml",
        ".github/actions/build-vendor-image/**",
    ):
        assert path in push["paths"]
        assert any((ROOT).glob(path.replace("/**", "/*"))), f"{path} matches nothing"
    assert VENDOR["concurrency"] == {
        "group": "vendor-image-${{ github.ref }}",
        "cancel-in-progress": False,
        "queue": "max",
    }


def test_qemu_can_only_be_called():
    assert set(triggers(QEMU)) == {"workflow_call"}
    assert all(i["required"] for i in triggers(QEMU)["workflow_call"]["inputs"].values())
    uploads = [s["with"]["path"] for s in steps(QEMU) if "upload-artifact" in s.get("uses", "")]
    assert uploads == ["out/qemu-smoke/*.log\nout/qemu-smoke/qemu-result.json\n"]
    assert not [s for s in steps(QEMU) if "download-artifact" in s.get("uses", "")]
    job = VENDOR["jobs"]["qemu"]
    assert job["uses"] == "./.github/workflows/qemu-phase2a-smoke.yml"
    assert all(v.startswith("${{ needs.build.outputs.") for v in job["with"].values())


def test_only_the_ledger_jobs_may_write():
    assert VENDOR["permissions"] == {"contents": "read"}
    assert QEMU["permissions"] == {"contents": "read", "actions": "read"}
    write = {n for n, j in VENDOR["jobs"].items() if "write" in j["permissions"].values()}
    assert write == {"claim", "record-built"}


def test_build_is_guarded_twice_and_uploads_once():
    job = VENDOR["jobs"]["build"]
    guards = [i for i, s in enumerate(job["steps"]) if "canonical_vendor.py guard" in s.get("run", "")]
    uploads = [i for i, s in enumerate(job["steps"]) if "upload-artifact" in s.get("uses", "")]
    assert guards[0] == 1 and len(uploads) == 1 and guards[-1] == uploads[0] - 1
    assert job["steps"][uploads[0]]["with"]["overwrite"] is False


def test_candidate_needs_everything():
    assert VENDOR["jobs"]["candidate"]["needs"] == ["build", "record-built", "qemu"]
    assert not any("if" in VENDOR["jobs"][n] for n in ("build", "record-built", "qemu", "candidate"))


def test_caches_of_the_build():
    caches = [s for s in ACTION["runs"]["steps"] if "actions/cache" in s.get("uses", "")]
    assert [c["with"]["path"] for c in caches] == ["build/vendor-sources", "build/vendor-layers/thirdparty"]
    thirdparty = caches[1]["with"]
    assert thirdparty == {
        "path": "build/vendor-layers/thirdparty",
        "key": "${{ steps.lock.outputs.key }}",
        "fail-on-cache-miss": True,
    }


def test_lint_starts_from_push_and_pull_request():
    assert set(triggers(WORKFLOWS["lint.yml"])) == {"push", "pull_request"}
    assert "phase2a-alpha" in triggers(WORKFLOWS["lint.yml"])["push"]["branches"]


def test_no_handle_user_expects_one_fd():
    hardware = ROOT / "device/samsung/w737/hardware"
    for path in [*hardware.glob("**/*.cpp"), *hardware.glob("**/*.h")]:
        text = path.read_text(encoding="utf-8")
        assert not re.search(r"numFds\s*(==|!=)\s*1\b|numFds\s*=\s*1\s*;", text), path
    header = (hardware / "gralloc/w737_gralloc_handle.h").read_text(encoding="utf-8")
    assert "kW737HandleNumFds = 2;" in header and "h->numFds != kW737HandleNumFds" in header


# --- command line, as the workflows call it


def test_provenance_command(tmp_path, monkeypatch):
    out, layers = tmp_path / "out", tmp_path / "layers"
    out.mkdir()
    (layers / "aidl").mkdir(parents=True)
    (layers / "aidl/.layer-origin").write_text(f'{{"commit": "{SHA}", "run_attempt": 1, "run_id": {RUN}}}\n')
    (layers / "aidl/.layer-hash").write_text("e" * 64 + "\n")
    (out / "vendor.img.sha256").write_bytes(f"{IMG}  vendor.img\n".encode())
    names = "".join(f"{'3' * 64} lib/{i}.so\n" for i in range(7))
    (out / "gralloc-handle-binaries.txt").write_bytes(("abi:1\n" + names).encode())
    sums = "".join(f"{cv.sha256_file(p)}  {p.name}\n" for p in sorted(out.iterdir()))
    (out / "SHA256SUMS").write_bytes(sums.encode())
    env = {
        "GITHUB_REPOSITORY": "o/r",
        "GITHUB_SHA": SHA,
        "GITHUB_RUN_ID": str(RUN),
        "GITHUB_RUN_ATTEMPT": "1",
        "GITHUB_EVENT_NAME": "push",
        "GITHUB_REF": "refs/heads/phase2a-alpha",
        "GITHUB_OUTPUT": str(tmp_path / "output"),
        "GH_TOKEN": "x",
    }
    for key, value in env.items():
        monkeypatch.setenv(key, value)
    argv = ["canonical_vendor.py", "provenance", "--toolchain", "Android NDK 30", str(ROOT), str(layers), str(out)]
    monkeypatch.setattr(sys, "argv", argv)
    assert cv.main() == 0
    assert (tmp_path / "output").read_text() == f"vendor_img_sha256={IMG}\n"
    provenance = json.loads((out / "vendor-provenance.json").read_text())
    assert len(provenance["gralloc_handle"]["binaries"]) == 7 and provenance["run_id"] == RUN
    # An AIDL layer from another run is refused.
    monkeypatch.setenv("GITHUB_RUN_ID", "1001")
    assert cv.main() == 1


# --- installer: one named candidate, preflight by default

REPO = "ZachNor/w737-native-android"


def compress(data, path):
    try:
        from compression import zstd

        path.write_bytes(zstd.compress(data))
    except ImportError:
        if shutil.which("zstd") is None:
            unavailable("zstd")
        path.write_bytes(subprocess.run(["zstd", "-q", "-c"], input=data, stdout=subprocess.PIPE, check=True).stdout)


class InstallerApi(FakeApi):
    def __init__(self):
        super().__init__()
        self.by_id = {}

    def get(self, path):
        if path.startswith("actions/runs/"):
            if self.broken and self.broken in path:
                raise cv.CheckError("HTTP 500")
            return self.by_id.get(int(path.rsplit("/", 1)[1]))
        return super().get(path)


def workflow_run(run_id, workflow):
    repo = {"full_name": REPO}
    path = f".github/workflows/{workflow}"
    return lint_run(id=run_id, path=path, head_repository=repo, repository=repo, run_attempt=1)


@pytest.fixture
def site(tmp_path):
    """GitHub after a green pipeline, and the operator's copy of the candidate file."""
    api, image = InstallerApi(), b"vendor image" * 1000
    img = cv.hashlib.sha256(image).hexdigest()
    parts = {
        "thirdparty": {"cache_key": "k"},
        "aidl_layer": {"source": "built in this run"},
        "gralloc_handle": {"source_commit": SHA, "binaries": {f"lib/{i}.so": "3" * 64 for i in range(7)}},
    }

    def artifact(artifact_id, name, files):
        source = tmp_path / f"site{artifact_id}"
        source.mkdir()
        for file, data in files.items():
            (source / file).write_bytes(data)
        if "vendor.img.zst" in files:
            compress(files["vendor.img.zst"], source / "vendor.img.zst")
            sums = "".join(f"{cv.sha256_file(source / f)}  {f}\n" for f in files)
            (source / "SHA256SUMS").write_bytes(sums.encode())
        archive = tmp_path / f"site{artifact_id}.zip"
        with zipfile.ZipFile(archive, "w") as z:
            for f in sorted(source.iterdir()):
                z.write(f, f.name)
        run = {"id": RUN, "head_sha": SHA}
        digest = cv.sha256_file(archive)
        api.artifacts[artifact_id] = {
            "id": artifact_id, "name": name, "expired": False, "digest": "sha256:" + digest, "workflow_run": run, "zip": archive.read_bytes(),
        }  # fmt: skip
        return digest

    provenance = {"commit": SHA, "run_id": RUN, "vendor_img_sha256": img, **parts}
    vendor = {
        "vendor.img.zst": image,
        "vendor.img.sha256": f"{img}  vendor.img\n".encode(),
        "vendor-provenance.json": json.dumps(provenance).encode(),
    }
    digest = artifact(42, cv.ARTIFACT_PREFIX + SHA, vendor)
    candidate = {
        "schema": 1, "created": "2026-12-25T00:00:00Z", "commit": SHA, "branch": "phase2a-alpha",
        "vendor_image_run_id": RUN, "qemu_run_id": RUN, "lint_run_id": 501,
        "artifact": {"id": 42, "name": cv.ARTIFACT_PREFIX + SHA, "zip_sha256": digest, "vendor_img_sha256": img},
        **parts,
        "qemu": {"result": "PASS", "artifact_id": "42", "tested_vendor_img_sha256": img, "kernel_release": "6.12"},
        "scope": {"artifact_integrity": "PASS", "host_and_qemu_source_level_tests": "PASS", "binder": "NOT TESTED"},
        "limits": [],
    }  # fmt: skip
    path = tmp_path / "DEPLOYMENT-CANDIDATE.json"
    api.by_id = {RUN: workflow_run(RUN, "vendor-phase2a.yml"), 501: workflow_run(501, "lint.yml")}
    api.lint = [api.by_id[501]]
    record = {"artifact_digest": digest, "artifact_id": 42, "commit": SHA, "run_id": RUN, "state": "BUILT", "vendor_img_sha256": img}
    cv.create_tag(api, cv.BUILT_TAG + SHA, SHA, record)

    site = types.SimpleNamespace(api=api, candidate=candidate, path=path, img=img, staged=[], work=tmp_path / "work", artifact=artifact)

    def publish():
        """Write the operator's file and the same file as the artifact of CI."""
        path.write_text(json.dumps(candidate), encoding="utf-8")
        shutil.rmtree(tmp_path / "site43", ignore_errors=True)
        artifact(43, cv.CANDIDATE_PREFIX + SHA, {"DEPLOYMENT-CANDIDATE.json": path.read_bytes()})

    def run(*extra, answer=None):
        def ask(_prompt):
            if answer is None:
                raise EOFError
            return answer

        argv = ["--candidate", str(path), "--work-dir", str(site.work), *extra]
        return ic.main(argv, api=api, ask=ask, stage=lambda *a: site.staged.append(a))

    site.publish, site.run = publish, run
    publish()
    return site


def test_preflight_of_a_correct_candidate(site, capsys):
    assert site.run() == 0
    out = capsys.readouterr().out
    for text in (SHA, str(RUN), "42", site.img, "PREFLIGHT PASS", "NOT TESTED"):
        assert text in out
    assert not site.staged


def stops(site, capsys, match, *extra, **kwargs):
    assert site.run(*extra, **kwargs) == 1
    captured = capsys.readouterr()
    assert re.search(match, captured.err), captured.err
    assert "PASS. The tablet" not in captured.out and not site.staged


@pytest.mark.parametrize(
    "keys, value, match",
    [
        (["commit"], OTHER, "artifact name"),
        (["branch"], "main", "branch is"),
        (["vendor_image_run_id"], 999, "another run than the build"),
        (["lint_run_id"], 502, "run 502 does not exist"),
        (["lint_run_id"], "501", "not a run ID"),
        (["artifact", "id"], 44, "QEMU tested another artifact"),
        (["artifact", "zip_sha256"], "2" * 64, "ledger tag names another build"),
        (["artifact", "vendor_img_sha256"], "2" * 64, "QEMU tested another vendor.img"),
        (["qemu", "result"], "FAIL", "QEMU result is 'FAIL'"),
        (["scope", "artifact_integrity"], "NOT TESTED", "artifact_integrity"),
        (["schema"], 2, "schema 1"),
        (["status"], "PASS", "fields differ"),
    ],
)
def test_wrong_candidate_content(site, capsys, keys, value, match):
    """Also when CI had published the same wrong file."""
    part = site.candidate
    for key in keys[:-1]:
        part = part[key]
    part[keys[-1]] = value
    site.publish()
    stops(site, capsys, match)


def test_consistently_wrong_commit_run_or_artifact(site, capsys):
    good = json.dumps(site.candidate)
    c = site.candidate
    c["commit"] = c["gralloc_handle"]["source_commit"] = OTHER
    c["artifact"]["name"] = cv.ARTIFACT_PREFIX + OTHER
    site.publish()
    stops(site, capsys, "head_sha is")
    c.update(json.loads(good))
    c["vendor_image_run_id"] = c["qemu_run_id"] = 999
    site.work = site.work.with_name("w2")
    site.publish()
    stops(site, capsys, "run 999 does not exist")
    c.update(json.loads(good))
    c["artifact"]["id"], c["qemu"]["artifact_id"] = 44, "44"
    site.work = site.work.with_name("w3")
    site.publish()
    stops(site, capsys, "ledger tag names another build")


def test_missing_or_broken_candidate_file(site, capsys):
    site.path.write_text("{", encoding="utf-8")
    stops(site, capsys, "JSONDecodeError")
    site.path.unlink()
    stops(site, capsys, "FileNotFoundError")
    with pytest.raises(SystemExit):
        ic.main([])


def test_edited_copy_of_the_candidate(site, capsys):
    site.candidate["limits"] = ["none"]
    site.path.write_text(json.dumps(site.candidate), encoding="utf-8")
    stops(site, capsys, "not the one that CI published")


def test_changed_zip(site, capsys):
    site.api.artifacts[42]["zip"] += b"x"
    stops(site, capsys, "downloaded ZIP has another digest")


def test_changed_image(site, capsys, monkeypatch):
    """Every other hash agrees, only the decompressed image does not."""
    monkeypatch.setattr(ic, "raw_image_sha256", lambda _: "2" * 64)
    stops(site, capsys, "vendor.img has SHA-256")


def test_raw_image_hash(tmp_path):
    compress(b"abc" * 5000, tmp_path / "a.zst")
    assert ic.raw_image_sha256(tmp_path / "a.zst") == cv.hashlib.sha256(b"abc" * 5000).hexdigest()
    (tmp_path / "b.zst").write_bytes((tmp_path / "a.zst").read_bytes()[:-5])
    with pytest.raises(cv.CheckError):
        ic.raw_image_sha256(tmp_path / "b.zst")


@pytest.mark.parametrize(
    "run_id, change, match",
    [
        (RUN, {"conclusion": "failure"}, "conclusion is 'failure'"),
        (RUN, {"status": "in_progress", "conclusion": None}, "status is"),
        (RUN, {"event": "workflow_dispatch"}, "event is"),
        (RUN, {"path": ".github/workflows/other.yml"}, "path is"),
        (RUN, {"repository": {"full_name": "fork/r"}}, "repository is"),
        (RUN, {"run_attempt": 2}, "attempt 2, expected 1"),
        (501, {"conclusion": "failure"}, "conclusion is 'failure'"),
        (501, {"head_sha": OTHER}, "head_sha is"),
    ],
)
def test_wrong_runs_on_github(site, capsys, run_id, change, match):
    site.api.by_id[run_id].update(change)
    stops(site, capsys, match)


def test_lint_may_be_repeated(site):
    site.api.by_id[501]["run_attempt"] = 3
    assert site.run() == 0


def test_newer_lint_run(site, capsys):
    site.api.lint.append({**workflow_run(502, "lint.yml"), "run_number": 2})
    stops(site, capsys, "newer lint run")


def test_ambiguous_or_missing_artifacts(site, capsys):
    site.artifact(45, cv.CANDIDATE_PREFIX + SHA, {"DEPLOYMENT-CANDIDATE.json": b"{}"})
    stops(site, capsys, "2 deployment candidates")
    del site.api.artifacts[45], site.api.artifacts[43]
    site.work = site.work.with_name("w2")
    stops(site, capsys, "0 deployment candidates")
    site.artifact(46, cv.ARTIFACT_PREFIX + SHA, {"x": b"x"})
    site.work = site.work.with_name("w3")
    stops(site, capsys, "vendor artifacts of this commit")
    del site.api.artifacts[42]  # another vendor artifact is still there and must not be used
    site.work = site.work.with_name("w4")
    stops(site, capsys, r"vendor artifacts of this commit: \[46\]")


def test_expired_artifact(site, capsys):
    site.api.artifacts[42]["expired"] = True
    stops(site, capsys, "has expired")


@pytest.mark.parametrize("what", ["actions/runs/", "git/ref/", "actions/artifacts", "lint.yml"])
def test_github_errors(site, capsys, what):
    site.api.broken = what
    stops(site, capsys, "500")


def test_existing_work_dir_is_not_reused(site, capsys):
    site.work.mkdir()
    stops(site, capsys, "FileExistsError")


# --- installer: the write path


def apply_flags(site, **changes):
    flags = {"--confirm-vendor-sha256": site.img, "--confirm-target": "W737_A16", **changes}
    return ["--apply", *(x for k, v in flags.items() if v is not None for x in (k, v))]


def test_apply_with_everything(site):
    assert site.run(*apply_flags(site), answer=f"WRITE {site.img[:12]} TO W737_A16") == 0
    assert len(site.staged) == 1


@pytest.mark.parametrize("answer", [None, "", "y", "YES", "WRITE"])
def test_apply_without_the_typed_answer(site, capsys, answer):
    stops(site, capsys, "not confirmed", *apply_flags(site), answer=answer)


@pytest.mark.parametrize(
    "changes, match",
    [
        ({"--confirm-vendor-sha256": None}, "also needs"),
        ({"--confirm-target": None}, "also needs"),
        ({"--confirm-target": "/dev/sda7"}, "must be W737_A16"),
        ({"--confirm-vendor-sha256": "1234"}, "full SHA-256"),
        ({"--confirm-vendor-sha256": "2" * 64}, "is not this candidate"),
    ],
)
def test_apply_with_missing_or_wrong_flags(site, capsys, changes, match):
    stops(site, capsys, match, *apply_flags(site, **changes), answer=f"WRITE {site.img[:12]} TO W737_A16")
    assert not site.work.exists()


def test_confirmations_without_apply(site, capsys):
    stops(site, capsys, "without --apply", *apply_flags(site)[1:])


def test_apply_with_a_bad_candidate(site, capsys):
    site.api.artifacts[42]["zip"] += b"x"
    stops(site, capsys, "another digest", *apply_flags(site), answer=f"WRITE {site.img[:12]} TO W737_A16")


def test_stage_commands(site, tmp_path):
    (tmp_path / "vendor.img.zst").write_bytes(b"z")
    calls = []
    ic.stage_on_tablet(site.candidate, tmp_path, "w737", run=lambda command, **k: calls.append((command, k)))
    (scp, _), (ssh, options) = calls
    assert scp[0] == "scp" and ssh[0] == "ssh" and options["check"] is True and b"\r" not in options["input"]
    assert ssh[-4:] == [SHA, cv.sha256_file(tmp_path / "vendor.img.zst"), site.img, f"/var/tmp/w737-candidate-{SHA}.img.zst"]
    with pytest.raises(cv.CheckError):
        ic.stage_on_tablet(site.candidate, tmp_path, "-oProxyCommand=x", run=None)


def test_installer_sources_choose_nothing_by_themselves():
    sources = {p.name: p.read_text(encoding="utf-8-sig") for p in (ROOT / "tools/install").iterdir() if "phase1" not in p.name and p.is_file()}
    wrapper = sources["install-phase2a-android.ps1"].split("#>", 1)[1]
    assert not re.search(r"\b(ssh|scp|gh|Invoke-\w+|curl)\b", wrapper)
    assert "Mandatory = $true)][string]$Candidate" in wrapper and "'--apply'" in wrapper
    tool = sources["install_candidate.py"].split('"""', 2)[2]
    assert not re.search(r"run list|run download|--limit|sorted\(.*created|per_page|/latest", tool)
    assert tool.count("subprocess.run") == 2  # the gh login and the default of stage_on_tablet()
    code = "\n".join(line for line in sources["stage-vendor-img.sh"].splitlines() if not line.startswith("#"))
    assert not re.search(r"\b(mkfs\S*|mke2fs|sgdisk|parted|dd|grub-\S+|reboot|poweroff|shutdown|wipefs)\b", code)
    # /boot/efi is only read, for the backup of grubenv
    assert [line for line in code.splitlines() if "/boot/efi" in line] == ["GRUBENV=/boot/efi/EFI/BOOT/grubenv"]
    assert re.findall(r"^.*\$GRUBENV.*$", code, re.M) == [
        '[ "$(stat -c %s "$GRUBENV")" = 1024 ] || die "$GRUBENV is not 1024 bytes"',
        'cp -- "$GRUBENV" "$BACKUP/grubenv"',
        '[ "$(sha256_of "$BACKUP/grubenv")" = "$(sha256_of "$GRUBENV")" ] || die "the backup of grubenv differs from $GRUBENV"',
    ]


def test_stage_script_details():
    """This script cannot run here; its order and its traps can be checked."""
    code = (ROOT / "tools/install/stage-vendor-img.sh").read_text(encoding="utf-8")
    assert not re.search(r"\|\s*(grep|head)\b", code)  # an early exit there kills the writer (SIGPIPE, pipefail)
    assert '"$part/partition")" -eq 7 ]' in code
    order = [
        'NEW=""',
        "trap '",
        'mount -t ext4 "$TARGET"',
        'cp -- "$IMG" "$BACKUP/vendor.img"',
        '"$(sha256_of "$BACKUP/vendor.img")"',
        '"$(sha256_of "$BACKUP/grubenv")"',
        'NEW="$IMG.new"\n',
        'zstd -d -q -- "$ZST" -o "$NEW"',
        '[ "$(sha256_of "$NEW")" = "$IMG_SHA256" ]',
        '[[ "$HEADER"',
        'mv -f -- "$NEW" "$IMG"\nNEW=""\n',
        "drop_caches",
        '[ "$(sha256_of "$IMG")" = "$IMG_SHA256" ]',
    ]
    positions = [code.index(text) for text in order]
    assert positions == sorted(positions)
    assert """trap '[ -z "$NEW" ] || rm -f -- "$NEW"; if findmnt""" in code


@pytest.mark.parametrize("ci, expected", [("true", "Failed"), ("", "Skipped")])
def test_missing_tools_fail_on_ci(monkeypatch, ci, expected):
    monkeypatch.setenv("CI", ci)
    with pytest.raises(BaseException) as e:
        unavailable("zstd")
    assert type(e.value).__name__ == expected


def test_powershell_wrapper(tmp_path):
    if shutil.which("pwsh") is None:
        unavailable("pwsh")
    script = ROOT / "tools/install/install-phase2a-android.ps1"
    for arguments, match in (
        (["-Candidate", str(tmp_path / "none.json")], "FileNotFoundError"),
        (["-Candidate", str(tmp_path / "none.json"), "-Apply"], "also needs"),
        (["-Candidate", str(tmp_path / "none.json"), "-ConfirmTarget", "W737_A16"], "without --apply"),
        ([], "Candidate"),
        (["-Candidate", "x", "-Yes"], "Yes"),
    ):
        command = ["pwsh", "-NoProfile", "-NonInteractive", "-File", str(script), *arguments]
        result = subprocess.run(command, capture_output=True, text=True, timeout=60)
        assert result.returncode != 0 and match in result.stdout + result.stderr, (arguments, result)
