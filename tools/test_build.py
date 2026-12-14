#!/usr/bin/env python3

"""验证 XRT 构建脚本的模块选择边界。"""

from __future__ import annotations

import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))
import amalgamate as xrt_amalgamate
import build as xrt_build
import generate_extension_features as xrt_extension_features
import generate_features as xrt_features
import xrt_manifest


CORE_TEST = "tests/single/test_single.c"
SELECTION_TEST = "tests/single/test_single_module_selection.c"



class ManifestDependencyTest(unittest.TestCase):
	"""验证扩展产品可以声明清晰、可递归的跨扩展依赖。"""

	def _write_manifest(
		self,
		root: Path,
		name: str,
		dependencies: list[str],
	) -> Path:
		"""写入一份只用于依赖图测试的最小扩展清单。"""

		path = root / "extlibs" / name / "config" / "modules.json"
		path.parent.mkdir(parents=True, exist_ok=True)
		path.write_text(json.dumps({
			"dependency_manifests": dependencies,
			"modules": [{
				"name": name,
				"feature": None,
				"depends": [],
				"sources": [],
				"tests": [],
			}],
		}),
			encoding="utf-8",
		)
		return path

	def test_dependencies_expand_before_product_once(self) -> None:
		"""递归依赖必须稳定去重，并把最终产品保持在列表末尾。"""

		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			(root / "config").mkdir()
			(root / "config" / "modules.json").write_text(
				'{"modules": [{"name": "core", "feature": null}]}',
				encoding="utf-8",
			)
			xhttp = self._write_manifest(root, "xhttp", [])
			xws = self._write_manifest(
				root,
				"xws",
				["extlibs/xhttp/config/modules.json"],
			)
			paths = xrt_manifest.expand_manifest_paths([xws, xhttp], root)

		self.assertEqual([xhttp.resolve(), xws.resolve()], paths)

	def test_dependency_cycle_is_rejected(self) -> None:
		"""清单循环必须在进入模块闭包前给出确定错误。"""

		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			(root / "config").mkdir()
			(root / "config" / "modules.json").write_text(
				'{"modules": [{"name": "core", "feature": null}]}',
				encoding="utf-8",
			)
			left = self._write_manifest(
				root,
				"left",
				["extlibs/right/config/modules.json"],
			)
			self._write_manifest(
				root,
				"right",
				["extlibs/left/config/modules.json"],
			)
			with self.assertRaisesRegex(ValueError, "dependency cycle"):
				xrt_manifest.expand_manifest_paths([left], root)

	def test_dependency_asset_collection_is_validated(self) -> None:
		"""聚合节点只能收集明确支持的测试资产类型。"""

		with tempfile.TemporaryDirectory() as temporary:
			path = Path(temporary) / "modules.json"
			path.write_text(json.dumps({
				"modules": [{
					"name": "invalid",
					"feature": None,
					"collect_dependency_assets": ["sources"],
				}],
			}), encoding="utf-8")

			with self.assertRaisesRegex(ValueError, "only accepts"):
				xrt_manifest.load_manifest(path)

	def test_all_exclude_macro_is_validated(self) -> None:
		"""MODULE_ALL 排除宏必须是可用于预处理器的公开宏名。"""

		with tempfile.TemporaryDirectory() as temporary:
			path = Path(temporary) / "modules.json"
			path.write_text(json.dumps({
				"modules": [{
					"name": "invalid",
					"feature": "XRT_FEATURE_INVALID",
					"all_exclude_macro": "invalid macro",
				}],
			}), encoding="utf-8")

			with self.assertRaisesRegex(ValueError, "uppercase C macro"):
				xrt_manifest.load_manifest(path)



class FeaturePlatformDependencyTest(unittest.TestCase):
	"""验证特性头与构建器使用相同的平台依赖回退规则。"""

	def test_posix_fallback_covers_unspecified_platforms(self) -> None:
		"""POSIX 回退应覆盖未显式声明的 Linux、BSD 和未知平台。"""

		condition = xrt_features._platform_test("posix", {
			"windows": [],
			"macos": [],
			"posix": ["file"],
		})

		self.assertIn("defined(__linux__)", condition)
		self.assertIn("defined(__FreeBSD__)", condition)
		self.assertIn("!defined(_WIN32)", condition)
		self.assertNotIn("\t(defined(_WIN32))", condition)
		self.assertNotIn(
			"\t(defined(__APPLE__) && defined(__MACH__))",
			condition,
		)

	def test_explicit_platform_keeps_direct_condition(self) -> None:
		"""显式平台依赖不得被 POSIX 回退条件扩大。"""

		self.assertEqual(
			xrt_features._platform_test("linux", {"linux": ["epoll"]}),
			"defined(__linux__) && !defined(__ANDROID__)",
		)

	def test_android_is_distinct_from_linux(self) -> None:
		"""Android 不得意外启用只在普通 Linux 验证过的依赖。"""

		self.assertEqual(
			xrt_features._platform_test("android", {"android": ["epoll"]}),
			"defined(__ANDROID__)",
		)
		condition = xrt_features._platform_test("posix", {
			"linux": ["epoll"],
			"posix": ["select"],
		})
		self.assertIn("defined(__ANDROID__)", condition)



