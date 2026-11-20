#include <buildir/engine.h>

#include <algorithm>
#include <iostream>
#include <memory>
#include <regex>
#include <stdexcept>
#include <thread>

namespace buildir {
namespace {
void help() {
  std::cout <<
R"(Buildir 0.1.0 — build from directory structure

Usage: buildir [command] [targets...] [options]
Commands:
  build       Build targets and their dependencies (default).
  configure   Generate build/build.ninja and compile_commands.json.
  list        List every target without invoking compilers.
  graph       Show the compiler-discovered target graph.
  explain     Describe object rebuild decisions and link state.
  run TARGET [options] -- [arguments...]
  test        Build and run all *.test targets.
  clean       Remove generated files under this project's build/ directory.
  help        Show this help.
  version     Print the version.

Options:
  --root PATH       Project containing src/ (otherwise find nearest ancestor).
  -j, --jobs N      Parallel Ninja jobs (default: up to 8).
  --debug           -O0 -g; default is -O2 -DNDEBUG.
  --release         Select the default release profile.
  --std 17|20|23    C++ language standard (default: 17).
  -D, --define DEF  Compiler definition; repeatable.
  --cxx PATH        C++ compiler (also CXX).
  --nvcc PATH       CUDA compiler (also NVCC).
  --hipcc PATH      HIP compiler (also HIPCC).
  --sycl-cxx PATH   SYCL compiler (also SYCLCXX).
  --ar PATH         Archiver (also AR).
  --ninja PATH      Ninja executable (default: ninja).
  --cuda-arch LIST  Comma-separated sm_*/compute_* targets.
  --hip-arch LIST   Comma-separated gfx* targets.
  --format text|json|dot   Graph format.
  --force           Rebuild selected actions.
  --dry-run         Preview commands; does not create build artifacts.
  -v, --verbose     Print compiler commands and cache hits.

Targets are directories under src/ ending in .a, .so, .exe, .test, .headers.
Use a logical name or a project-relative directory, e.g. src/core.a.
Static/shared linkage is selected exclusively by renaming the target directory.
)";
}
fs::path locateRoot() {
  fs::path path = fs::current_path();
  for (;;) {
    if (fs::is_directory(path / "src")) {
      for (const auto &entry : fs::recursive_directory_iterator(path / "src")) {
        if (!entry.is_directory() || entry.is_symlink()) continue;
        auto extension = entry.path().extension().string();
        if (extension == ".a" || extension == ".so" || extension == ".exe" ||
            extension == ".test" || extension == ".headers")
          return path;
      }
    }
    auto parent = path.parent_path();
    if (parent == path)
      throw std::runtime_error("cannot find project root containing src/; use --root");
    path = parent;
  }
}
std::vector<std::string> architectures(const std::string &value, bool cuda) {
  std::vector<std::string> result;
  size_t start = 0;
  for (;;) {
    auto comma = value.find(',', start);
    auto token = value.substr(start, comma == std::string::npos
                                      ? comma : comma - start);
    auto pattern = cuda ? "(sm|compute)_[0-9]+[af]?" : "gfx[0-9a-z]+";
    if (!std::regex_match(token, std::regex(pattern)))
      throw std::runtime_error("invalid GPU architecture: " + token);
    result.push_back(token);
    if (comma == std::string::npos) break;
    start = comma + 1;
  }
  std::sort(result.begin(), result.end());
  result.erase(std::unique(result.begin(), result.end()), result.end());
  return result;
}
} // namespace

