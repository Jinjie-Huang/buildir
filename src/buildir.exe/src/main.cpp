#include <buildir/engine.h>

#include <exception>
#include <iostream>

int main(int argc, char **argv) {
  try {
    return buildir::cli(argc, argv);
  } catch (const std::exception &error) {
    std::cerr << "buildir: " << error.what() << '\n';
    return 1;
  }
}