class FeatureAllExclusionTest(unittest.TestCase):
	"""验证 MODULE_ALL 排除只影响隐式选择。"""

	def test_explicit_module_wins_over_all_exclusion(self) -> None:
		"""显式根模块即使存在排除宏也必须继续启用。"""

		manifest = {"modules": [{
			"name": "debug",
			"feature": "XRT_FEATURE_DEBUG",
			"all_exclude_macro": "XRT_EXCLUDE_DEBUG",
			"depends": [],
		}]}
		with mock.patch.object(
			xrt_features,
			"load_manifest",
			return_value=manifest,
		):
			content = xrt_features._content()

		self.assertIn(
			"#if (defined(XRT_MODULE_ALL) && "
			"!defined(XRT_EXCLUDE_DEBUG)) || \\\n"
			"\tdefined(XRT_MODULE_DEBUG)",
			content,
		)

	def test_extension_all_uses_the_same_exclusion_contract(self) -> None:
		"""扩展模块清单不能丢失共享的 ALL 排除语义。"""

		condition = xrt_extension_features._selection_test(
			"XDEMO_MODULE_ALL",
			"XDEMO_MODULE_DEBUG",
			{"all_exclude_macro": "XDEMO_EXCLUDE_DEBUG"},
		)

		self.assertEqual(
			condition,
			"(defined(XDEMO_MODULE_ALL) && "
			"!defined(XDEMO_EXCLUDE_DEBUG)) || \\\n"
			"\tdefined(XDEMO_MODULE_DEBUG)",
		)



class AggregateAssetTest(unittest.TestCase):
	"""验证产品测试聚合不会把核心或其他扩展的资产误纳入。"""

	def test_acme_aggregate_includes_component_retirement_and_fault_probes(self) -> None:
		"""CI 的产品入口必须实际运行组件的单头故障和秘密退休探针。"""

		manifest = xrt_build.ROOT / "extlibs/xacme/config/modules.json"
		for platform in ("windows", "linux", "macos"):
			with self.subTest(platform=platform):
				plan = xrt_build._load_modules("xacme_tests", [manifest], platform=platform)
				_, _, singles, _, _, _, owners, by_name, _ = plan
				for component in ("acme_http", "acme_csr", "acme_obtain", "xacme"):
					component_plan = xrt_build._load_modules(component, [manifest], platform=platform)
					self.assertTrue(component_plan[2], component)
					self.assertTrue(set(component_plan[2]).issubset(singles), component)
				defines = xrt_build._single_test_defines(singles, owners, by_name, platform=platform)
				self.assertEqual(len(singles), len(set(singles)))
				self.assertEqual(set(defines), set(singles))
				self.assertFalse(any(path.startswith("tests/") for path in singles
					if not path.endswith("test_single_dir_create_diagnostic.c")))

	def test_service_product_commands_actually_select_documented_examples(self) -> None:
		"""A passing empty root suite must not masquerade as example execution."""

		for product in ("xredis", "xcron", "xrpc", "xmqtt"):
			manifest = xrt_build.ROOT / "extlibs" / product / "config/modules.json"
			expected = {path.relative_to(xrt_build.ROOT).as_posix()
				for path in (manifest.parent.parent / "examples").rglob("main.c")}
			if product == "xmqtt":
				# The broker examples share a directory and each has a named entry point.
				expected.update(
					f"extlibs/xmqtt/examples/server/{name}.c"
					for name in ("auth", "checkpoint", "retained_commit", "tls", "ws")
				)
			self.assertTrue(expected)
			for platform in ("windows", "linux"):
				with self.subTest(product=product, platform=platform):
					suite = f"{product}_examples"
					_, tests, singles, examples, *_ = xrt_build._load_modules(suite, [manifest], platform=platform)
					self.assertEqual(set(examples), expected)
					if suite.endswith("_examples"):
						self.assertEqual((tests, singles), ([], []))

	def test_redis_example_root_does_not_expand_library_dependencies(self) -> None:
		"""All runnable examples select their helper closure separately from the library."""

		manifest = xrt_build.ROOT / "extlibs/xredis/config/modules.json"
		for platform in ("windows", "linux"):
			with self.subTest(platform=platform):
				library = xrt_build._load_modules("xredis", [manifest], platform=platform)
				helper = xrt_build._load_modules("xredis_tls_auth_examples", [manifest], platform=platform)
				examples = xrt_build._load_modules("xredis_examples", [manifest], platform=platform)
				self.assertNotIn("XRT_FEATURE_TLS_IDENTITY_RSA", library[4])
				self.assertIn("XRT_FEATURE_TLS_IDENTITY_RSA", examples[4])
				self.assertEqual(set(examples[0]), set(library[0]) | set(helper[0]))
				self.assertEqual(examples[1:3], ([], []))

	def test_collects_only_same_product_dependency_assets(self) -> None:
		"""聚合节点应收集闭包内同前缀模块，并保留显式根资产。"""

		core = {
			"name": "core",
			"_module_prefix": "XRT_MODULE_",
		}
		feature = {
			"name": "feature",
			"_module_prefix": "XDEMO_MODULE_",
		}
		aggregate = {
			"name": "demo_tests",
			"_module_prefix": "XDEMO_MODULE_",
			"collect_dependency_assets": ["tests", "single_tests"],
		}
		assets = xrt_build._asset_modules(
			[core, feature, aggregate],
			[aggregate],
		)

		self.assertEqual(assets["tests"], [aggregate, feature])
		self.assertEqual(assets["single_tests"], [aggregate, feature])
		self.assertEqual(assets["examples"], [aggregate])

	def test_runtime_capability_exclusions_match_each_selector_form(self) -> None:
		"""能力受限平台应能透明排除路径、文件名或名称 glob。"""

		tests = [
			"tests/network/test_net_port_uring.c",
			"tests/network/test_net_file.c",
			"tests/network/test_net_tcp.c",
		]
		self.assertEqual(
			xrt_build._exclude_tests(
				tests,
				["*uring*", "test_net_file.c"],
			),
			["tests/network/test_net_tcp.c"],
		)
		self.assertEqual(
			xrt_build._exclude_tests(tests, ["test_net_tcp"]),
			tests[:2],
		)

	def test_platform_assets_are_filtered_after_collection(self) -> None:
		"""平台专用后端资产不能泄漏到其他平台的 all 门禁。"""

		portable = {
			"name": "portable",
			"_module_prefix": "XRT_MODULE_",
		}
		windows = {
			"name": "windows_tests",
			"_module_prefix": "XRT_MODULE_",
			"asset_platforms": ["windows"],
		}
		posix = {
			"name": "posix_tests",
			"_module_prefix": "XRT_MODULE_",
			"asset_platforms": ["posix"],
		}
		assets = xrt_build._asset_modules(
			[portable, windows, posix],
			[portable, windows, posix],
			platform="linux",
		)

		self.assertEqual(assets["tests"], [portable, posix])

	def test_platform_owner_blocks_aggregate_duplicate(self) -> None:
		"""聚合节点不得让平台专属测试从通用列表重新漏入。"""

		aggregate = {
			"tests": ["test_portable.c", "test_iocp.c"],
		}
		windows = {
			"tests": ["test_iocp.c"],
			"asset_platforms": ["windows"],
		}

		self.assertEqual(
			xrt_build._asset_paths(
				[aggregate, windows],
				[aggregate],
				"tests",
				platform="linux",
			),
			["test_portable.c"],
		)

	def test_android_uses_epoll_without_uring(self) -> None:
		"""Android 网络引擎应保留 epoll/select，但不能继承 io_uring。"""

		(
			sources, _tests, _single_tests, _examples, _defines, _links,
			_test_modules, _by_name, _include_dirs,
		) = xrt_build._load_modules("net_engine", platform="android")

		self.assertIn("src/network/port_epoll.c", sources)
		self.assertIn("src/network/port_select.c", sources)
		self.assertNotIn("src/network/port_uring.c", sources)



