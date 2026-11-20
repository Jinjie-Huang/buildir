#include <buildir/core.h>

#include <iostream>
#include <stdexcept>

int main() {
  using namespace buildir;
  auto require = [](bool condition, const char *message) {
    if (!condition) throw std::runtime_error(message);
  };
  require(sha256("") ==
      "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
      "SHA-256 empty vector");
  require(sha256("abc") ==
      "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
      "SHA-256 abc vector");
  require(sha256(std::string(1000000, 'a')) ==
      "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0",
      "SHA-256 multi-block vector");
  auto deps = parseDepfile("buildir: a.cpp \\\n dir\\ with\\ space/a.h "
                          "cash$$/file.h hash\\#tag.h\n", "/tmp");
  auto base = fs::weakly_canonical("/tmp");
  require(deps.size() == 4, "dependency token count");
  require(deps[1] == base / "cash$/file.h", "make dollar escape");
  require(deps[2] == base / "dir with space/a.h", "make space escape");
  require(deps[3] == base / "hash#tag.h", "make hash escape");
  require(within("/tmp/project/src/a.cpp", "/tmp/project"), "path containment");
  require(!within("/tmp/project-other/a.cpp", "/tmp/project"), "path boundary");
  auto process = execute({"/usr/bin/printf", "%s", "a ' $ value"}, "/tmp");
  require(process.status == 0 && process.output == "a ' $ value",
          "arguments must not be interpreted by a shell");
  std::cout << "Core checks passed\n";
}
