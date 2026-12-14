#!/usr/bin/env python3

"""按模块编译并运行 XRT 测试。"""

from __future__ import annotations

import argparse
from fnmatch import fnmatchcase
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

from amalgamate import generate
from xrt_manifest import (
	ASSET_PLATFORMS,
	MANIFEST,
	dependency_closure,
	expand_manifest_paths,
	load_manifest,
	module_dependencies,
	platform_name,
)


ROOT = Path(__file__).resolve().parents[1]
TEST_ASSET_FIELDS = ("tests", "single_tests", "examples")



def _suite_output_name(suite: str) -> str:
	"""为长模块组合生成可读且稳定的短输出目录名。"""

	if len(suite) <= 64:
		return suite

	requested = [
		name.strip() for name in suite.split(",") if name.strip()
	]
	prefix = requested[0][:32]
	digest = hashlib.sha256(suite.encode("utf-8")).hexdigest()[:12]
	return f"{prefix}+{len(requested) - 1}-{digest}"



def _asset_modules(
	modules: list[dict],
	selected: list[dict],
	platform: str | None = None,
) -> dict[str, list[dict]]:
	"""展开聚合节点声明的同产品测试资产，同时隔离核心与其他扩展。"""

	platform = platform_name() if platform is None else platform
	result = {field: list(selected) for field in TEST_ASSET_FIELDS}
	for root in selected:
		for field in root.get("collect_dependency_assets", []):
			for module in modules:
				if module["_module_prefix"] != root["_module_prefix"]:
					continue
				if module not in result[field]:
					result[field].append(module)
	for field in TEST_ASSET_FIELDS:
		result[field] = [
			module for module in result[field]
			if not module.get("asset_platforms") or
				platform in module["asset_platforms"] or
				(
					("posix" in module["asset_platforms"]) and
					(platform != "windows")
				)
		]
	return result



def _asset_paths(
	modules: list[dict],
	owners: list[dict],
	field: str,
	platform: str | None = None,
) -> list[str]:
	"""汇总资产，并让平台专属所有权覆盖聚合节点中的重复登记。"""

	platform = platform_name() if platform is None else platform
	blocked = {
		asset
		for module in modules
		if module.get("asset_platforms") and
			platform not in module["asset_platforms"] and
			not (
				("posix" in module["asset_platforms"]) and
				(platform != "windows")
			)
		for asset in module.get(field, [])
	}
	return list(dict.fromkeys(
		asset
		for module in owners
		for asset in module.get(field, [])
		if asset not in blocked
	))



def _load_modules(
	suite: str,
	overlays: list[Path] | None = None,
	platform: str | None = None,
) -> tuple[
	list[str], list[str], list[str], list[str], list[str], list[str],
	list[dict], dict[str, dict], list[str],
]:
	"""读取核心与可选扩展清单，返回测试根模块的完整依赖闭包。"""

	platform = platform_name() if platform is None else platform
	manifest = load_manifest(MANIFEST)
	all_modules = [
		{
			**module,
			"_module_prefix": manifest.get("module_prefix", "XRT_MODULE_"),
		}
		for module in manifest["modules"]
	]
	include_dirs: list[str] = []
	for path in overlays or []:
		overlay = load_manifest(path)
		all_modules.extend({
			**module,
			"_module_prefix": overlay["module_prefix"],
		} for module in overlay["modules"])
		include_dirs.extend(overlay.get("include_dirs", []))
	by_name = {module["name"]: module for module in all_modules}
	if len(by_name) != len(all_modules):
		raise SystemExit("core and extension manifests contain duplicate modules")
	if suite == "all":
		requested = list(by_name)
	else:
		requested = list(dict.fromkeys(
			name.strip() for name in suite.split(",") if name.strip()
		))
	if not requested:
		raise SystemExit("suite cannot be empty")
	unknown = [name for name in requested if name not in by_name]
	if unknown:
		raise SystemExit(f"unknown suite: {','.join(unknown)}")

	modules = dependency_closure(requested, all_modules, platform=platform)
	selected = modules if suite == "all" else [by_name[name] for name in requested]
	asset_modules = _asset_modules(modules, selected, platform=platform)
	test_module_ids = {
		id(module)
		for field in TEST_ASSET_FIELDS
		for module in asset_modules[field]
	}
	test_modules = [
		module
		for module in modules
		if id(module) in test_module_ids
	]

	sources: list[str] = []
	tests: list[str] = []
	single_tests: list[str] = []
	examples: list[str] = []
	defines: list[str] = []
	links: list[str] = []
	for module in modules:
		sources.extend(module["sources"])
		if module.get("feature") is not None:
			defines.append(module["feature"])
		platform_links = module.get("link_libraries", {})
		links.extend(platform_links.get(platform,
			platform_links.get("posix", [])))
	tests = _asset_paths(
		modules, asset_modules["tests"], "tests", platform=platform,
	)
	single_tests = _asset_paths(
		modules,
		asset_modules["single_tests"],
		"single_tests",
		platform=platform,
	)
	examples = _asset_paths(
		modules,
		asset_modules["examples"],
		"examples",
		platform=platform,
	)
	return (
		list(dict.fromkeys(sources)),
		list(dict.fromkeys(tests)),
		list(dict.fromkeys(single_tests)),
		list(dict.fromkeys(examples)),
		list(dict.fromkeys(defines)),
		list(dict.fromkeys(links)),
		test_modules,
		by_name,
		list(dict.fromkeys(include_dirs)),
	)