class ExternalRunnerTest(unittest.TestCase):
	"""验证交叉编译测试通过显式 runner 执行。"""

	def test_runner_receives_executable_as_last_argument(self) -> None:
		"""构建器不得让 runner 猜测产物目录或测试文件名。"""

		path = xrt_build.ROOT / "out" / "target" / "test_case"
		with mock.patch.object(xrt_build.subprocess, "run") as run:
			xrt_build._run(path, ["python3", "tools/run_adb.py"])

		run.assert_called_once_with(
			["python3", "tools/run_adb.py", str(path)],
			cwd=xrt_build.ROOT,
			check=True,
		)



class AmalgamateLicenseTest(unittest.TestCase):
	"""验证单头文件始终携带仓库许可声明。"""

	def test_license_banner_uses_authoritative_license(self) -> None:
		"""许可注释必须逐行来自根目录 LICENSE，而不是维护副本。"""

		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			(root / "LICENSE").write_text(
				"MIT License\n\nCopyright test\n",
				encoding="utf-8",
			)
			with mock.patch.object(xrt_amalgamate, "ROOT", root):
				banner = xrt_amalgamate._license_banner()

		self.assertEqual(
			banner,
			"/*\n * MIT License\n *\n * Copyright test\n */\n",
		)



class AmalgamateContractTest(unittest.TestCase):
	"""验证单头生成不会吞掉依赖或修改只读检查目标。"""

	def test_implementation_guard_has_clean_continuations(self) -> None:
		"""多所有者实现的续行只能包含条件，不得注入额外运算符。"""

		self.assertEqual(
			xrt_amalgamate._guard_begin(("XRT_FEATURE_A",)),
			"#if defined(XRT_FEATURE_A)\n",
		)
		self.assertEqual(
			xrt_amalgamate._guard_begin((
				"XRT_FEATURE_A",
				"XRT_FEATURE_B",
			)),
			"#if defined(XRT_FEATURE_A) || \\\n"
			"\tdefined(XRT_FEATURE_B)\n",
		)

	def test_extension_declarations_require_external_core(self) -> None:
		"""扩展声明只包含自身公共头，核心声明必须预先提供。"""
		output, content = xrt_amalgamate._declaration_content([
			Path("extlibs/xruntime/config/modules.json"),
		])
		self.assertEqual(output, xrt_amalgamate.ROOT / "single/extlibs/xruntime_decl.h")
		self.assertNotIn("#include <xrt.h>", content)
		self.assertNotIn("#define XRT_DECLARATIONS 1", content)
		self.assertNotIn("public: include/xrt/", content)
		self.assertIn("#define XRUNTIME_DECLARATIONS 1", content)
		self.assertIn("requires XRT", content)
		self.assertLess(content.index("feature selection:"),
			content.index("public: extlibs/xruntime/include/xrt/runtime_call.h"))

	def test_core_implementation_is_unconditional(self) -> None:
		"""Core 实现必须始终存在，不能要求调用方选择模块。"""

		core = {
			"name": "core",
			"feature": None,
			"depends": [],
			"platform_depends": {},
			"internal_headers": ["src/internal/core.h"],
			"sources": ["src/core.c"],
		}
		guards = xrt_amalgamate._implementation_guards([core])

		self.assertIsNone(guards["src/internal/core.h"])
		self.assertIsNone(guards["src/core.c"])

	def test_shared_implementation_uses_owner_union(self) -> None:
		"""共享实现只在任一真实功能启用时进入翻译单元。"""

		modules = [
			{
				"name": "core",
				"feature": None,
				"depends": [],
				"platform_depends": {},
				"internal_headers": [],
				"sources": [],
			},
			{
				"name": "feature_a",
				"feature": "XRT_FEATURE_A",
				"depends": ["core"],
				"platform_depends": {},
				"internal_headers": ["src/internal/shared.h"],
				"sources": ["src/shared.c"],
			},
			{
				"name": "feature_b",
				"feature": "XRT_FEATURE_B",
				"depends": ["core"],
				"platform_depends": {},
				"internal_headers": ["src/internal/shared.h"],
				"sources": ["src/shared.c"],
			},
		]
		guards = xrt_amalgamate._implementation_guards(modules)

		self.assertEqual(
			guards["src/shared.c"],
			("XRT_FEATURE_A", "XRT_FEATURE_B"),
		)

	def test_support_implementation_uses_nearest_features(self) -> None:
		"""无公开宏支撑模块必须由最近的可选择使用者激活。"""

		modules = [
			{
				"name": "core",
				"feature": None,
				"depends": [],
				"platform_depends": {},
				"internal_headers": [],
				"sources": [],
			},
			{
				"name": "support",
				"feature": None,
				"depends": ["core"],
				"platform_depends": {},
				"internal_headers": ["src/internal/support.h"],
				"sources": ["src/support.c"],
			},
			{
				"name": "feature_a",
				"feature": "XRT_FEATURE_A",
				"depends": ["support"],
				"platform_depends": {},
				"internal_headers": [],
				"sources": [],
			},
			{
				"name": "aggregate",
				"feature": None,
				"depends": ["support"],
				"platform_depends": {},
				"internal_headers": [],
				"sources": [],
			},
			{
				"name": "feature_b",
				"feature": "XRT_FEATURE_B",
				"depends": ["aggregate"],
				"platform_depends": {},
				"internal_headers": [],
				"sources": [],
			},
		]
		guards = xrt_amalgamate._implementation_guards(modules)

		self.assertEqual(
			guards["src/support.c"],
			("XRT_FEATURE_A", "XRT_FEATURE_B"),
		)

	def test_missing_local_include_is_rejected(self) -> None:
		"""被展开规则识别的本地头必须已经登记到清单。"""

		with tempfile.TemporaryDirectory() as temporary:
			root = Path(temporary)
			(root / "src").mkdir()
			(root / "src/main.c").write_text(
				"#include <xrt/missing.h>\n",
				encoding="utf-8",
			)
			with mock.patch.object(xrt_amalgamate, "ROOT", root), \
				self.assertRaisesRegex(ValueError, "missing.h"):
				xrt_amalgamate._validate_local_includes(
					["src/main.c"],
					set(),
				)

	def test_check_rejects_stale_feature_header_first(self) -> None:
		"""特性头过期时不能用同样过期的内容误判单头为最新。"""

		with mock.patch.object(
			xrt_amalgamate, "check_features", return_value=False
		), mock.patch.object(
			xrt_amalgamate, "_content"
		) as content, mock.patch.object(
			xrt_amalgamate, "_declaration_content"
		) as declarations:
			errors = {}
			self.assertFalse(xrt_amalgamate.check(errors=errors))
			self.assertEqual(errors, {xrt_amalgamate.CORE_FEATURES: "xrt features"})
			content.assert_not_called()
			declarations.assert_not_called()

	def test_check_is_read_only(self) -> None:
		"""检查过期生成物只返回失败，不覆盖调用方文件。"""

		with tempfile.TemporaryDirectory() as temporary:
			output = Path(temporary) / "xrt.h"
			declarations = Path(temporary) / "xrt_decl.h"
			output.write_text("old\n", encoding="utf-8")
			declarations.write_text("old declarations\n", encoding="utf-8")
			with mock.patch.object(
				xrt_amalgamate, "check_features", return_value=True
			), mock.patch.object(
					xrt_amalgamate,
					"_content",
					return_value=(output, "new\n"),
				), mock.patch.object(
					xrt_amalgamate,
					"_declaration_content",
					return_value=(declarations, "new declarations\n"),
				):
				errors = {}
				self.assertFalse(xrt_amalgamate.check(errors=errors))
				self.assertEqual(errors, {
					output: "xrt implementation",
					declarations: "xrt declarations",
				})
				self.assertEqual(output.read_text(encoding="utf-8"), "old\n")
				self.assertEqual(declarations.read_text(encoding="utf-8"), "old declarations\n")
				output.write_bytes(b"new\n")
				declarations.write_bytes(b"new declarations\n")
				self.assertTrue(xrt_amalgamate.check())

	def test_declaration_header_has_no_implementation(self) -> None:
		"""声明单头必须复用公共头且不携带内部实现。"""

		output, content = xrt_amalgamate._declaration_content()

		self.assertEqual(output.name, "xrt_decl.h")
		self.assertIn("#define XRT_DECLARATIONS 1", content)
		self.assertIn("public: include/xrt/core.h", content)
		self.assertNotIn("XRT_IMPLEMENTATION_ONCE", content)
		self.assertNotIn("source: src/", content)
		self.assertIn("#define XRT_MODULE_ALL 1", content)
		self.assertIn("#undef XRT_MODULE_ALL", content)
		self.assertIn(
			"#if defined(XRT_FEATURE_MEMORY_DEBUG) && !defined(XRT_DECLARATIONS)",
			content,
		)

	def test_xruntime_overlay_has_independent_single_contract(self) -> None:
		"""扩展单头必须先解析扩展宏，并使用独立实现边界。"""

		manifest = (
			xrt_amalgamate.ROOT / "extlibs" / "xruntime" /
			"config" / "modules.json"
		)
		output, content = xrt_amalgamate._content([manifest])

		self.assertEqual(output.name, "xruntime.h")
		self.assertIn("#define XRUNTIME_SINGLE_HEADER 1", content)
		self.assertIn("#if defined(XRUNTIME_IMPLEMENTATION)", content)
		self.assertNotIn("public: include/xrt/", content)
		self.assertNotIn("source: src/", content)
		self.assertNotIn("#define XRT_SINGLE_HEADER 1", content)
		self.assertIn("requires XRT", content)
		self.assertNotIn("../../../../src/internal", content)

	def test_xruntime_single_owner_uses_extension_namespace(self) -> None:
		"""产品聚合测试必须按显式 owner 选择最小扩展闭包。"""

		manifest = (
			xrt_build.ROOT / "extlibs" / "xruntime" /
			"config" / "modules.json"
		)
		(
			_, _, single_tests, _, _, _, test_modules, by_name, _,
		) = xrt_build._load_modules("xruntime", [manifest])
		defines = xrt_build._single_test_defines(
			single_tests,
			test_modules,
			by_name,
		)
		test = (
			"extlibs/xruntime/tests/single/"
			"test_single_runtime_type.c"
		)
		self.assertEqual(
			defines[test],
			["XRUNTIME_MODULE_RUNTIME_TYPE"],
		)

	def test_declaration_selection_restores_existing_state(self) -> None:
		"""完整声明的临时模块选择必须保留调用方已有宏。"""

		macros = ["XRT_FEATURE_ALPHA", "XRT_MODULE_ALL"]
		excludes = ["XRT_EXCLUDE_MEMORY_DEBUG"]
		begin = xrt_amalgamate._declaration_selection_begin(
			macros,
			exclude_macros=excludes,
		)
		end = xrt_amalgamate._declaration_selection_end(macros, excludes)

		self.assertIn(
			"#if !defined(XRT_FEATURE_ALPHA)",
			begin,
		)
		self.assertIn(
			"#if defined(XRT_DECLARATIONS_RESTORE_XRT_MODULE_ALL)",
			begin,
		)
		self.assertIn(
			"#if defined(XRT_DECLARATIONS_RESTORE_XRT_FEATURE_ALPHA)",
			end,
		)
		self.assertIn("#undef XRT_FEATURE_ALPHA", end)
		self.assertIn("#undef XRT_EXCLUDE_MEMORY_DEBUG", begin)
		self.assertIn("#define XRT_EXCLUDE_MEMORY_DEBUG 1", end)




