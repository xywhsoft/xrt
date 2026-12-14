#!/usr/bin/env python3

"""验证发布状态文档与模块清单保持一致。"""

from __future__ import annotations

import json
import re
from pathlib import Path
import unittest


ROOT = Path(__file__).resolve().parents[1]
CORE_MANIFEST = "config/modules.json"
XHTTP_MANIFEST = "extlibs/xhttp/config/modules.json"
HTTP_MANIFESTS = (
	XHTTP_MANIFEST,
	"extlibs/xhttp-client/config/modules.json",
	"extlibs/xhttp-server/config/modules.json",
	"extlibs/xhttp-policy/config/modules.json",
)



def _manifest(path: str = CORE_MANIFEST) -> dict:
	"""读取发布状态测试共用的模块清单。"""

	return json.loads(
		(ROOT / path).read_text(encoding="utf-8")
	)



def _developing_modules(manifest: dict) -> set[str]:
	"""返回尚缺真实运行证据的模块。"""

	return {
		module["name"] for module in manifest["modules"]
		if module["state"] == "developing"
	}



def _linux_dependency_closure(modules: dict, requested: set[str]) -> set[str]:
	"""展开 Linux 实际依赖，区分 io_uring 与普通运行门禁。"""

	pending = list(requested)
	selected: set[str] = set()
	while pending:
		name = pending.pop()
		if name in selected:
			continue
		selected.add(name)
		module = modules[name]
		pending.extend(module["depends"])
		pending.extend(module.get("platform_depends", {}).get("linux", []))
	return selected