def _test_matches(test: str, selector: str) -> bool:
	"""按清单路径、文件名或不带扩展名的名称匹配一个测试。"""

	normalized = selector.replace("\\", "/")
	path = Path(test)
	return normalized in {
		test.replace("\\", "/"),
		path.name,
		path.stem,
	}



def _select_tests(
	tests: list[str],
	selector: str | None,
	start: str | None,
) -> list[str]:
	"""选择单个测试，或从指定测试起保留后续回归序列。"""

	if (selector is not None) and (start is not None):
		raise SystemExit("--test and --start-test cannot be used together")
	if (selector is None) and (start is None):
		return tests
	target = selector if selector is not None else start
	matches = [
		index for index, test in enumerate(tests)
		if _test_matches(test, target)
	]
	if not matches:
		raise SystemExit(f"unknown test in suite: {target}")
	if len(matches) != 1:
		raise SystemExit(f"ambiguous test in suite: {target}")
	if selector is not None:
		return [tests[matches[0]]]
	return tests[matches[0]:]



def _exclude_tests(tests: list[str], patterns: list[str]) -> list[str]:
	"""按清单路径、文件名或无扩展名名称排除显式测试集合。"""

	if not patterns:
		return tests
	normalized_patterns = [pattern.replace("\\", "/") for pattern in patterns]
	result: list[str] = []
	for test in tests:
		path = Path(test)
		candidates = (
			test.replace("\\", "/"),
			path.name,
			path.stem,
		)
		if any(
			fnmatchcase(candidate, pattern)
			for pattern in normalized_patterns
			for candidate in candidates
		):
			continue
		result.append(test)
	return result



def _single_owner_macros(
	module: dict,
	by_name: dict[str, dict],
	seen: set[str],
	platform: str | None = None,
) -> list[str]:
	"""穿过测试聚合节点，返回真实功能根模块宏。"""

	name = module["name"]
	if name in seen:
		return []
	seen.add(name)
	if module.get("feature") is not None:
		return [module.get("_module_prefix", "XRT_MODULE_") + name.upper()]
	macros: list[str] = []
	for dependency in module_dependencies(module, platform=platform):
		macros.extend(_single_owner_macros(
			by_name[dependency], by_name, seen, platform
		))
	return list(dict.fromkeys(macros))



def _single_test_defines(
	single_tests: list[str],
	test_modules: list[dict],
	by_name: dict[str, dict],
	platform: str | None = None,
) -> dict[str, list[str]]:
	"""为每个单头入口选择清单声明的真实功能根模块宏。"""

	result: dict[str, list[str]] = {}
	for test in single_tests:
		claimed = False
		owners: list[str] = []
		for module in test_modules:
			if test in module.get("single_tests", []):
				claimed = True
				owner_name = module.get(
					"single_test_owners", {}
				).get(test)
				owner = module if owner_name is None else by_name[owner_name]
				owners.extend(_single_owner_macros(
					owner, by_name, set(), platform,
				))
		if not claimed:
			raise ValueError(f"single-header test has no selected owner: {test}")
		source = (ROOT / test).read_text(encoding="utf-8")
		result[test] = [
			owner for owner in dict.fromkeys(owners)
			if f"#define {owner}" not in source
		]
	return result