class SingleTestDefinesTest(unittest.TestCase):
	"""验证单头测试归属与需要注入的模块宏彼此独立。"""

	def test_unconditional_core_needs_no_macro(self) -> None:
		"""无条件编入单头文件的基础层允许拥有空宏集合。"""

		core = {
			"name": "core",
			"feature": None,
			"depends": [],
			"single_tests": [CORE_TEST],
		}
		result = xrt_build._single_test_defines(
			[CORE_TEST], [core], {"core": core}
		)

		self.assertEqual(result[CORE_TEST], [])

	def test_feature_module_injects_owner_macro(self) -> None:
		"""功能模块测试必须得到对应的公开模块宏。"""

		feature = {
			"name": "string_split",
			"feature": "XRT_FEATURE_STRING_SPLIT",
			"depends": [],
			"single_tests": [CORE_TEST],
		}
		result = xrt_build._single_test_defines(
			[CORE_TEST], [feature], {"string_split": feature}
		)

		self.assertEqual(result[CORE_TEST], ["XRT_MODULE_STRING_SPLIT"])

	def test_source_selected_macro_is_not_injected_twice(self) -> None:
		"""测试源码已经声明模块宏时不再通过命令行重复注入。"""

		feature = {
			"name": "string_split",
			"feature": "XRT_FEATURE_STRING_SPLIT",
			"depends": [],
			"single_tests": [SELECTION_TEST],
		}
		result = xrt_build._single_test_defines(
			[SELECTION_TEST], [feature], {"string_split": feature}
		)

		self.assertEqual(result[SELECTION_TEST], [])

	def test_aggregate_uses_feature_dependencies(self) -> None:
		"""无功能宏的聚合节点必须穿透到真实功能根模块。"""

		feature = {
			"name": "string_split",
			"feature": "XRT_FEATURE_STRING_SPLIT",
			"depends": [],
			"single_tests": [],
		}
		aggregate = {
			"name": "string_tests",
			"feature": None,
			"depends": ["string_split"],
			"single_tests": [CORE_TEST],
		}
		result = xrt_build._single_test_defines(
			[CORE_TEST],
			[aggregate],
			{"string_split": feature, "string_tests": aggregate},
		)

		self.assertEqual(result[CORE_TEST], ["XRT_MODULE_STRING_SPLIT"])

	def test_unclaimed_test_is_rejected(self) -> None:
		"""不属于所选模块清单的单头测试必须明确失败。"""

		with self.assertRaisesRegex(ValueError, "no selected owner"):
			xrt_build._single_test_defines([CORE_TEST], [], {})