class ReleaseStatusTest(unittest.TestCase):
	"""验证 developing 模块不会从公开发布边界中消失。"""

	def test_developing_modules_are_exact(self) -> None:
		"""状态文档列出的全部待验证节点必须与清单精确相等。"""

		expected = set().union(*(
			_developing_modules(_manifest(path))
			for path in (CORE_MANIFEST, *HTTP_MANIFESTS)
		))
		text = (ROOT / "docs" / "RELEASE_STATUS.md").read_text(
			encoding="utf-8"
		)
		section = text.split("## 待验证模块", 1)[1].split("\n## ", 1)[0]
		actual = set(re.findall(r"^- `([^`]+)`$", section, re.MULTILINE))

		self.assertEqual(actual, expected)



	def test_developing_modules_have_linux_runtime_gate(self) -> None:
		"""待验证节点必须进入对应的 Linux 运行或后端编译门禁。"""

		core = _manifest(CORE_MANIFEST)
		http = [_manifest(path) for path in HTTP_MANIFESTS]
		modules = {
			module["name"]: module
			for manifest in (core, *http)
			for module in manifest["modules"]
		}
		developing = _developing_modules(core)
		for manifest in http:
			developing.update(_developing_modules(manifest))
		uring_developing = {
			name for name in developing
			if "net_port_uring" in _linux_dependency_closure(modules, {name})
		}
		expected = set(uring_developing)
		expected.update(
			module["name"] for manifest in http for module in manifest["modules"]
			if module["name"].endswith("_uring_tests")
		)
		workflow = (ROOT / ".github" / "workflows" / "ci.yml").read_text(
			encoding="utf-8"
		)
		marker = "- name: Compile Linux io_uring network and TLS gates"
		self.assertIn(marker, workflow)
		section = workflow.split(marker, 1)[1].split("\n      - name:", 1)[0]
		# GitHub 托管 runner 通过 seccomp 禁用 io_uring（EPERM），
		# 此门禁在托管环境只保留编译与链接证据；运行证据由支持
		# io_uring 的环境（自托管 runner 或本机）承担并记录于
		# RELEASE_STATUS。环境限制说明必须随门禁保留。
		self.assertIn("io_uring", section)
		self.assertIn("--no-run", section)
		match = re.search(r"--suite\s+([a-z0-9_,]+)", section)
		self.assertIsNotNone(match)
		gated = set(match.group(1).split(","))

		self.assertFalse(gated - modules.keys())
		self.assertLessEqual(expected, gated)
		for name in gated:
			dependencies = set(modules[name]["depends"])
			dependencies.update(
				modules[name].get("platform_depends", {}).get("linux", [])
			)
			self.assertTrue(
				(name == "net_port_uring") or
				("net_port_uring" in dependencies)
			)

		marker = "- name: Run Core TLS client authentication gates"
		self.assertIn(marker, workflow)
		section = workflow.split(marker, 1)[1].split("\n      - name:", 1)[0]
		self.assertIn("matrix.runner == 'ubuntu-latest'", section)
		self.assertNotIn("--no-run", section)
		self.assertNotIn("--no-single", section)
		self.assertIn("python tools/test_tls_client_auth.py", section)
		self.assertIn("--regression", section)
		self.assertRegex(section, r"--report\s+\S+")
		match = re.search(r"--suite\s+([a-z0-9_,]+)", section)
		self.assertIsNotNone(match)
		runtime_gates = set(match.group(1).split(","))
		self.assertFalse(runtime_gates - modules.keys())
		# Keep both auth and ticket coverage even when the developing set is empty.
		self.assertLessEqual({"tls_client_auth_tests", "tls_client_resume_capacity_tests"}, runtime_gates)
		self.assertIn("tests/single/test_single_tls_client_auth_no_resume.c",
			modules["tls_client_auth_tests"]["single_tests"])
		self.assertLessEqual(
			developing - uring_developing,
			_linux_dependency_closure(modules, runtime_gates),
		)
		for name in runtime_gates:
			self.assertTrue(modules[name].get("tests"))
			self.assertTrue(modules[name].get("single_tests"))

	def test_windows_msvc_package_matrix_is_complete(self) -> None:
		"""MSVC 风格工具链必须覆盖双架构和两种发布库。"""

		workflow = (ROOT / ".github" / "workflows" / "ci.yml").read_text(
			encoding="utf-8"
		)
		section = workflow.split("  windows-msvc:\n", 1)[1].split(
			"\n  android:\n",
			1,
		)[0]

		for compiler in ("cl", "clang-cl"):
			self.assertRegex(section, rf"(?m)^          - {re.escape(compiler)}$")
		for arch in ("x64", "x86"):
			self.assertRegex(section, rf"(?m)^          - {arch}$")
		self.assertIn("--suite all", section)
		self.assertIn("--kind static", section)
		self.assertIn("--kind shared", section)
		self.assertEqual(section.count("--verify"), 2)



	def test_compiler_priority_has_explicit_ci_evidence(self) -> None:
		"""GCC、TCC、Clang 和 VC 必须按分层策略保留明确门禁。"""

		workflow = (ROOT / ".github" / "workflows" / "ci.yml").read_text(
			encoding="utf-8"
		)
		status = (ROOT / "docs" / "RELEASE_STATUS.md").read_text(
			encoding="utf-8"
		)
		gcc = workflow.split("  gcc-baseline:\n", 1)[1].split(
			"\n  tcc:\n", 1
		)[0]
		tcc = workflow.split("  tcc:\n", 1)[1].split(
			"\n  clang:\n", 1
		)[0]
		clang = workflow.split("  clang:\n", 1)[1].split(
			"\n  native:\n", 1
		)[0]

		self.assertIn("container: gcc:12", gcc)
		self.assertIn("--compiler gcc", gcc)
		self.assertIn("--kind static --verify", gcc)
		self.assertIn("runs-on: ubuntu-24.04", tcc)
		self.assertIn("tcc version 0.9.27", tcc)
		self.assertIn("--compiler tcc", tcc)
		self.assertIn("--kind static --verify", tcc)
		self.assertIn("runs-on: ubuntu-24.04", clang)
		self.assertIn("clang-18 --version", clang)
		self.assertIn("--compiler clang-18", clang)
		self.assertIn("--kind static --verify", clang)
		self.assertIn("--kind shared --verify", clang)
		self.assertNotIn("continue-on-error: true", clang)
		self.assertNotIn("  xlang:\n", workflow)
		self.assertIn("`GCC > TCC > Clang > VC`", status)



	def test_android_matrix_uses_explicit_target(self) -> None:
		"""Android 交叉编译不能按 Linux 宿主选择依赖和输出目录。"""

		workflow = (ROOT / ".github" / "workflows" / "ci.yml").read_text(
			encoding="utf-8"
		)
		section = workflow.split("  android:\n", 1)[1].split(
			"\n  ios:\n",
			1,
		)[0]

		self.assertIn("--target-platform android", section)
		self.assertIn("out/android-cc/native-android/core,net", section)
		self.assertNotIn("out/android-cc/native/core,net", section)



if __name__ == "__main__":
	unittest.main()