def _compiler(name: str) -> str:
	"""查找请求的 C 编译器。"""

	path = shutil.which(name)
	if path is None:
		raise SystemExit(f"compiler not found: {name}")
	return path



def _compile_options(
	compiler: str,
	arch: str,
	defines: list[str],
	extra_cflags: list[str] | None = None,
	platform: str | None = None,
) -> list[str]:
	"""生成所有编译单元共用的编译参数。"""

	platform = platform_name() if platform is None else platform
	name = Path(compiler).stem.lower()
	options: list[str] = []
	if "tcc" in name:
		options.append("-Wall")
	else:
		options.extend(["-std=c11", "-Wall", "-Wextra", "-Werror"])
		if platform == "macos":
			# -std=c11 严格 ISO 模式会隐藏 Darwin 的 BSD 类型与 MAP_ANONYMOUS，
			# 统一恢复 _DARWIN_C_SOURCE，与单头前言保持一致。
			options.append("-D_DARWIN_C_SOURCE")
	if arch == "x86":
		options.append("-m32")
	elif arch == "x64":
		options.append("-m64")
	options.extend(f"-D{item}" for item in defines)
	options.extend(["-I", str(ROOT / "include")])
	if platform != "windows":
		options.append("-pthread")
	options.extend(extra_cflags or [])
	if (platform == "windows" and "tcc" not in name
			and (arch == "x86" or name.startswith("i686-"))
			and not any(flag.startswith(("-D_WIN32_WINNT", "-DWINVER")) for flag in options)):
		options.append("-D_WIN32_WINNT=0x0601")
	return options



def _object_environment(compiler: str, options: list[str]) -> str:
	"""隔离编译选项和隐式工具链环境不同的对象。"""

	compiler_path = Path(compiler).resolve()
	compiler_stat = compiler_path.stat()
	settings = [
		"depfile-v2",
		sys.platform,
		str(compiler_path),
		str(compiler_stat.st_size),
		str(compiler_stat.st_mtime_ns),
		*options,
		*(os.environ.get(name) for name in (
			"PATH", "CPATH", "C_INCLUDE_PATH", "COMPILER_PATH", "GCC_EXEC_PREFIX",
			"SDKROOT", "MACOSX_DEPLOYMENT_TARGET", "SOURCE_DATE_EPOCH", "TCCDIR",
			"INCLUDE", "CL", "_CL_", "VSCMD_ARG_TGT_ARCH",
		)),
	]
	return hashlib.sha256(json.dumps(settings).encode()).hexdigest()



def _dependency_paths(depfile: Path, msvc_json: bool = False) -> list[Path]:
	"""读取预处理器报告的源文件和包含文件。"""

	if msvc_json:
		data = json.loads(depfile.read_text(encoding="utf-8-sig"))["Data"]
		return [ROOT / path for path in [data["Source"], *data["Includes"]]]
	line = re.sub(r"\\\n", " ", depfile.read_text(encoding="utf-8")).splitlines()[0]
	parts = re.split(r":[ \t]", line, maxsplit=1)
	if len(parts) != 2:
		raise ValueError("invalid compiler dependency file")
	words = re.findall(r"(?:\\[ \t#\\]|[^\s])+", parts[1])
	return list(dict.fromkeys(
		ROOT / re.sub(r"\\([ \t#\\])", r"\1", word.replace("$$", "$"))
		for word in words
	))



def _dependency_hash(
	path: Path,
	memo: dict[Path, tuple[tuple[int, ...], str]],
	started: int | None = None,
) -> str:
	"""在一轮构建中只读取一次内容一致的公共头文件。"""

	def stat_key() -> tuple[int, ...]:
		info = path.stat()
		return info.st_size, info.st_mtime_ns, info.st_ctime_ns, info.st_ino

	key = stat_key()
	if started is not None and max(key[1:3]) > started:
		raise ValueError("dependency changed during compilation")
	cached = memo.get(path)
	if cached is not None and cached[0] == key:
		return cached[1]
	digest = hashlib.sha256(path.read_bytes()).hexdigest()
	if stat_key() != key:
		raise ValueError("dependency changed while reading")
	memo[path] = (key, digest)
	return digest



def _response_argument(argument: str, msvc: bool = False) -> str:
	"""按驱动器语法生成一个不会丢失路径边界的响应文件参数。"""

	if msvc:
		return subprocess.list2cmdline([argument])
	return '"' + argument.replace("\\", "\\\\").replace('"', '\\"') + '"'