class CompilerFlagsTest(unittest.TestCase):
	"""验证通用编译参数和链接专用参数保持清晰边界。"""

	def test_mingw_x86_windows_target(self) -> None:
		for arch, cc in (("x86", "gcc"), ("native", "i686-w64-mingw32-gcc")):
			for flags in ([], ["-D_WIN32_WINNT=0x0A00"], ["-D_WIN32_WINNT=0x0501"]):
				options = xrt_build._compile_options(cc, arch, [], flags, "windows")
				self.assertEqual([f for f in options if f.startswith("-D_WIN32_WINNT")],
					flags or ["-D_WIN32_WINNT=0x0601"])
		for platform, arch in (("linux", "x86"), ("windows", "x64")):
			self.assertNotIn("-D_WIN32_WINNT=0x0601",
				xrt_build._compile_options("gcc", arch, [], [], platform))

	@unittest.skipUnless(sys.platform.startswith("linux") and shutil.which("gcc"),
		"Linux GCC unavailable")
	def test_linux_single_implementation_include_order(self) -> None:
		stdio = "#include <stdio.h>\n"
		impl = '#define XRT_IMPLEMENTATION\n#include "single/xrt.h"\n'
		full = "#define XRT_MODULE_JSON\n"
		only_io = "#define XRT_MODULE_JSON_READ\n#define XRT_MODULE_JSON_WRITE\n"
		decl = ('#include "single/xrt_decl.h"\n'
			'#ifdef _GNU_SOURCE\n#error declaration header changed feature selection\n#endif\n')
		for mode, source, flags in (
			("implementation first", full + impl + stdio, []),
			("system first", stdio + full + impl, ["-D_GNU_SOURCE", "-D_FILE_OFFSET_BITS=64"]),
			("memory only", stdio + only_io + impl, []),
			("declarations", stdio + decl, []),
		):
			with self.subTest(mode=mode):
				result = subprocess.run(["gcc", "-std=c11", "-Wall", "-Wextra", "-Werror",
					"-pthread", *flags, "-x", "c", "-fsyntax-only", "-"], input=source,
					text=True, cwd=xrt_build.ROOT, capture_output=True)
				self.assertEqual(result.returncode, 0, result.stderr)

	@unittest.skipUnless(shutil.which("i686-w64-mingw32-gcc"), "MinGW i686 unavailable")
	def test_i686_single_implementation_target(self) -> None:
		source = '#define XRT_IMPLEMENTATION\n#include "single/xrt.h"\n'
		for flags, mode in (([], "default"), (["-D_WIN32_WINNT=0x0A00"], "higher"),
				(["-D_WIN32_WINNT=0x0501"], "unsupported")):
			probe = source
			if mode == "higher":
				probe += "#if _WIN32_WINNT != 0x0A00\n#error target changed\n#endif\n"
			result = subprocess.run(["i686-w64-mingw32-gcc", "-std=c11", "-Werror",
				*flags, "-x", "c", "-fsyntax-only", "-"], input=probe, text=True,
				cwd=xrt_build.ROOT, capture_output=True)
			if mode == "unsupported":
				self.assertNotEqual(result.returncode, 0)
				self.assertIn("XRT needs SRWLock and FLS", result.stderr)
			else:
				self.assertEqual(result.returncode, 0, result.stderr)

	def test_link_command_receives_both_flag_groups(self) -> None:
		"""编译参数参与最终链接，链接参数只追加到链接命令。"""

		with tempfile.TemporaryDirectory() as temporary, \
			mock.patch.object(xrt_build, "ROOT", Path(temporary)), \
			mock.patch.object(xrt_build, "_run_compiler") as run:
			root = Path(temporary)
			(root / "main.c").write_text(
				"int main(void) { return 0; }\n",
				encoding="utf-8",
			)
			xrt_build._compile_program(
				"fake-gcc",
				"native",
				"main.c",
				[],
				[],
				[],
				root / "main",
				["-fsanitize=address"],
				["-Wl,--gc-sections"],
			)

		command = run.call_args.args[0]
		self.assertIn("-fsanitize=address", command)
		self.assertIn("-Wl,--gc-sections", command)



