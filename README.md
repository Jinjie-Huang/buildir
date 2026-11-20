# Buildir

**Build from structure.**

Buildir is a self-hosting C++ build tool. Targets, public headers, dependencies,
and static/shared linkage come from the filesystem. There are no `BUILD`,
`CMakeLists.txt`, or project configuration files.

This is the initial **0.1.0** implementation. It runs on **Linux and macOS**,
uses C++17, and uses **Ninja 1.10+** to schedule build actions.

## Quick start

You need a C++17 compiler, an archiver, Ninja 1.10+, and a POSIX shell.

```sh
sh src/bootstrap/bootstrap.sh
build/bin/buildir configure
ninja -C build
build/bin/buildir build
build/bin/buildir run hello
build/bin/buildir run shared_hello
build/bin/buildir test
```

Bootstrap compiles a seed executable with the system compiler. The seed
generates Ninja rules from this repository's directory protocol, then invokes
Ninja to build the normal executable. The result then builds itself again.

```sh
CXX=clang++ sh src/bootstrap/bootstrap.sh
# Or use GCC on Linux:
CXX=g++ sh src/bootstrap/bootstrap.sh
```

`CXX`, `NVCC`, `HIPCC`, `SYCLCXX`, and `AR` each name **one executable**, not a
shell command such as `ccache clang++`.

Bootstrap checks the Ninja version before compiling. Bootstrap and native C++
link planning probe `std::filesystem` with the selected compiler, adding its
`libstdc++fs.a` only when required (for example, Clang using GCC 8's standard
library). CUDA links use the same C++ host compiler policy. Configure caches
the probe result against compiler identity and source/header contents; an
additional filesystem runtime is tracked by content as a link input.

## Directory protocol

All project-owned source code, public/private headers, GPU code, bootstrap
scripts, test code, and example code lives under the root `src/`.
Project headers use the `.h` extension.

```text
project/
├── src/
│   ├── arithmetic.a/
│   │   ├── include/arithmetic/value.h
│   │   └── value.cpp
│   └── app.exe/
│       └── main.cpp
└── build/
    ├── bin/app
    ├── lib/libarithmetic.a
    ├── obj/<variant>/<target-path>/<source-path>.o
    ├── cache/
    ├── meta/
    ├── build.ninja
    └── compile_commands.json
```

| Directory suffix | Target |
| --- | --- |
| `.a` | Static library |
| `.so` | Shared library |
| `.exe` | Executable |
| `.test` | Executable test |
| `.headers` | Header-only library; no translation units |

The suffix belongs to the **real source directory**. Renaming
`arithmetic.a` to `arithmetic.so` changes its linkage for all consumers. There
is no command-line option that overrides this.

Logical names are globally unique, including across nested directories and
linkage forms. `arithmetic.a` and `arithmetic.so` cannot coexist with the same
logical name. Names use letters, digits, underscores, dots, and hyphens.

A target owns its translation units recursively, stopping at nested target
directories. `include/`, `deps/`, `targets/`, and hidden directories are not
scanned as translation units. Supported source extensions are `.cpp`, `.cc`,
`.cxx`, `.cu`, `.hip`, and `.sycl`.

### Public headers and inferred dependencies

Place exported headers in a target's `include/` directory:

```cpp
// src/app.exe/main.cpp
#include <arithmetic/value.h>

int main() {
    return value();
}
```

Buildir asks the actual compiler to emit dependencies. It finds the owning
target of each included public header and adds a target dependency.
Preprocessor conditionals, macro-expanded includes, and indirect includes are
handled by the compiler, rather than guessed with a regular expression.

Public header paths must be unique across the project. Private files belonging
to another target cannot be included. Files owned by an executable/test cannot
serve as a library dependency.

Standard-library and SDK headers are tracked as file inputs but do not create
project target dependencies.

### Dependencies without an included header

Use an **empty filename marker** when a dependency cannot be discovered through
an include:

```text
src/app.exe/deps/arithmetic.dep
```

The name expresses the dependency; the file has no contents or configuration
syntax. The linkage still comes exclusively from `src/arithmetic.a/` or
`src/arithmetic.so/`. This is useful for forward-declared APIs and other
dependencies with no included public header. It does not implicitly apply
`whole-archive` to static registration libraries.

Cycles, unknown markers, nonempty markers, duplicate target names, and duplicate
public headers are errors.

### Default targets and examples

`buildir build` builds non-example `.exe` targets and their dependency closure.
If there are no such executables, it builds non-example library targets.
`src/examples/` is opt-in, so GPU examples do not force toolkit installation to
build Buildir itself. `.test` targets are selected by `buildir test`.