def _response_uses_msvc_syntax(command: str) -> bool:
	"""识别使用 MSVC 响应文件词法的编译器和归档器。"""

	name = Path(command).stem.lower()
	return name in {
		"cl",
		"clang-cl",
		"lib",
		"link",
		"lld-link",
		"llvm-lib",
	}



def _run_compiler(
	command: list[str],
	response_path: Path,
	*,
	check: bool = True,
	capture: bool = False,
	quiet: bool = False,
) -> subprocess.CompletedProcess[str]:
	"""启动编译器，并用响应文件承载过长的编译参数。"""

	actual = command
	use_response = len(subprocess.list2cmdline(command)) >= 24000
	response = None
	try:
		if use_response:
			response_path.parent.mkdir(parents=True, exist_ok=True)
			msvc = _response_uses_msvc_syntax(command[0])
			with tempfile.NamedTemporaryFile(
				mode="w", encoding="utf-8", dir=response_path.parent,
				prefix=response_path.stem + "-", suffix=".rsp", delete=False,
			) as stream:
				response = Path(stream.name)
				for item in command[1:]:
					stream.write(_response_argument(item, msvc) + "\n")
			actual = [command[0], "@" + str(response)]
			if not quiet:
				print("[build]", *actual, f"arguments={len(command) - 1}")
		elif not quiet:
			print("[build]", " ".join(command))
		return subprocess.run(
			actual,
			cwd=ROOT,
			check=check,
			stdout=subprocess.PIPE if capture else None,
			stderr=subprocess.STDOUT if capture else None,
			text=capture,
		)
	finally:
		if response is not None:
			response.unlink(missing_ok=True)



def _artifact_outputs(out_dir: Path, groups: dict[str, list[str]], platform: str) -> dict[tuple[str, str], Path]:
	"""Keep existing unambiguous output names; isolate collisions across all asset kinds."""

	entries = []
	counts: dict[str, int] = {}
	for kind, sources in groups.items():
		for source in sources:
			path = Path(source)
			name = "_".join(path.with_suffix("").parts[-3:]) if kind == "example" else path.stem
			counts[name.casefold()] = counts.get(name.casefold(), 0) + 1
			entries.append((kind, source, name))
	outputs = {}
	used = set()
	suffix = ".exe" if platform == "windows" else ""
	for kind, source, name in entries:
		if counts[name.casefold()] != 1:
			digest = hashlib.sha256(Path(source).as_posix().encode("utf-8")).hexdigest()[:16]
			path = out_dir / "by-source" / kind / (name[:32] + "-" + digest + suffix)
		else:
			path = out_dir / (name + suffix)
		key = str(path).casefold()
		if key in used:
			raise ValueError(f"duplicate build output: {path}")
		used.add(key)
		outputs[kind, source] = path
	return outputs


def _compile_objects(
	compiler: str,
	arch: str,
	sources: list[str],
	defines: list[str],
	object_dir: Path,
	rebuild: bool,
	extra_cflags: list[str] | None = None,
	platform: str | None = None,
) -> list[Path]:
	"""按编译器报告的依赖复用已完成的对象。"""

	options = _compile_options(
		compiler, arch, defines, extra_cflags, platform,
	)
	return _compile_dependency_objects(compiler, options, sources, object_dir, rebuild)


def _scan_dependencies(
	compiler: str, options: list[str], source: Path, cache: Path,
) -> set[Path] | None:
	"""Re-resolve includes before reuse; a depfile from yesterday cannot detect shadowing."""

	with tempfile.TemporaryDirectory(prefix=".scan-", dir=cache) as scratch:
		depfile = Path(scratch) / "unit.d"
		result = _run_compiler(
			[compiler, *options, "-M", "-MT", "xrt-deps", "-MF", str(depfile), str(source)],
			depfile.with_suffix(".rsp"), check=False, capture=True, quiet=True,
		)
		if result.returncode == 0:
			try:
				return set(_dependency_paths(depfile))
			except (OSError, ValueError, IndexError):
				pass
	return None