class ResponseArgumentTest(unittest.TestCase):
	"""验证 GNU 与 MSVC 响应文件不会混淆绝对路径和选项。"""

	def test_posix_absolute_path_with_spaces_is_quoted(self) -> None:
		"""POSIX 的 `/` 是路径根，不能按 MSVC 选项原样写出。"""

		self.assertEqual(
			xrt_build._response_argument("/tmp/xrt objects/core.o"),
			'"/tmp/xrt objects/core.o"',
		)

	def test_msvc_path_option_preserves_backslashes(self) -> None:
		"""MSVC 路径选项按 Windows 命令行规则编码。"""

		self.assertEqual(
			xrt_build._response_argument(
				"/OUT:C:\\xrt release\\xrt.dll",
				True,
			),
			'"/OUT:C:\\xrt release\\xrt.dll"',
		)
		self.assertEqual(
			xrt_build._response_argument("/nologo", True),
			"/nologo",
		)

	def test_gnu_argument_preserves_macro_quotes_and_backslashes(self) -> None:
		import shlex

		argument = r'-DAUDIT_TEXT="A\\B"'
		self.assertEqual(shlex.split(xrt_build._response_argument(argument)), [argument])

	def test_msvc_macro_is_quoted_even_without_spaces(self) -> None:
		self.assertEqual(
			xrt_build._response_argument(r'/DVALUE="a\b"', True),
			r'/DVALUE=\"a\b\"',
		)

	def test_response_syntax_uses_driver_name(self) -> None:
		"""绝对 GNU 编译器路径仍使用 GNU 词法。"""

		self.assertFalse(
			xrt_build._response_uses_msvc_syntax("/usr/bin/clang")
		)
		self.assertTrue(
			xrt_build._response_uses_msvc_syntax("C:/LLVM/bin/clang-cl.exe")
		)



