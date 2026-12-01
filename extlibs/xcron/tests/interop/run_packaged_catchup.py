"""Verify the relocated GNU xcron SDK on Windows and Linux."""
import argparse
from hashlib import file_digest
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile


def sha256(path):
    with path.open("rb") as stream:
        return file_digest(stream, "sha256").hexdigest()


def verify(package, compiler, objdump, report):
    product = Path(__file__).resolve().parents[2]
    root = product.parents[1]
    metadata = package / "packages.json"
    manifest = json.loads(metadata.read_bytes())
    kind = manifest["kind"]
    packages = manifest["packages"]
    assert manifest["schema"] == 1 and manifest["suite"] == "xcron,file_whole"
    assert kind in ("static", "shared") and [item["product"] for item in packages] == ["xcron", "xrt"]
    assert all("scheduler/" not in path and not path.endswith("/event_waiter.c")
               for item in packages for path in item["sources"])
    shared = kind == "shared"
    windows = os.name == "nt"
    suffix = ".exe" if windows else ""
    names = [item["artifact"] for item in packages]
    assert all(Path(name).name == name for name in names)
    owned_libraries = {f"{item['product']}.dll" if windows else f"lib{item['product']}.so" for item in packages}
    if shared:
        assert set(names) == owned_libraries
    imports = [f"lib{item['product']}.dll.a" for item in packages] if windows and shared else names
    env = os.environ.copy()
    for variable in ("CPATH", "C_INCLUDE_PATH", "LIBRARY_PATH", "LD_LIBRARY_PATH", "LD_PRELOAD"):
        env.pop(variable, None)

    with tempfile.TemporaryDirectory(prefix="xcron SDK ") as directory:
        workspace = Path(directory)
        includes = workspace / "include"
        shutil.copytree(root / "include", includes)
        shutil.copytree(product / "include", includes, dirs_exist_ok=True)
        app = Path("examples/restart_catchup/main.c")
        gate = Path("tests/interop/restart_interrupt_gate.c")
        for source in (app, gate):
            target = workspace / source
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(product / source, target)
        for name in set(names + imports):
            shutil.copy2(package / name, workspace / name)
        flags = ["-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-I", "include",
                 "-DXCRON_MODULE_XCRON", "-DXRT_MODULE_FILE_WHOLE",
                 "-include", "xcron/features.h", "-include", "xrt/features.h"]
        if shared:
            flags.extend("-D" + item["shared_define"] for item in packages)
        libs = ["./" + name for name in imports]
        libs.extend("-l" + lib for lib in manifest["system_libraries"])
        if not windows:
            libs.extend(("-pthread", "-lm"))
            if shared:
                libs.append("-Wl,-rpath,$ORIGIN")

        runtime = workspace / "relocated APP"
        runtime.mkdir()
        for source, stem in ((app, "restart"), (gate, "interrupt")):
            name = stem + suffix
            subprocess.run([compiler, *flags, str(source), *libs, "-o", name],
                           cwd=workspace, env=env, check=True, timeout=45)
            (workspace / name).rename(runtime / name)
        if shared:
            for name in names:
                (workspace / name).rename(runtime / name)
        needed = {}
        for stem in ("restart", "interrupt"):
            name = stem + suffix
            headers = subprocess.check_output([objdump, "-p", name], cwd=runtime, env=env, text=True, timeout=15)
            dependencies = set(re.findall(r"^\s*(?:DLL Name:|NEEDED)\s+(\S+)", headers, re.MULTILINE))
            assert dependencies & owned_libraries == (owned_libraries if shared else set()), dependencies
            needed[stem] = sorted(dependencies)
        report = report.resolve()
        subprocess.run([sys.executable, "-B", str(Path(__file__).with_name("run_restart_catchup.py")),
                        str(runtime / ("restart" + suffix)), str(report),
                        "--interrupt-program", str(runtime / ("interrupt" + suffix))],
                       cwd=runtime, env=env, check=True, timeout=60)
        result = json.loads(report.read_bytes())
        result.update(kind=kind, imports=needed, package_metadata_sha256=sha256(metadata),
                      artifacts={name: sha256(package / name) for name in sorted(set(names + imports))},
                      app_sha256=sha256(runtime / ("restart" + suffix)),
                      interrupt_sha256=sha256(runtime / ("interrupt" + suffix)))
        report.write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("package", type=Path, help="static or shared package directory containing packages.json")
    parser.add_argument("report", type=Path)
    parser.add_argument("--compiler", default="gcc")
    parser.add_argument("--objdump", default="objdump")
    arguments = parser.parse_args()
    verify(arguments.package.resolve(), arguments.compiler, arguments.objdump, arguments.report)