def _compile_dependency_objects(
	compiler: str, options: list[str], sources: list[str], object_dir: Path, rebuild: bool,
) -> list[Path]:
	driver = Path(compiler).stem.lower()
	msvc = driver in {"cl", "clang-cl"}
	suffix = ".obj" if msvc else ".o"
	# gcov and similar tools derive companion filenames from the object path.
	# These builds must produce their side effects on every invocation.
	side_effect_flags = (
		"--coverage", "-fprofile-", "-ftest-coverage", "-gsplit-dwarf",
		"-save-temps", "-MJ", "-fdump-",
	)
	if not msvc and any(option.startswith(side_effect_flags) for option in options):
		object_dir.mkdir(parents=True, exist_ok=True)
		objects = []
		for source in sources:
			output = object_dir / ("__".join(Path(source).with_suffix("").parts) + ".o")
			command = [compiler, *options, "-c", str(ROOT / source), "-o", str(output)]
			_run_compiler(command, output.with_suffix(".rsp"))
			objects.append(output)
		return objects

	cache = object_dir / _object_environment(compiler, options)[:24]
	cache.mkdir(parents=True, exist_ok=True)
	objects = []
	memo: dict[Path, tuple[tuple[int, ...], str]] = {}
	compiled = 0
	# Reuse requires a supported dependency-only invocation. Other drivers
	# still compile normally, but stale depfiles cannot authorize reuse.
	cacheable = not msvc and "tcc" not in driver and not any(
		option.startswith("@") for option in options
	)
	for source in sources:
		source_path = ROOT / source
		# The old checkout-path digest leaked into the static archive member name.
		source_id = Path(source).as_posix()
		name = source_path.stem[:24] + "-" + hashlib.sha256(source_id.encode("utf-8")).hexdigest()[:16]
		stamp_path = cache / (name + ".json")
		if cacheable and not rebuild:
			try:
				object_name, dependencies = json.loads(stamp_path.read_text(encoding="utf-8"))
				output = cache / object_name
				if str(source_path) in dependencies and output.is_file() and all(
					_dependency_hash(Path(path), memo) == digest
					for path, digest in dependencies.items()
				) and _scan_dependencies(compiler, options, source_path, cache) == set(map(Path, dependencies)):
					objects.append(output)
					continue
			except (OSError, ValueError, TypeError, AttributeError):
				pass

		with tempfile.TemporaryDirectory(prefix=".compile-", dir=cache) as scratch:
			unit = Path(scratch) / ("unit" + suffix)
			depfile = unit.with_suffix(".d")
			if driver == "cl":
				flags = ["/sourceDependencies", str(depfile)]
			elif driver == "clang-cl":
				flags = ["/clang:-MD", "/clang:-MF", "/clang:" + str(depfile)]
			else:
				flags = ["-MD", "-MF", str(depfile)]
			if msvc:
				flags += ["/c", str(source_path), f"/Fo{unit}"]
			else:
				flags += ["-c", str(source_path), "-o", str(unit)]
			started = time.time_ns()
			_run_compiler([compiler, *options, *flags], unit.with_suffix(".rsp"))
			ident = hashlib.sha256(unit.read_bytes()).hexdigest()[:24]
			output = cache / (f"{name}-{ident}{suffix}")
			if not output.is_file():
				try:
					unit.replace(output)
				except PermissionError:
					if not output.is_file():
						raise
			if cacheable:
				try:
					paths = _dependency_paths(depfile, msvc_json=driver == "cl")
					if source_path in paths:
						paths = dict.fromkeys([source_path, *paths])
						dependencies = {str(path): _dependency_hash(path, memo, started) for path in paths}
						stamp = unit.with_suffix(".json")
						stamp.write_text(json.dumps([output.name, dependencies]), encoding="utf-8")
						stamp.replace(stamp_path)
				except (OSError, ValueError, IndexError, KeyError, TypeError):
					# Unsupported depfiles or moving inputs still leave a usable object.
					pass
		objects.append(output)
		compiled += 1
	if compiled < len(objects):
		print(
			f"[reuse] objects={len(objects) - compiled} "
			f"rebuilt={compiled} dir={object_dir}"
		)
	return objects