class ObjectCacheTest(unittest.TestCase):
	"""验证对象缓存只重建受实现或共享头文件影响的编译单元。"""

	def setUp(self) -> None:
		"""建立不调用真实编译器的最小源码树。"""

		self.temporary = tempfile.TemporaryDirectory()
		self.root = Path(self.temporary.name)
		(self.root / "include").mkdir()
		(self.root / "src").mkdir()
		(self.root / "src/a.c").write_text("int a;\n", encoding="utf-8")
		(self.root / "src/b.c").write_text("int b;\n", encoding="utf-8")
		(self.root / "include/x.h").write_text("#define X 1\n", encoding="utf-8")
		self.forced = self.root / "forced #$.inc"
		self.forced.write_text("#define FORCED 1\n", encoding="utf-8")
		self.compiler = self.root / "fake-gcc.exe"
		self.compiler.write_bytes(b"compiler")
		self.object_dir = self.root / "objects"
		self.commands: list[list[str]] = []
		self.fail_compile = False

	def tearDown(self) -> None:
		"""释放临时源码树。"""

		self.temporary.cleanup()

	def compile(self, extra_cflags: list[str] | None = None) -> list[Path]:
		"""记录编译命令并生成足以复用的占位对象。"""

		def run(command: list[str], response: Path, **kwargs) -> None:
			self.assertIsInstance(response, Path)
			scan = "-M" in command
			if not scan:
				self.commands.append(command)
			source = Path(command[-1] if scan else command[command.index("-c") + 1])
			paths = [source]
			if source.name == "a.c":
				shadow = self.root / "src/x.h"
				paths.append(shadow if shadow.is_file() else self.root / "include/x.h")
				if "-include" in command:
					paths.append(self.forced)
			if not scan:
				Path(command[-1]).write_bytes(b"\n".join(path.read_bytes() for path in paths))
			if self.fail_compile and not scan:
				raise subprocess.CalledProcessError(1, command)
			if "-MF" in command:
				words = [
					path.as_posix().replace("$", "$$").replace("#", r"\#").replace(" ", r"\ ")
					for path in paths
				]
				Path(command[command.index("-MF") + 1]).write_text(
					"C:/object.o: " + " \\\n  ".join(words) + "\nignored.h:\n", encoding="utf-8",
				)
			return subprocess.CompletedProcess(command, 0)

		with mock.patch.object(xrt_build, "ROOT", self.root), \
			mock.patch.object(xrt_build, "_run_compiler", run):
			return xrt_build._compile_objects(
				str(self.compiler),
				"native",
				["src/a.c", "src/b.c"],
				[],
				self.object_dir,
				False,
				extra_cflags,
			)

	def test_source_change_rebuilds_one_object(self) -> None:
		"""单个实现变化不能使整个套件对象缓存失效。"""

		self.compile()
		self.commands.clear()
		(self.root / "src/a.c").write_text("int a = 1;\n", encoding="utf-8")
		self.compile()

		self.assertEqual(len(self.commands), 1)
		self.assertTrue(self.commands[0][self.commands[0].index("-c") + 1].endswith("a.c"))

	def test_header_change_rebuilds_dependent_objects(self) -> None:
		self.compile()
		self.commands.clear()
		(self.root / "include/unused.h").write_text("#define X 3\n", encoding="utf-8")
		self.compile()
		self.assertEqual(self.commands, [])
		(self.root / "include/x.h").write_text("#define X 2\n", encoding="utf-8")
		self.compile()
		self.assertEqual(len(self.commands), 1)

	def test_new_higher_priority_header_invalidates_cached_object(self) -> None:
		before = self.compile()
		self.commands.clear()
		shadow = self.root / "src/x.h"
		shadow.write_text("#define X 8\n", encoding="utf-8")
		after = self.compile()
		self.assertEqual(len(self.commands), 1)
		self.assertNotEqual(before[0], after[0])
		self.assertEqual(before[1], after[1])
		shadow.unlink()
		self.assertEqual(self.compile(), before)

	def test_forced_include_invalidates_cached_object(self) -> None:
		flags = ["-include", str(self.forced)]
		before = self.compile(flags)
		self.commands.clear()
		self.assertEqual(before, self.compile(flags))
		self.assertEqual(self.commands, [])
		self.forced.write_text("#define FORCED 2\n", encoding="utf-8")
		after = self.compile(flags)
		self.assertEqual(len(self.commands), 1)
		self.assertNotEqual(before[0], after[0])
		self.assertEqual(before[1], after[1])
		self.assertIn(b"FORCED 1", before[0].read_bytes())
		self.assertIn(b"FORCED 2", after[0].read_bytes())

	def test_compiler_flag_change_rebuilds_all_objects(self) -> None:
		before = self.compile()
		self.commands.clear()
		after = self.compile(["-fsanitize=address"])
		self.assertEqual(len(self.commands), 2)
		self.assertNotEqual(before[0].parent, after[0].parent)
		self.commands.clear()
		self.assertEqual(before, self.compile())
		self.assertEqual(self.commands, [])

	def test_coverage_keeps_companion_paths(self) -> None:
		before = self.compile(["--coverage"])
		self.commands.clear()
		self.assertEqual(before, self.compile(["--coverage"]))
		self.assertEqual(before[0], self.object_dir / "src__a.o")
		self.assertEqual(len(self.commands), 2)

	def test_failed_compile_preserves_previous_object(self) -> None:
		before = self.compile()
		original = before[0].read_bytes()
		source = self.root / "src/a.c"
		source.write_text("int a = 2;\n", encoding="utf-8")
		self.fail_compile = True
		with self.assertRaises(subprocess.CalledProcessError):
			self.compile()
		self.assertEqual(before[0].read_bytes(), original)
		source.write_text("int a;\n", encoding="utf-8")
		self.assertEqual(before, self.compile())

	def test_msvc_dependency_file(self) -> None:
		depfile = self.root / "object.d"
		depfile.write_text(
			'{"Version":"1.2","Data":{"Source":"src/a.c","Includes":["forced #$.inc"]}}',
			encoding="utf-8-sig",
		)
		with mock.patch.object(xrt_build, "ROOT", self.root):
			self.assertEqual(
				xrt_build._dependency_paths(depfile, msvc_json=True),
				[self.root / "src/a.c", self.forced],
			)