Use a logical name or a project-relative target directory:

```sh
build/bin/buildir build core
build/bin/buildir build src/core.a
build/bin/buildir run hello
```

Shared library suffixes map to the platform: `.so` on Linux and `.dylib` on
macOS. Executable targets do not acquire a literal `.exe` suffix on those
platforms. Runtime search paths point from `build/bin/` to `build/lib/` and
between shared libraries, so examples run without setting loader variables.

## Configuration, Ninja, and incremental builds

Buildir follows three stages:

```text
src/ directory protocol + compiler dependency scans
                        ↓
action graph → build/build.ninja + build/compile_commands.json
                        ↓
Ninja schedules compile / archive / device-link / link workers
                        ↓
SHA-256 state checks → local artifact cache or toolchain execution
```

`buildir configure [targets...] [options]` generates the graph and compilation
database without compiling objects or linking artifacts. Configuration invokes
compiler dependency scans and toolchain capability probes, and writes their
reusable metadata under `build/`.
`buildir build` configures and invokes Ninja. You can also run `ninja -C build`
directly, including target aliases from the configured dependency closure.

Before each Ninja build, a generator rule rechecks the directory layout,
toolchain identities, and input/output contents. It updates the manifest,
action descriptions, and content fingerprints only when they change.
New/deleted sources, changed includes and dependency markers, and preserved
input timestamps therefore remain detectable during direct Ninja builds.
Ninja uses compiler depfiles, content fingerprints, and `restat` to avoid
executing unchanged actions. No-op builds still perform configuration checks.
Paths that Ninja's GCC depfile parser cannot represent, such as single quotes,
use the complete compiler-scanned input list as explicit Ninja dependencies.

The latest configuration persists target selections, profiles, definitions,
architectures, and resolved compiler paths under `build/meta/`. To change
these options, rerun `buildir configure` or `buildir build`. Compiler identities
also incorporate the relevant environment of the current invocation.

Buildir hashes input contents with SHA-256, rather than relying only on
timestamps. Compile recipes cover the selected compiler executable and version,
relevant environment variables, flags, include paths, target kind, and
architecture set. Both project and system headers discovered by the compiler
are file inputs.

Dependency scans are reused when the recipe, source/header contents, and
source-tree topology are unchanged. Adding files or changing source-tree
symlinks invalidates scan reuse.

Objects are stored under:

```text
build/obj/<variant-id>/<target-path>/<relative-source>.o
```

Keeping the source extension avoids collisions between `kernel.cpp` and
`kernel.cu`. Static and shared library objects use PIC; their target identities
and recipes remain distinct.

Action state lives next to the object and under `build/meta/targets/`.
`build/cache/artifacts/<key-prefix>/<SHA-256-key>/` stores completed objects,
archives, device-link objects, and executables/shared libraries, together with
state and compiler depfiles. Keys include the complete action recipe and
ordered input contents. Returning to a previous source version or deleting
outputs while retaining `build/cache/` can restore artifacts without compiling
or linking. Restored output and depfile hashes are verified; corrupt entries
are cache misses. This cache is local to the project's absolute paths.

Completed output contents are checked before reuse. A corrupt object or
artifact is restored from a valid cache entry or rebuilt. Outputs and state
are published through temporary files; failed compilation preserves the
previous final artifact.
Input changes detected during compilation cause a failure instead of publishing
an invalid cache entry.

Static archives are recreated from their current object list. Removing a
translation unit therefore removes its archive member. Static dependency link
order is computed from the graph, including diamond dependencies.

Use:

```sh
build/bin/buildir build --jobs 4
build/bin/buildir configure --debug
ninja -C build -j 4
build/bin/buildir build --debug
build/bin/buildir build --std 20 -DFEATURE=1
build/bin/buildir explain
build/bin/buildir build --force
build/bin/buildir clean
```

Profiles, definitions, and compiler selections are invocation options. The
initial directory protocol does not encode every possible compiler policy.
`explain` provides exact object rebuild decisions and a summary of link state;
the build command validates the complete link recipe.

Renamed/removed targets can leave unreferenced old outputs in `build/`. They
are never selected as dependencies. `clean` removes old generated outputs.

## CUDA, HIP, and SYCL