def _compile_program(
	compiler: str,
	arch: str,
	source: str,
	objects: list[Path],
	defines: list[str],
	links: list[str],
	output: Path,
	extra_cflags: list[str] | None = None,
	extra_ldflags: list[str] | None = None,
	platform: str | None = None,
) -> None:
	"""编译一个入口文件并链接已经生成的套件对象。"""

	command = [
		compiler,
		*_compile_options(
			compiler, arch, defines, extra_cflags, platform,
		),
	]
	command.append(str(ROOT / source))
	command.extend(str(item) for item in objects)
	platform = platform_name() if platform is None else platform
	if platform != "windows":
		command.append("-lm")
	command.extend(f"-l{item}" for item in links)
	command.extend(extra_ldflags or [])
	command.extend(["-o", str(output)])

	output.parent.mkdir(parents=True, exist_ok=True)
	_run_compiler(command, output.with_suffix(output.suffix + ".rsp"))



def _run(path: Path, runner: list[str] | None = None) -> None:
	"""运行一个测试程序。"""

	try:
		label = path.relative_to(ROOT)
	except ValueError:
		label = path
	print("[test]", label)
	command = [str(path)] if not runner else [*runner, str(path)]
	subprocess.run(command, cwd=ROOT, check=True)



def _module_features(
	name: str,
	by_name: dict[str, dict],
	platform: str | None = None,
) -> list[str]:
	"""返回一个模块完整依赖闭包中的裁剪宏。"""

	modules = dependency_closure(
		[name], list(by_name.values()), platform=platform,
	)
	return [
		module["feature"] for module in modules
		if module.get("feature") is not None
	]




def _trim_guard_diagnostic(diagnostics: str, feature: str, dependency: str) -> bool:
	"""Accept direct markers and legacy explicit dependency #error diagnostics."""

	marker = f"XRT_DEPENDENCY:{feature}:{dependency}"
	for line in diagnostics.splitlines():
		if not re.search(r"\berror(?:\s+C\d+)?\s*:", line, re.IGNORECASE):
			continue
		if marker in line:
			return True
		# Legacy headers name concepts rather than feature macros. Never accept
		# implicit declarations, syntax errors, a fatal include error, etc.
		if re.search(
			r'\berror\s*:\s*(?:#error\s+)?["\'].*\b(?:requires?|needs?|depends?|dependencies)\b',
			line, re.IGNORECASE,
		):
			return True
	return False


def _check_trim_dependencies(
	compiler: str,
	arch: str,
	modules: list[dict],
	by_name: dict[str, dict],
	output_dir: Path,
	extra_cflags: list[str] | None = None,
	probe_header: str = "xrt.h",
	platform: str | None = None,
) -> None:
	"""验证每个模块的完整宏闭包可编译，缺少直接依赖时必须失败。"""

	probe = ROOT / "tests" / "trim" / "test_feature_dependencies.c"
	probe_cflags = list(extra_cflags or [])
	probe_cflags.append(
		f"-DXRT_TRIM_PROBE_HEADER=<{probe_header}>"
	)
	missing_guards: list[str] = []
	bad_diagnostics: list[str] = []
	checked = 0
	output_dir.mkdir(parents=True, exist_ok=True)
	for module in modules:
		feature = module.get("feature")
		if feature is None:
			continue
		features = _module_features(module["name"], by_name, platform)
		positive = output_dir / f"{module['name']}__positive.o"
		command = [
			compiler, *_compile_options(
				compiler,
				arch,
				[
					module.get("_module_prefix", "XRT_MODULE_") +
					module["name"].upper()
				],
				probe_cflags,
				platform,
			),
			"-c", str(probe), "-o", str(positive),
		]
		_run_compiler(command, positive.with_suffix(".o.rsp"))
		checked += 1
		print(f"[trim-pass] module={module['name']}")

		for dependency in module_dependencies(module, platform=platform):
			dependency_feature = by_name[dependency].get("feature")
			if dependency_feature is None:
				continue
			broken = [item for item in features if item != dependency_feature]
			negative = output_dir / (
				f"{module['name']}__without__{dependency}.o"
			)
			command = [
				compiler,
				*_compile_options(
					compiler, arch, broken, probe_cflags, platform,
				),
				"-c", str(probe), "-o", str(negative),
			]
			result = _run_compiler(
				command,
				negative.with_suffix(".o.rsp"),
				check=False,
				capture=True,
			)
			if result.returncode == 0:
				missing_guards.append(
					f"{module['name']} -> {dependency}"
				)
				print(
					f"[trim-missing] module={module['name']} "
					f"dependency={dependency}"
				)
				continue
			if not _trim_guard_diagnostic(result.stdout or "", feature, dependency_feature):
				bad_diagnostics.append(f"{module['name']} -> {dependency}:\n{(result.stdout or '')[:1800]}")
				continue
			print(f"[trim-reject] module={module['name']} missing={dependency}")
	if not checked:
		raise SystemExit("trim: no selectable modules to check")
	if missing_guards or bad_diagnostics:
		messages = []
		if missing_guards:
			messages.append("trim dependency guards missing:\n" + "\n".join(missing_guards))
		if bad_diagnostics:
			messages.append("trim negative probe failed without a dependency guard:\n" + "\n".join(bad_diagnostics))
		raise SystemExit("\n".join(messages))



