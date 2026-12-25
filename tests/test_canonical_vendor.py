"""Tests of tools/ci/canonical_vendor.py against a simulated GitHub API, and of the workflow rules."""

import json
import os
import pathlib
import re
import sys
import types
import zipfile

import pytest

ROOT = pathlib.Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools/ci"))
import canonical_vendor as cv  # noqa: E402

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