class BuildPlanTest(unittest.TestCase):
	def test_same_basename_does_not_alias_and_unique_name_is_preserved(self):
		root = Path("build-products")
		result = xrt_build._artifact_outputs(root, {
			"test": ["tests/case.c", "tests/plain.c"],
			"single": ["some/Case.c", "other/Case.c"],
		}, "windows")
		self.assertEqual(len({str(path).casefold() for path in result.values()}), 4)
		self.assertEqual(result["test", "tests/plain.c"], root / "plain.exe")

	def test_rejects_empty_after_exclusions(self):
		with mock.patch.object(sys, "argv", ["build.py", "--suite", "core", "--no-single",
				"--no-examples", "--exclude-test", "*"]), \
			mock.patch.object(xrt_build, "_compiler", return_value="gcc"), \
			mock.patch.object(xrt_build, "_compile_program") as compile_program, \
			self.assertRaises(SystemExit) as raised:
			xrt_build.main()
		self.assertEqual(raised.exception.code, 2)
		compile_program.assert_not_called()


class TrimDependencyTest(unittest.TestCase):
	"""验证裁剪依赖探针能够一次报告全部缺失守卫。"""

	def test_unrelated_compiler_error_is_not_a_dependency_guard(self) -> None:
		self.assertFalse(xrt_build._trim_guard_diagnostic(
			'file.c:7: error: #error "UNRELATED compiler failure"', "FEATURE_A", "FEATURE_B"
		))
		self.assertTrue(xrt_build._trim_guard_diagnostic(
			'file.c:7: error: #error "XRT_DEPENDENCY:FEATURE_A:FEATURE_B"', "FEATURE_A", "FEATURE_B"
		))

	def test_collects_all_missing_guards(self) -> None:
		"""多个缺失直接依赖不能被首个失败提前遮蔽。"""

		dependency_a = {
			"name": "dependency_a",
			"feature": "XRT_FEATURE_DEPENDENCY_A",
			"depends": [],
		}
		dependency_b = {
			"name": "dependency_b",
			"feature": "XRT_FEATURE_DEPENDENCY_B",
			"depends": [],
		}
		target = {
			"name": "target",
			"feature": "XRT_FEATURE_TARGET",
			"depends": ["dependency_a", "dependency_b"],
		}
		by_name = {
			"dependency_a": dependency_a,
			"dependency_b": dependency_b,
			"target": target,
		}

		with tempfile.TemporaryDirectory() as temporary, \
			mock.patch.object(
				xrt_build,
				"_run_compiler",
				return_value=mock.Mock(returncode=0),
			) as run, self.assertRaises(SystemExit) as raised:
			xrt_build._check_trim_dependencies(
				"fake-gcc",
				"native",
				[target],
				by_name,
				Path(temporary),
			)

		message = str(raised.exception)
		self.assertIn("target -> dependency_a", message)
		self.assertIn("target -> dependency_b", message)
		self.assertEqual(run.call_count, 3)



if __name__ == "__main__":
	unittest.main()