def main() -> int:
	"""执行模块化和单头文件测试。"""

	parser = argparse.ArgumentParser()
	parser.add_argument("--compiler", default="gcc")
	parser.add_argument("--arch", choices=["native", "x86", "x64"], default="native")
	parser.add_argument(
		"--target-platform",
		choices=sorted(ASSET_PLATFORMS),
		help="覆盖宿主平台，用于选择交叉编译目标的依赖与测试资产",
	)
	parser.add_argument(
		"--runner",
		nargs="+",
		help="外部测试运行器命令；本地可执行文件路径作为最后一个参数传入",
	)
	parser.add_argument(
		"--manifest",
		action="append",
		default=[],
		help="叠加一个仓库相对路径的扩展模块清单",
	)
	parser.add_argument(
		"--suite",
		default="core",
		help="模块名、逗号分隔的组合根模块，或 all",
	)
	parser.add_argument("--no-run", action="store_true")
	parser.add_argument("--no-single", action="store_true")
	parser.add_argument(
		"--no-examples",
		action="store_true",
		help="不编译或运行示例，只执行当前套件的测试门禁",
	)
	parser.add_argument("--trim-only", action="store_true")
	parser.add_argument(
		"--jobs",
		type=int,
		default=1,
		help="并行编译单头文件测试的任务数，测试仍按清单顺序运行",
	)
	parser.add_argument(
		"--rebuild",
		action="store_true",
		help="忽略对象闭包指纹并强制重新编译",
	)
	parser.add_argument(
		"--cflag",
		action="append",
		default=[],
		help="向每个编译和链接命令追加一个编译器参数",
	)
	parser.add_argument(
		"--ldflag",
		action="append",
		default=[],
		help="只向最终链接命令追加一个参数",
	)
	parser.add_argument(
		"--test",
		help="只编译并运行套件中的一个模块化测试",
	)
	parser.add_argument(
		"--start-test",
		help="从指定模块化测试开始继续套件回归",
	)
	parser.add_argument(
		"--single-test",
		help="只编译并运行套件中的一个单头文件测试",
	)
	parser.add_argument(
		"--start-single-test",
		help="从指定单头文件测试开始继续套件回归",
	)
	parser.add_argument(
		"--exclude-test",
		action="append",
		default=[],
		help="按 glob 排除模块化测试；可重复指定",
	)
	parser.add_argument(
		"--exclude-single-test",
		action="append",
		default=[],
		help="按 glob 排除单头文件测试；可重复指定",
	)
	args = parser.parse_args()
	module_selected = (args.test is not None) or (args.start_test is not None)
	single_selected = (
		(args.single_test is not None) or
		(args.start_single_test is not None)
	)
	if module_selected and single_selected:
		parser.error("模块化测试选择器不能与单头文件测试选择器同时使用")
	if args.no_single and single_selected:
		parser.error("--no-single 不能与单头文件测试选择器同时使用")
	if args.trim_only and (module_selected or single_selected):
		parser.error("--trim-only 不能与测试选择器同时使用")
	if args.jobs < 1:
		parser.error("--jobs 必须大于零")

	compiler = _compiler(args.compiler)
	target_platform = (
		platform_name() if args.target_platform is None
		else args.target_platform
	)
	try:
		overlays = expand_manifest_paths([Path(path) for path in args.manifest])
	except (OSError, ValueError) as error:
		parser.error(str(error))
	(
		sources, tests, single_tests, examples, defines, links,
		test_modules, by_name, include_dirs,
	) = _load_modules(args.suite, overlays, platform=target_platform)
	available_tests, available_single, available_examples = tests, single_tests, examples
	extra_cflags = list(args.cflag)
	for path in include_dirs:
		extra_cflags.extend(["-I", str(ROOT / path)])
	tests = _select_tests(tests, args.test, args.start_test)
	single_tests = _select_tests(
		single_tests,
		args.single_test,
		args.start_single_test,
	)
	tests = _exclude_tests(tests, args.exclude_test)
	single_tests = _exclude_tests(single_tests, args.exclude_single_test)
	if args.no_examples:
		examples = []
	if args.no_single:
		single_tests = []
	if module_selected:
		single_tests = []
		examples = []
	if single_selected:
		tests = []
		examples = []
	planned = tests if module_selected else single_tests if single_selected else tests or single_tests or examples
	if not args.trim_only and not planned:
		parser.error("no build targets remain after selection and exclusions")
	single_defines = {} if args.trim_only else _single_test_defines(
		single_tests, test_modules, by_name, platform=target_platform,
	)
	compiler_name = Path(compiler).stem.lower()
	output_arch = (
		args.arch if args.target_platform is None
		else f"{args.arch}-{target_platform}"
	)
	output_base = Path(os.environ.get("XRT_BUILD_OUT", str(ROOT / "out"))).resolve()
	out_dir = output_base / compiler_name / output_arch / _suite_output_name(args.suite)
	out_dir.mkdir(parents=True, exist_ok=True)
	if args.trim_only:
		product_manifest = load_manifest(overlays[-1]) if overlays else {}
		product = product_manifest.get("product")
		product_prefix = product_manifest.get("module_prefix")
		trim_modules: list[dict] = []
		for module in test_modules:
			if module["name"] == product:
				closure = dependency_closure(
					[module["name"]], list(by_name.values())
				)
				trim_modules.extend(
					item for item in closure
					if (
						(item.get("feature") is not None) and
						(item.get("_module_prefix") == product_prefix)
					)
				)
				continue
			trim_modules.append(module)
		trim_modules = list({
			module["name"]: module for module in trim_modules
		}.values())
		probe_header = product_manifest.get(
			"umbrella_header",
			product_manifest.get("product", "xrt") + ".h",
		)
		_check_trim_dependencies(
			compiler,
			args.arch,
			trim_modules,
			by_name,
			out_dir / "trim",
			extra_cflags,
			probe_header,
			target_platform,
		)
		print(
			f"[pass] compiler={args.compiler} arch={args.arch} "
			f"platform={target_platform} "
			f"suite={args.suite} trim=dependencies"
		)
		return 0
	outputs = _artifact_outputs(out_dir, {
		"test": available_tests, "single": available_single, "example": available_examples,
	}, target_platform)
	objects: list[Path] = []
	if tests or examples:
		objects = _compile_objects(
			compiler,
			args.arch,
			sources,
			defines,
			out_dir / "obj",
			args.rebuild,
			extra_cflags,
			target_platform,
		)

	for test in tests:
		output = outputs["test", test]
		_compile_program(
			compiler, args.arch, test, objects, defines, links, output,
			extra_cflags, args.ldflag, target_platform,
		)
		if not args.no_run:
			_run(output, args.runner)

	for example in examples:
		output = outputs["example", example]
		_compile_program(
			compiler, args.arch, example, objects, defines, links, output,
			extra_cflags, args.ldflag, target_platform,
		)
		if not args.no_run:
			_run(output, args.runner)

	if single_tests:
		generate(overlays)
		single_outputs = [outputs["single", test] for test in single_tests]
		if args.jobs == 1:
			for test, output in zip(single_tests, single_outputs):
				_compile_program(
					compiler, args.arch, test, [],
					single_defines[test], links, output,
					extra_cflags, args.ldflag,
					target_platform,
				)
		else:
			with ThreadPoolExecutor(max_workers=args.jobs) as executor:
				futures = [
						executor.submit(
							_compile_program,
							compiler,
							args.arch,
							test,
							[],
							single_defines[test],
							links,
							output,
							extra_cflags,
							args.ldflag,
							target_platform,
						)
					for test, output in zip(single_tests, single_outputs)
				]
				for future in futures:
					future.result()
		for output in single_outputs:
			if not args.no_run:
				_run(output, args.runner)

	count = len(tests) + len(single_tests) + len(examples)
	print(
		f"[pass] compiler={args.compiler} arch={args.arch} "
		f"platform={target_platform} suite={args.suite} "
		f"compiled={count} executed={0 if args.no_run else count} no_run={args.no_run}"
	)
	return 0



if __name__ == "__main__":
	raise SystemExit(main())