int cli(int argc, char **argv) {
  if (argc >= 3 && std::string(argv[1]) == "--internal-action")
    return executeAction(argv[2], argc > 3 && std::string(argv[3]) == "--verbose");
  bool internal = argc == 3 && std::string(argv[1]) == "--internal-configure";
  std::vector<std::string> restored;
  std::vector<char *> restoredArgv;
  if (internal) {
    restored.push_back(argv[0]);
    auto arguments = loadArguments(argv[2]);
    restored.insert(restored.end(), arguments.begin(), arguments.end());
    for (auto &value : restored) restoredArgv.push_back(value.data());
    argc = static_cast<int>(restoredArgv.size());
    argv = restoredArgv.data();
  }
  Options options;
  options.executable = findExecutable(argv[0]);
  options.jobs = std::min(8u, std::max(1u, std::thread::hardware_concurrency()));
  std::string command = "build", format = "text";
  const std::set<std::string> commands{"build", "configure", "list", "graph", "explain",
                                      "run", "test", "clean", "help", "version"};
  int start = 1;
  if (argc > 1 && commands.count(argv[1])) {
    command = argv[1];
    start = 2;
  }
  std::vector<std::string> targets, programArgs;
  for (int i = start; i < argc; ++i) {
    std::string arg(argv[i]);
    auto value = [&]() -> std::string {
      if (++i >= argc) throw std::runtime_error("missing value for " + arg);
      return argv[i];
    };
    if (arg == "--") {
      if (command != "run") throw std::runtime_error("-- is only valid with run");
      for (++i; i < argc; ++i) programArgs.emplace_back(argv[i]);
      break;
    }
    if (arg == "--help" || arg == "-h") { help(); return 0; }
    if (arg == "--version") { std::cout << "Buildir 0.1.0\n"; return 0; }
    if (arg == "--root") options.root = value();
    else if (arg == "-j" || arg == "--jobs") {
      auto number = value();
      if (!std::regex_match(number, std::regex("[0-9]+")))
        throw std::runtime_error("jobs must be a positive integer");
      auto jobs = std::stoul(number);
      if (!jobs || jobs > 1024) throw std::runtime_error("jobs must be in 1..1024");
      options.jobs = static_cast<unsigned>(jobs);
    } else if (arg == "--std") {
      options.standard = value();
      if (options.standard != "17" && options.standard != "20" &&
          options.standard != "23")
        throw std::runtime_error("supported standards: 17, 20, 23");
    } else if (arg == "-D" || arg == "--define") options.defines.push_back(value());
    else if (arg.rfind("-D", 0) == 0 && arg.size() > 2)
      options.defines.push_back(arg.substr(2));
    else if (arg == "--cxx") options.cxx = value();
    else if (arg == "--nvcc") options.nvcc = value();
    else if (arg == "--hipcc") options.hipcc = value();
    else if (arg == "--sycl-cxx") options.sycl = value();
    else if (arg == "--ar") options.ar = value();
    else if (arg == "--ninja") options.ninja = value();
    else if (arg == "--internal-tests" && internal) options.selection = "tests";
    else if (arg == "--cuda-arch")
      options.cudaArchitectures = architectures(value(), true);
    else if (arg == "--hip-arch")
      options.hipArchitectures = architectures(value(), false);
    else if (arg == "--format") {
      format = value();
      if (format != "text" && format != "json" && format != "dot")
        throw std::runtime_error("graph formats: text, json, dot");
    } else if (arg == "--debug") options.debug = true;
    else if (arg == "--release") options.debug = false;
    else if (arg == "--force") options.force = true;
    else if (arg == "--dry-run") options.dryRun = true;
    else if (arg == "--verbose" || arg == "-v") options.verbose = true;
    else if (!arg.empty() && arg[0] == '-')
      throw std::runtime_error("unknown option: " + arg);
    else targets.push_back(arg);
  }
  if (command == "help") { help(); return 0; }
  if (command == "version") { std::cout << "Buildir 0.1.0\n"; return 0; }
  options.root = fs::canonical(options.root.empty() ? locateRoot() : options.root);
  if (command == "clean") {
    if (!targets.empty()) throw std::runtime_error("clean takes no targets");
    if (!fs::is_directory(options.root / "src"))
      throw std::runtime_error("clean requires a project root containing src/");
    if (options.dryRun) { log("Would remove " + (options.root / "build").string()); return 0; }
    BuildLock lock(options.root / "build");
    for (const auto &entry : fs::directory_iterator(options.root / "build")) {
      if (entry.path().filename() == "meta") {
        for (const auto &metadata : fs::directory_iterator(entry.path()))
          if (metadata.path().filename() != "lock") fs::remove_all(metadata.path());
      } else fs::remove_all(entry.path());
    }
    log("Cleaned " + (options.root / "build").string());
    return 0;
  }
  if (command == "test") options.selection = "tests";
  else if (options.selection != "tests")
    options.selection = targets.empty() ? "default" : "explicit";
  Project project(options);
  if (command == "list") { project.list(); return 0; }
  std::unique_ptr<BuildLock> lock;
  if (!options.dryRun && !internal)
    lock = std::make_unique<BuildLock>(options.root / "build");
  if (command == "test") {
    if (!targets.empty()) throw std::runtime_error("test takes no target arguments");
    return project.test();
  }
  auto selected = project.select(targets, options.selection == "tests");
  if (selected.empty()) throw std::runtime_error("no targets selected");
  if (command == "run") {
    if (targets.size() != 1) throw std::runtime_error("run requires exactly one target");
    return project.run(selected.front(), programArgs);
  }
  if (command == "build") project.build(selected);
  else if (command == "configure") {
    project.configure(selected);
    if (!options.dryRun && !internal)
      log("Generated build/build.ninja and build/compile_commands.json");
  } else if (command == "graph") project.graph(selected, format);
  else if (command == "explain") project.explain(selected);
  return 0;
}
} // namespace buildir
