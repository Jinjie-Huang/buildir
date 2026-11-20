# Contributing to Buildir

Buildir builds itself. Keep all source code, headers, tests, examples, and
executable scripts under `src/`. Do not introduce CMake, Make, Bazel, or another
project build configuration. Generated Ninja files belong under `build/`.

Build the tool, then validate changes:

```sh
sh src/bootstrap/bootstrap.sh
build/bin/buildir test
build/bin/buildir configure
ninja -C build
python3 src/tests/integration.py -v
python3 src/tests/self_host.py
```

Use C++17 and the standard library, with Ninja 1.10+ as the scheduler.
Linux/macOS are the initial host platforms.
Use `.h` for all project header files, including examples and test fixtures.
Preserve argument-vector subprocess execution and content-based invalidation.
New directory rules should be documented in README.md and tested in scratch
projects by `src/tests/integration.py`.

For GPU changes, distinguish action-planning tests from real compiler/device
validation, and report toolkit versions, architecture, and host compiler used.

Use small, focused changes and include the validation commands in your pull
request description.
