#!/bin/sh
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
cd "$root"
compiler=${CXX:-c++}
if ! command -v ninja >/dev/null 2>&1; then
    printf '%s\n' 'buildir: Ninja 1.10+ is required; install ninja before bootstrap' >&2
    exit 1
fi
ninja_version=$(ninja --version)
case "$ninja_version" in
    *.*) ;;
    *)
        printf 'buildir: cannot parse Ninja version: %s\n' "$ninja_version" >&2
        exit 1 ;;
esac
ninja_major=${ninja_version%%.*}
ninja_tail=${ninja_version#*.}
ninja_minor=${ninja_tail%%.*}
case "$ninja_major:$ninja_minor" in
    *[!0-9:]*|:*|*:)
        printf 'buildir: cannot parse Ninja version: %s\n' "$ninja_version" >&2
        exit 1 ;;
esac
if [ "$ninja_major" -lt 1 ] ||
   { [ "$ninja_major" -eq 1 ] && [ "$ninja_minor" -lt 10 ]; }; then
    printf 'buildir: Ninja 1.10+ is required; found %s\n' "$ninja_version" >&2
    exit 1
fi

for output_dir in build build/bin build/obj build/obj/bootstrap \
                  build/obj/bootstrap/filesystem build/lib; do
    if [ -L "$output_dir" ]; then
        printf 'buildir: output directory must not be a symbolic link: %s\n' \
            "$output_dir" >&2
        exit 1
    fi
done
mkdir -p build/obj/bootstrap build/bin build/lib

probe_dir=build/obj/bootstrap/filesystem
mkdir -p "$probe_dir"
cat > "$probe_dir/filesystem.cpp" <<'EOF'
#include <filesystem>
int main() { return std::filesystem::exists(".") ? 0 : 1; }
EOF
filesystem_library=
if ! "$compiler" -std=c++17 -pthread "$probe_dir/filesystem.cpp" \
        -o "$probe_dir/probe" > "$probe_dir/probe.log" 2>&1; then
    filesystem_library=$("$compiler" -print-file-name=libstdc++fs.a)
    if [ ! -f "$filesystem_library" ] ||
       ! "$compiler" -std=c++17 -pthread "$probe_dir/filesystem.cpp" \
           "$filesystem_library" -o "$probe_dir/probe" \
           > "$probe_dir/probe.log" 2>&1; then
        printf 'buildir: C++ compiler cannot link std::filesystem: %s\n' \
            "$compiler" >&2
        cat "$probe_dir/probe.log" >&2
        exit 1
    fi
    printf '[BOOTSTRAP] Using filesystem runtime: %s\n' "$filesystem_library"
fi
rm -f "$probe_dir/probe"

find_seed_library() {
    name=$1
    found=
    for candidate in "src/$name.a" "src/$name.so"; do
        if [ -d "$candidate" ]; then
            if [ -n "$found" ]; then
                printf 'buildir: duplicate seed library %s\n' "$name" >&2
                exit 1
            fi
            found=$candidate
        fi
    done
    if [ -z "$found" ]; then
        printf 'buildir: seed library not found: %s\n' "$name" >&2
        exit 1
    fi
    printf '%s' "$found"
}
core_dir=$(find_seed_library core)
toolchains_dir=$(find_seed_library toolchains)

# This seed script knows only Buildir's own three targets. The complete
# directory protocol and Ninja/cache logic live in the C++ executable.
compile_seed() {
    source=$1
    object="build/obj/bootstrap/$source.o"
    mkdir -p "$(dirname "$object")"
    "$compiler" -std=c++17 -O2 -pthread \
        -I "$core_dir/include" -I "$toolchains_dir/include" \
        -I src/buildir.exe/include -c "$source" -o "$object"
}

printf '%s\n' '[BOOTSTRAP] Compiling the seed executable'
for source in "$core_dir"/src/*.cpp "$toolchains_dir"/src/*.cpp \
              src/buildir.exe/src/*.cpp; do
    compile_seed "$source"
done

set --
if [ -n "$filesystem_library" ]; then
    set -- "$filesystem_library"
fi
"$compiler" -pthread \
    build/obj/bootstrap/src/buildir.exe/src/*.cpp.o \
    build/obj/bootstrap/"$toolchains_dir"/src/*.cpp.o \
    build/obj/bootstrap/"$core_dir"/src/*.cpp.o \
    "$@" \
    -o build/bin/buildir-stage0

printf '%s\n' '[BOOTSTRAP] Building Buildir with Buildir'
build/bin/buildir-stage0 build buildir
printf '%s\n' '[BOOTSTRAP] Checking the self-built executable'
build/bin/buildir build buildir
printf '%s\n' 'Ready: build/bin/buildir'
