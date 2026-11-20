#!/bin/sh
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
cd "$root"
compiler=${CXX:-c++}
if ! command -v ninja >/dev/null 2>&1; then
    printf '%s\n' 'buildir: Ninja is required; install ninja before bootstrap' >&2
    exit 1
fi

for output_dir in build build/bin build/obj build/obj/bootstrap build/lib; do
    if [ -L "$output_dir" ]; then
        printf 'buildir: output directory must not be a symbolic link: %s\n' \
            "$output_dir" >&2
        exit 1
    fi
done
mkdir -p build/obj/bootstrap build/bin build/lib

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

"$compiler" -pthread \
    build/obj/bootstrap/src/buildir.exe/src/*.cpp.o \
    build/obj/bootstrap/"$toolchains_dir"/src/*.cpp.o \
    build/obj/bootstrap/"$core_dir"/src/*.cpp.o \
    -o build/bin/buildir-stage0

printf '%s\n' '[BOOTSTRAP] Building Buildir with Buildir'
build/bin/buildir-stage0 build buildir
printf '%s\n' '[BOOTSTRAP] Checking the self-built executable'
build/bin/buildir build buildir
printf '%s\n' 'Ready: build/bin/buildir'
