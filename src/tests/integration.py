#!/usr/bin/env python3
"""End-to-end checks with real C++ compilers; scratch projects live in /tmp."""

import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

BINARY = None


class BuildirIntegration(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="buildir test '$ ")
        self.root = Path(self.temporary.name).resolve() / "project with spaces"
        (self.root / "src").mkdir(parents=True)

    def tearDown(self):
        self.temporary.cleanup()

    def put(self, path, contents):
        path = self.root / path
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(contents)
        return path

    def invoke(self, *args, success=True, env=None):
        result = subprocess.run(
            [str(BINARY), *args, "--root", str(self.root), "--jobs", "2"],
            text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            env=env, timeout=120,
        )
        if success:
            self.assertEqual(result.returncode, 0, result.stdout)
        else:
            self.assertNotEqual(result.returncode, 0, result.stdout)
        return result.stdout

    def executable(self, name):
        result = subprocess.run(
            [str(self.root / "build/bin" / name)], text=True,
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=30,
        )
        self.assertEqual(result.returncode, 0, result.stdout)
        return result.stdout

    def ninja(self, *args):
        result = subprocess.run(
            ["ninja", "-C", str(self.root / "build"), "-j", "2", *args],
            text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            timeout=120,
        )
        self.assertEqual(result.returncode, 0, result.stdout)
        return result.stdout

    def basic(self):
        self.put("src/value.a/include/value/value.h",
                 "#pragma once\nint value();\n")
        self.put("src/value.a/value.cpp",
                 "#include <value/value.h>\nint value() { return 42; }\n")
        self.put("src/app.exe/main.cpp",
                 "#include <value/value.h>\n#include <iostream>\n"
                 "int main() { std::cout << value(); }\n")

    def test_static_build_noop_and_compile_database(self):
        self.basic()
        self.invoke("build")
        self.assertEqual(self.executable("app"), "42")
        output = self.invoke("build")
        self.assertIn("0 compiled, 0 linked/archived", output)
        database = json.loads((self.root / "build/compile_commands.json").read_text())
        self.assertEqual(len(database), 2)
        self.assertTrue(all(isinstance(row["arguments"], list) for row in database))
        self.assertTrue(all(Path(row["output"]).is_file() for row in database))

    def test_directory_rename_changes_linkage(self):
        self.basic()
        self.invoke("build")
        (self.root / "src/value.a").rename(self.root / "src/value.so")
        self.invoke("build")
        graph = json.loads(self.invoke("graph", "--format", "json"))
        target = next(t for t in graph["targets"] if t["name"] == "value")
        self.assertEqual(target["kind"], "shared")
        self.assertEqual(self.executable("app"), "42")
        self.assertTrue(list((self.root / "build/lib").glob("libvalue.*")))
        self.assertIn("0 compiled, 0 linked/archived", self.invoke("build"))

    def test_header_contents_change_even_with_preserved_timestamp(self):
        self.basic()
        self.invoke("build")
        header = self.root / "src/value.a/include/value/value.h"
        stat = header.stat()
        header.write_text("#pragma once\nint value();\n// changed\n")
        os.utime(header, ns=(stat.st_atime_ns, stat.st_mtime_ns))
        self.assertIn("2 compiled", self.invoke("build"))
        self.assertEqual(self.executable("app"), "42")

    def test_unrelated_target_is_not_recompiled(self):
        self.basic()
        self.put("src/other.exe/main.cpp", "int main() { return 0; }\n")
        self.invoke("build")
        other = list((self.root / "build/obj").glob("*/other.exe/main.cpp.o"))[0]
        before = other.stat().st_mtime_ns
        self.put("src/value.a/value.cpp",
                 "#include <value/value.h>\nint value() { return 43; }\n")
        self.assertIn("1 compiled", self.invoke("build"))
        self.assertEqual(other.stat().st_mtime_ns, before)
        self.assertEqual(self.executable("app"), "43")

    def test_added_and_deleted_source_does_not_leave_archive_member(self):
        self.basic()
        self.invoke("build")
        extra = self.put("src/value.a/extra.cpp", "int extra() { return 7; }\n")
        self.invoke("build")
        archive = self.root / "build/lib/libvalue.a"
        members = subprocess.check_output(["ar", "t", str(archive)], text=True)
        self.assertIn("extra.cpp.o", members)
        extra.unlink()
        self.invoke("build")
        members = subprocess.check_output(["ar", "t", str(archive)], text=True)
        self.assertNotIn("extra.cpp.o", members)
        self.assertEqual(self.executable("app"), "42")

    def test_diamond_archive_link_order(self):
        for name in ("left", "right", "leaf"):
            self.put(f"src/{name}.a/include/{name}.h", f"int {name}();\n")
        self.put("src/leaf.a/leaf.cpp", "int leaf() { return 3; }\n")
        for name in ("left", "right"):
            self.put(f"src/{name}.a/{name}.cpp",
                     f"#include <leaf.h>\nint {name}() {{ return leaf(); }}\n")
        self.put("src/app.exe/main.cpp",
                 "#include <left.h>\n#include <right.h>\n"
                 "int main() { return left() + right() == 6 ? 0 : 1; }\n")
        self.invoke("build")
        self.executable("app")

    def test_conditional_includes_use_compiler_not_regex(self):
        for name in ("a", "b"):
            self.put(f"src/{name}.a/include/{name}.h", f"int {name}();\n")
            self.put(f"src/{name}.a/{name}.cpp", f"int {name}() {{ return 0; }}\n")
        self.put("src/app.exe/main.cpp",
                 "#if USE_B\n#include <b.h>\n"
                 "int main() { return b(); }\n#else\n#include <a.h>\n"
                 "int main() { return a(); }\n#endif\n")
        graph = json.loads(self.invoke("graph", "--format", "json"))
        self.assertEqual({t["name"] for t in graph["targets"]}, {"a", "app"})
        graph = json.loads(self.invoke("graph", "--format", "json", "-DUSE_B=1"))
        self.assertEqual({t["name"] for t in graph["targets"]}, {"b", "app"})
        self.invoke("build", "-DUSE_B=1")
        self.executable("app")

    def test_filename_dependency_marker(self):
        self.put("src/helper.a/helper.cpp", "int helper() { return 0; }\n")
        self.put("src/app.exe/main.cpp",
                 "int helper();\nint main() { return helper(); }\n")
        self.put("src/app.exe/deps/helper.dep", "")
        self.invoke("build")
        self.executable("app")

    def test_cycle_is_reported(self):
        for name, other in (("a", "b"), ("b", "a")):
            self.put(f"src/{name}.a/main.cpp", f"int {name}() {{ return 0; }}\n")
            self.put(f"src/{name}.a/deps/{other}.dep", "")
        output = self.invoke("build", "a", success=False)
        self.assertIn("dependency cycle", output)

    def test_ambiguous_library_forms_are_rejected(self):
        for form in ("a", "so"):
            self.put(f"src/value.{form}/main.cpp", "int value() { return 0; }\n")
        self.assertIn("ambiguous target", self.invoke("list", success=False))

    def test_ambiguous_public_headers_are_rejected(self):
        for name in ("a", "b"):
            self.put(f"src/{name}.a/include/same.h", "int value();\n")
            self.put(f"src/{name}.a/main.cpp", f"int {name}() {{ return 0; }}\n")
        self.assertIn("ambiguous public header", self.invoke("list", success=False))

    def test_hidden_files_do_not_conflict_in_public_header_index(self):
        self.basic()
        for target in ("value.a", "app.exe"):
            self.put(f"src/{target}/include/.DS_Store", "Finder metadata")
            self.put(f"src/{target}/include/.hidden/same.h", "ignored metadata")
        self.invoke("build")
        self.assertEqual(self.executable("app"), "42")

    def test_header_only_library(self):
        self.put("src/inline.headers/include/inline.h",
                 "#pragma once\ninline int value() { return 0; }\n")
        self.put("src/app.exe/main.cpp",
                 "#include <inline.h>\nint main() { return value(); }\n")
        self.assertIn("1 compiled", self.invoke("build"))
        self.executable("app")

    def test_private_cross_target_header_is_rejected(self):
        self.put("src/helper.a/private.h", "int helper();\n")
        self.put("src/helper.a/main.cpp", "int helper() { return 0; }\n")
        self.put("src/app.exe/main.cpp",
                 '#include "../helper.a/private.h"\n'
                 "int main() { return helper(); }\n")
        self.assertIn("private file", self.invoke("build", success=False))

    def test_corrupted_object_and_executable_are_rebuilt(self):
        self.basic()
        self.invoke("build")
        object_path = list((self.root / "build/obj").glob("*/value.a/value.cpp.o"))[0]
        object_path.write_bytes(b"not an object")
        self.assertIn("output contents changed", self.invoke("build"))
        (self.root / "build/bin/app").write_bytes(b"not an executable")
        self.assertIn("output contents changed", self.invoke("build"))
        self.assertEqual(self.executable("app"), "42")

    def test_failed_compile_preserves_previous_binary(self):
        self.basic()
        self.invoke("build")
        previous = (self.root / "build/bin/app").read_bytes()
        self.put("src/value.a/value.cpp", "this is not valid C++;\n")
        self.assertIn("command failed", self.invoke("build", success=False))
        self.assertEqual((self.root / "build/bin/app").read_bytes(), previous)
        self.put("src/value.a/value.cpp",
                 "#include <value/value.h>\nint value() { return 44; }\n")
        self.invoke("build")
        self.assertEqual(self.executable("app"), "44")

    def test_dry_run_does_not_create_build_directory(self):
        self.basic()
        self.assertIn("[PREVIEW]", self.invoke("build", "--dry-run"))
        self.assertFalse((self.root / "build").exists())

    def test_cuda_device_link_plan_without_a_toolkit(self):
        self.put("src/device.a/device.cu",
                 "__device__ int device_value() { return 0; }\n")
        self.put("src/app.exe/main.cpp", "int main() { return 0; }\n")
        self.put("src/app.exe/deps/device.dep", "")
        self.put("src/device.a/targets/cuda/sm_90", "")
        output = self.invoke("build", "--dry-run",
                             "--nvcc", "/nonexistent/test-nvcc")
        self.assertIn("-rdc=true", output)
        self.assertIn("-gencode=arch=compute_90,code=sm_90", output)
        self.assertIn("[DEVICE LINK]", output)
        self.assertIn("libdevice.a", output)
        self.assertFalse((self.root / "build").exists())

    def test_missing_cuda_toolchain_has_clear_diagnostic(self):
        self.put("src/app.exe/main.cu", "int main() { return 0; }\n")
        output = self.invoke("build", "--nvcc", "/nonexistent/test-nvcc",
                             success=False)
        self.assertIn("CUDA compiler not found", output)

    def test_examples_are_opt_in(self):
        self.put("src/app.exe/main.cpp", "int main() { return 0; }\n")
        self.put("src/examples/gpu.exe/main.cu", "int main() { return 0; }\n")
        output = self.invoke("build", "--nvcc", "/nonexistent/test-nvcc")
        self.assertIn("1 compiled", output)
        self.assertFalse((self.root / "build/bin/gpu").exists())

    def test_nested_target_boundary(self):
        self.put("src/app.exe/main.cpp",
                 "#include <helper.h>\nint main() { return helper(); }\n")
        self.put("src/app.exe/helper.a/include/helper.h", "int helper();\n")
        self.put("src/app.exe/helper.a/main.cpp", "int helper() { return 0; }\n")
        self.assertIn("2 compiled", self.invoke("build"))
        self.executable("app")
        database = json.loads((self.root / "build/compile_commands.json").read_text())
        self.assertEqual(len(database), 2)

    def test_tool_executable_content_affects_cache(self):
        self.basic()
        compiler = shutil.which(os.environ.get("CXX", "c++"))
        self.assertIsNotNone(compiler)
        wrapper = self.put("src/compiler.sh",
                           f'#!/bin/sh\nexec "{compiler}" "$@"\n')
        wrapper.chmod(0o755)
        self.invoke("build", "--cxx", str(wrapper))
        wrapper.write_text(f'#!/bin/sh\n# changed wrapper\nexec "{compiler}" "$@"\n')
        self.assertIn("2 compiled", self.invoke("build", "--cxx", str(wrapper)))

    def filesystem_compiler(self, mode):
        compiler = shutil.which(os.environ.get("CXX", "c++"))
        self.assertIsNotNone(compiler)
        runtime = self.root / "toolchain/libstdc++fs.a"
        runtime.parent.mkdir()
        name = subprocess.check_output(
            [compiler, "-print-file-name=libstdc++fs.a"], text=True).strip()
        if Path(name).is_file():
            shutil.copyfile(name, runtime)
        else:
            subprocess.run(["ar", "rcs", str(runtime)], check=True)
        log = self.root / "filesystem-probes.jsonl"
        wrapper = self.put("src/compiler.py", f"""#!{sys.executable}
import json, os, sys
from pathlib import Path
args = sys.argv[1:]
runtime = {str(runtime)!r}
if '-print-file-name=libstdc++fs.a' in args:
    print(runtime)
    sys.exit(0)
probe = any(Path(arg).name == 'filesystem.cpp' for arg in args)
if probe:
    with open({str(log)!r}, 'a') as output:
        output.write(json.dumps(args) + '\\n')
    if {mode!r} == 'broken' or ({mode!r} == 'fallback' and runtime not in args):
        print('test compiler: filesystem runtime is required', file=sys.stderr)
        sys.exit(1)
if {mode!r} == 'builtin' and '-o' in args and '-c' not in args:
    args.append(runtime)
os.execv({compiler!r}, [{compiler!r}, *args])
""")
        wrapper.chmod(0o755)
        self.put("src/app.exe/main.cpp", "#include <filesystem>\n"
                 'int main() { return std::filesystem::exists(".") ? 0 : 1; }\n')
        return compiler, wrapper, runtime, log

    def test_filesystem_runtime_probe_reuse_and_content_invalidation(self):
        compiler, wrapper, runtime, log = self.filesystem_compiler("fallback")
        self.invoke("build", "--cxx", str(wrapper))
        self.executable("app")
        probes = [json.loads(line) for line in log.read_text().splitlines()]
        self.assertEqual(len(probes), 2)
        self.assertNotIn(str(runtime), probes[0])
        self.assertIn(str(runtime), probes[1])
        state = self.root / "build/meta/targets/app.exe.state"
        self.assertIn(str(runtime), state.read_text())
        self.assertIn("0 compiled, 0 linked/archived",
                      self.invoke("build", "--cxx", str(wrapper)))
        self.ninja()
        self.assertEqual(len(log.read_text().splitlines()), 2)

        original = runtime.read_bytes()
        stat = runtime.stat()
        source = self.put("toolchain/marker.cpp", "int runtime_marker() { return 0; }\n")
        object_path = runtime.parent / "marker.o"
        subprocess.run([compiler, "-c", str(source), "-o", str(object_path)], check=True)
        subprocess.run(["ar", "rcs", str(runtime), str(object_path)], check=True)
        os.utime(runtime, ns=(stat.st_atime_ns, stat.st_mtime_ns))
        self.assertIn("0 compiled, 1 linked/archived",
                      self.invoke("build", "--cxx", str(wrapper)))
        self.assertEqual(len(log.read_text().splitlines()), 4)
        self.executable("app")
        runtime.write_bytes(original)
        os.utime(runtime, ns=(stat.st_atime_ns, stat.st_mtime_ns))
        self.assertIn("0 compiled, 0 linked/archived, 1 restored",
                      self.invoke("build", "--cxx", str(wrapper)))
        self.executable("app")

    def test_filesystem_builtin_runtime_needs_no_explicit_library(self):
        _, wrapper, runtime, log = self.filesystem_compiler("builtin")
        self.invoke("build", "--cxx", str(wrapper))
        self.executable("app")
        self.assertEqual(len(log.read_text().splitlines()), 1)
        state = self.root / "build/meta/targets/app.exe.state"
        self.assertNotIn(str(runtime), state.read_text())
        result = next((self.root / "build/meta/toolchains").glob("*/filesystem.library"))
        self.assertEqual(result.read_text(), "")
        self.invoke("build", "--cxx", str(wrapper))
        self.assertEqual(len(log.read_text().splitlines()), 1)

    def test_filesystem_link_failure_has_clear_diagnostic(self):
        _, wrapper, _, log = self.filesystem_compiler("broken")
        output = self.invoke("configure", "--cxx", str(wrapper), success=False)
        self.assertIn("C++ compiler cannot link std::filesystem", output)
        self.assertIn("filesystem runtime is required", output)
        self.assertEqual(len(log.read_text().splitlines()), 2)
        self.assertFalse((self.root / "build/build.ninja").exists())

    def test_build_directory_symlink_is_rejected(self):
        self.basic()
        outside = Path(self.temporary.name) / "outside"
        outside.mkdir()
        sentinel = outside / "keep"
        sentinel.write_text("keep")
        (self.root / "build").symlink_to(outside, target_is_directory=True)
        self.assertIn("must not be a symbolic link", self.invoke("clean", success=False))
        self.assertEqual(sentinel.read_text(), "keep")

    def test_metadata_symlink_is_rejected_without_deleting_external_files(self):
        self.basic()
        outside = Path(self.temporary.name) / "outside"
        outside.mkdir()
        sentinel = outside / "keep"
        sentinel.write_text("keep")
        (self.root / "build").mkdir()
        (self.root / "build/meta").symlink_to(outside, target_is_directory=True)
        output = self.invoke("clean", success=False)
        self.assertIn("must not be a symbolic link", output)
        self.assertEqual(sentinel.read_text(), "keep")

    def test_root_discovery_from_inside_target_source_directory(self):
        self.put("src/app.exe/src/main.cpp", "int main() { return 0; }\n")
        result = subprocess.run(
            [str(BINARY), "build"], cwd=self.root / "src/app.exe/src",
            text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            timeout=120,
        )
        self.assertEqual(result.returncode, 0, result.stdout)
        self.executable("app")

    def test_clean_and_rebuild(self):
        self.basic()
        self.invoke("build")
        self.invoke("clean")
        self.assertFalse((self.root / "build/bin/app").exists())
        self.assertIn("2 compiled", self.invoke("build"))
        self.assertEqual(self.executable("app"), "42")

    def test_configure_generates_independent_ninja_edges(self):
        self.basic()
        self.invoke("configure", "-DFEATURE=7")
        self.assertFalse((self.root / "build/bin/app").exists())
        manifest = (self.root / "build/build.ninja").read_text()
        self.assertIn("rule compile\n", manifest)
        self.assertIn("deps = gcc", manifest)
        self.assertIn("rule action\n", manifest)
        database = json.loads((self.root / "build/compile_commands.json").read_text())
        self.assertEqual(len(database), 2)
        for row in database:
            self.assertIn("-DFEATURE=7", row["arguments"])
            self.assertEqual(row["arguments"][row["arguments"].index("-MQ") + 1],
                             row["output"])
        self.ninja()
        self.assertEqual(self.executable("app"), "42")
        before = (self.root / "build/bin/app").stat().st_mtime_ns
        self.assertIn("no work to do", self.ninja("-d", "explain"))
        self.assertEqual((self.root / "build/bin/app").stat().st_mtime_ns, before)

    def test_gcc_depfiles_and_noop_with_plain_paths(self):
        with tempfile.TemporaryDirectory(prefix="buildir_plain_") as directory:
            self.root = Path(directory).resolve()
            (self.root / "src").mkdir()
            self.basic()
            self.invoke("build")
            self.assertIn(": compile ",
                          (self.root / "build/build.ninja").read_text())
            self.assertTrue((self.root / "build/.ninja_deps").is_file())
            self.assertIn("no work to do", self.ninja("-d", "explain"))
            self.assertEqual(self.executable("app"), "42")

    def test_direct_ninja_detects_preserved_timestamp_and_dependency_change(self):
        self.basic()
        self.put("src/second.a/include/second.h", "int second();\n")
        self.put("src/second.a/second.cpp", "int second() { return 0; }\n")
        self.invoke("build")
        source = self.root / "src/app.exe/main.cpp"
        stat = source.stat()
        source.write_text("#define API <second.h>\n#include API\n"
                          "int main() { return second(); }\n")
        os.utime(source, ns=(stat.st_atime_ns, stat.st_mtime_ns))
        self.ninja()
        self.executable("app")
        manifest = (self.root / "build/build.ninja").read_text()
        self.assertIn("build second: phony", manifest)
        self.assertNotIn("build value: phony", manifest)
        database = json.loads((self.root / "build/compile_commands.json").read_text())
        self.assertEqual({Path(row["file"]).name for row in database},
                         {"main.cpp", "second.cpp"})

    def test_direct_ninja_regenerates_after_source_addition_and_deletion(self):
        self.basic()
        self.invoke("build")
        extra = self.put("src/value.a/extra.cpp", "int extra() { return 7; }\n")
        self.ninja()
        archive = self.root / "build/lib/libvalue.a"
        self.assertIn("extra.cpp.o", subprocess.check_output(
            ["ar", "t", str(archive)], text=True))
        extra.unlink()
        self.ninja()
        self.assertNotIn("extra.cpp.o", subprocess.check_output(
            ["ar", "t", str(archive)], text=True))
        self.assertEqual(self.executable("app"), "42")

    def test_direct_ninja_default_selection_discovers_new_targets(self):
        self.basic()
        self.invoke("build")
        self.put("src/new_app.exe/main.cpp", "int main() { return 0; }\n")
        self.ninja()
        self.executable("new_app")
        shutil.rmtree(self.root / "src/new_app.exe")
        self.ninja()
        self.assertNotIn("build new_app: phony",
                         (self.root / "build/build.ninja").read_text())
        self.assertEqual(self.executable("app"), "42")

    def test_cache_restores_deleted_outputs_without_compiling(self):
        self.basic()
        self.invoke("build")
        for directory in ("obj", "bin", "lib"):
            shutil.rmtree(self.root / "build" / directory)
        output = self.invoke("build")
        self.assertIn("0 compiled, 0 linked/archived, 4 restored", output)
        self.assertEqual(self.executable("app"), "42")
        self.assertIn("no work to do", self.ninja("-d", "explain"))

    def test_cache_restores_previous_source_version(self):
        self.basic()
        source = self.root / "src/value.a/value.cpp"
        original = source.read_text()
        self.invoke("build")
        source.write_text(original.replace("42", "43"))
        self.invoke("build")
        self.assertEqual(self.executable("app"), "43")
        source.write_text(original)
        output = self.invoke("build")
        self.assertIn("0 compiled", output)
        self.assertIn("RESTORE CXX", output)
        self.assertEqual(self.executable("app"), "42")

    def test_corrupt_cache_entry_is_a_miss(self):
        self.basic()
        self.invoke("build")
        cache = self.root / "build/cache/artifacts"
        for output in cache.glob("*/*/output"):
            output.write_bytes(b"corrupt cache artifact")
        shutil.rmtree(self.root / "build/obj")
        shutil.rmtree(self.root / "build/bin")
        shutil.rmtree(self.root / "build/lib")
        output = self.invoke("build")
        self.assertIn("2 compiled", output)
        self.assertEqual(self.executable("app"), "42")

    def test_force_bypasses_artifact_cache_once(self):
        self.basic()
        self.invoke("build")
        output = self.invoke("build", "--force")
        self.assertIn("2 compiled, 2 linked/archived, 0 restored", output)
        self.assertIn("forced rebuild", output)
        self.assertIn("no work to do", self.ninja("-d", "explain"))

    def test_missing_ninja_has_clear_diagnostic(self):
        self.basic()
        self.assertIn("Ninja not found", self.invoke(
            "build", "--ninja", "/nonexistent/ninja", success=False))

    def test_old_ninja_is_rejected_before_configuration(self):
        self.basic()
        ninja = self.put("tools/ninja", "#!/bin/sh\nprintf '%s\\n' '1.8.2'\n")
        ninja.chmod(0o755)
        output = self.invoke("build", "--ninja", str(ninja), success=False)
        self.assertIn("Ninja 1.10+ is required; found 1.8.2", output)
        self.assertFalse((self.root / "build/build.ninja").exists())
        self.assertFalse((self.root / "build/obj").exists())

    def test_bootstrap_checks_ninja_before_invoking_compiler(self):
        bootstrap = self.root / "src/bootstrap/bootstrap.sh"
        bootstrap.parent.mkdir(parents=True)
        shutil.copyfile(Path(__file__).resolve().parents[1] / "bootstrap/bootstrap.sh",
                        bootstrap)
        marker = self.root / "compiler-invoked"
        compiler = self.put("tools/compiler", f"#!{sys.executable}\n"
                            f"from pathlib import Path\nPath({str(marker)!r}).touch()\n"
                            "raise SystemExit(1)\n")
        compiler.chmod(0o755)
        for version, accepted in (("1.8.2", False), ("invalid", False), ("2", False),
                                  ("1.10.0", True), ("2.0.0", True)):
            with self.subTest(version=version):
                marker.unlink(missing_ok=True)
                ninja = self.put("tools/ninja", f"#!/bin/sh\nprintf '%s\\n' '{version}'\n")
                ninja.chmod(0o755)
                env = dict(os.environ, CXX=str(compiler),
                           PATH=str(ninja.parent) + os.pathsep + os.environ["PATH"])
                result = subprocess.run(["sh", str(bootstrap)], env=env,
                                        capture_output=True, text=True, timeout=30)
                self.assertNotEqual(result.returncode, 0)
                self.assertEqual(marker.exists(), accepted, result.stderr)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(add_help=False)
    parser.add_argument("--binary", type=Path,
                        default=Path(__file__).resolve().parents[2] / "build/bin/buildir")
    options, remaining = parser.parse_known_args()
    BINARY = options.binary.resolve()
    unittest.main(argv=[__file__, *remaining])
