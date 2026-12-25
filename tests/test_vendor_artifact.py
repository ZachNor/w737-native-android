"""Tests of tools/ci/vendor_artifact.py, and rules for the workflows, the lock and the handle users."""

import json
import pathlib
import re
import sys
import types
import zipfile

import pytest
import yaml

ROOT = pathlib.Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools/ci"))
import vendor_artifact as cv  # noqa: E402



SHA = "a" * 40
OTHER = "b" * 40
IMG = "1" * 64
RUN = 1000


class FakeApi(cv.Api):
    def __init__(self):
        self.artifacts = {}

    def get(self, path):
        return self.artifacts.get(int(path.rsplit("/", 1)[1]))

    def download(self, path, target):
        pathlib.Path(target).write_bytes(self.artifacts[int(path.split("/")[-2])]["zip"])


def make_run():
    return cv.Run({"GITHUB_REPOSITORY": "o/r", "GITHUB_SHA": SHA, "GITHUB_RUN_ID": str(RUN), "GITHUB_RUN_ATTEMPT": "2"})


@pytest.fixture
def api():
    return FakeApi()


def add_artifact(api, tmp_path, name="w737-vendor-phase2a", artifact_id=42, run_id=RUN, sha=SHA, **files):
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


def test_vendor_workflow_paths():
    assert set(triggers(VENDOR)) == {"push", "workflow_dispatch"}
    push = triggers(VENDOR)["push"]
    assert push["branches"] == ["phase2a-alpha"]
    for path in push["paths"]:
        assert any(ROOT.glob(path.replace("/**", "/*"))), f"{path} matches nothing"


def test_qemu_can_only_be_called():
    assert set(triggers(QEMU)) == {"workflow_call"}
    assert all(i["required"] for i in triggers(QEMU)["workflow_call"]["inputs"].values())
    uploads = [s["with"]["path"] for s in steps(QEMU) if "upload-artifact" in s.get("uses", "")]
    assert uploads == ["out/qemu-smoke/*.log\nout/qemu-smoke/qemu-result.json\n"]
    assert not [s for s in steps(QEMU) if "download-artifact" in s.get("uses", "")]
    job = VENDOR["jobs"]["qemu"]
    assert job["uses"] == "./.github/workflows/qemu-phase2a-smoke.yml"
    assert all(v.startswith("${{ needs.build.outputs.") for v in job["with"].values())


def test_workflows_only_read():
    for workflow in (VENDOR, QEMU, WORKFLOWS["lint.yml"]):
        jobs = [j.get("permissions", {}) for j in workflow["jobs"].values()]
        assert "write" not in {v for p in [workflow["permissions"], *jobs] for v in p.values()}


def test_caches_of_the_build():
    caches = [s for s in ACTION["runs"]["steps"] if "actions/cache" in s.get("uses", "")]
    assert [c["with"]["path"] for c in caches] == ["build/vendor-sources", "build/vendor-layers/thirdparty"]
    thirdparty = caches[1]["with"]
    assert thirdparty == {
        "path": "build/vendor-layers/thirdparty",
        "key": "${{ steps.lock.outputs.key }}",
        "fail-on-cache-miss": True,
    }


def test_no_handle_user_expects_one_fd():
    hardware = ROOT / "device/samsung/w737/hardware"
    for path in [*hardware.glob("**/*.cpp"), *hardware.glob("**/*.h")]:
        text = path.read_text(encoding="utf-8")
        assert not re.search(r"numFds\s*(==|!=)\s*1\b|numFds\s*=\s*1\s*;", text), path
    header = (hardware / "gralloc/w737_gralloc_handle.h").read_text(encoding="utf-8")
    assert "kW737HandleNumFds = 2;" in header and "h->numFds != kW737HandleNumFds" in header


def test_stage_script():
    code = (ROOT / "tools/install/stage-vendor-img.sh").read_text(encoding="utf-8")
    code = "\n".join(line for line in code.splitlines() if not line.startswith("#"))
    assert 'zstd -d -q -o "$NEW" -- "$ZST"' in code  # after "--" an option would be a file name
    assert not re.search(r"\|\s*(grep|head)\b", code)  # SIGPIPE under pipefail
    assert not re.search(r"\b(mkfs\S*|mke2fs|sgdisk|parted|dd|grub-\S+|reboot|poweroff|shutdown|wipefs)\b", code)
    assert '"$part/partition")" -eq 7 ]' in code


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
        "GITHUB_OUTPUT": str(tmp_path / "output"),
        "GH_TOKEN": "x",
    }
    for key, value in env.items():
        monkeypatch.setenv(key, value)
    argv = ["vendor_artifact.py", "provenance", "--toolchain", "Android NDK 30", str(ROOT), str(layers), str(out)]
    monkeypatch.setattr(sys, "argv", argv)
    assert cv.main() == 0
    assert (tmp_path / "output").read_text() == f"vendor_img_sha256={IMG}\n"
    provenance = json.loads((out / "vendor-provenance.json").read_text())
    assert len(provenance["gralloc_handle"]["binaries"]) == 7 and provenance["run_id"] == RUN
    # An AIDL layer from another run is refused.
    monkeypatch.setenv("GITHUB_RUN_ID", "1001")
    assert cv.main() == 1