| Sources | Driver | Initial policy |
| --- | --- | --- |
| `.cpp`, `.cc`, `.cxx` | `CXX` / `c++` | C++17; release `-O2 -DNDEBUG` |
| `.cu` | `NVCC` / `nvcc` | Host compiler forwarding; RDC; explicit device link |
| `.hip` | `HIPCC` / `hipcc` | HIP mode and GPU RDC |
| `.sycl`, or C++ files inside a `sycl/` subtree | `SYCLCXX` / `icpx` | `-fsycl` |

CUDA host code is compiled using the selected C++ compiler. CUDA objects and
CUDA static libraries participate in a separate `nvcc -dlink` action before
final executable/shared-library linking. Using RDC by default makes cross-file
device calls possible, but has performance implications; device LTO is not yet
implemented.

GPU architecture sets can be expressed by entry names:

```text
src/kernels.a/
├── src/kernel.cu
└── targets/cuda/
    ├── sm_80 -> ../../src
    └── sm_90 -> ../../src
```

Architecture entries act as markers; Buildir does not rescan their linked
directories as additional translation units. Symlink markers are convenient
because Git does not track empty directories. An empty file named `sm_90` is
also accepted.

HIP uses `targets/hip/gfx90a`, etc. An invocation can explicitly select an
architecture set:

```sh
build/bin/buildir build vector_add --cuda-arch sm_90
build/bin/buildir run vector_add --cuda-arch sm_90
build/bin/buildir build my_hip_target --hip-arch gfx90a
```

Without markers/options, the selected GPU compiler's default target applies;
Buildir does not guess a deployment architecture from visible GPUs. GPU
sources in a final dependency closure must use compatible architecture sets.
Mixing CUDA, HIP, and SYCL in one final target is not supported in this version.

To inspect planning without installed GPU compilers:

```sh
build/bin/buildir build vector_add --dry-run --cuda-arch sm_90
```

Dry runs do not create build artifacts. Their include discovery is a
**conservative preview**; only a real compiler scan resolves conditional and
macro-based dependencies exactly. Missing compilers produce errors on real
builds.

GPU backends have native command-planning tests. Actual GPU compilation,
device execution, and vendor/version compatibility need validation on machines
with those toolkits and devices. Native macOS CUDA compilation is not a
supported deployment scenario.

## Tooling and commands

```sh
build/bin/buildir help
build/bin/buildir list
build/bin/buildir graph
build/bin/buildir graph --format json
build/bin/buildir graph --format dot
build/bin/buildir run hello -- argument1 argument2
```

`build/compile_commands.json` describes the most recently configured build
closure. It is generated before object compilation and includes argument
vectors, working directories, source paths, and final object paths.
Point clangd/editor tooling at `build/`.

Buildir workers invoke compilers and linkers with argument vectors. Generated
Ninja commands quote the worker executable and metadata paths for the shell.
Ninja schedules individual compile, archive, device-link and final link edges
with their file dependencies, allowing independent targets to link in parallel.
An immutable executable copy under `build/meta/runners/` keeps self-build
workers available while the main executable is replaced.

Buildir commands sharing a build directory are serialized by a PID lock;
a lock left by a dead process is recovered. Run direct Ninja builds exclusively:
do not run multiple Ninja/Buildir builds against the same `build/` directory.
`--force` bypasses state reuse and artifact restoration for the selected build;
`clean` removes generated rules, outputs, and the local cache.

## Verification

Native tests:

```sh
build/bin/buildir test
```

End-to-end tests use Python's standard library and real C++ compilation.
Scratch projects are created outside the repository:

```sh
python3 src/tests/integration.py -v
```

Self-host convergence:

```sh
python3 src/tests/self_host.py
```

CI runs bootstrap, native tests, integration tests, and self-host checks on
Linux/GCC, Linux/Clang, and macOS/Clang.

## Initial scope

The first version focuses on filesystem targets, native C++ builds, self-hosting,
and extensible accelerator action planning. It does not yet provide Windows
process/linker support, a package manager, arbitrary code generators, C++ named
modules/PCH, LTO, external linker flags, whole-archive controls, installation,
remote execution, or a remote artifact cache.

The local cache is not hermetic: compiler subprocess tools and implicit system
linker/runtime inputs are not captured as a complete pinned toolchain package.
Use fixed SDK/toolchain environments; force rebuild after changing implicit
toolchain components.

The backend action-planning interface is in
`src/toolchains.a/include/buildir/toolchain.h`. Build graph discovery,
scheduling, and caching are independent of compiler subprocess execution.
The Ninja generator and action/cache worker are in
`src/buildir.exe/src/ninja.cpp` and `src/buildir.exe/src/action.cpp`.

## License

MIT. See [LICENSE](LICENSE).
