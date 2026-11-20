#include <buildir/engine.h>

#include <algorithm>
#include <iostream>
#include <sstream>
#include <stdexcept>

namespace buildir {
std::string Project::reason(const fs::path &statePath, const fs::path &output,
                            const std::string &key) {
  if (options_.force) return "forced rebuild";
  if (!fs::is_regular_file(output)) return "output missing";
  State state;
  if (!loadState(statePath, state)) return "build state missing or invalid";
  if (state.key != key) return "input contents or build recipe changed";
  if (hashes_.get(output) != state.outputHash) return "output contents changed";
  return {};
}
Language Project::linkLanguage(const Target &target) const {
  std::set<Language> accelerators;
  auto inspect = [&](const Target &node) {
    for (const auto &source : node.sources)
      if (source.language != Language::Cxx)
        accelerators.insert(source.language);
  };
  inspect(target);
  for (const auto &name : linkOrder(target)) inspect(targets_.at(name));
  if (accelerators.size() > 1)
    throw std::runtime_error("target '" + target.name +
                             "' mixes CUDA, HIP or SYCL toolchains; "
                             "use separate final targets");
  return accelerators.empty() ? Language::Cxx : *accelerators.begin();
}
std::vector<std::string>
Project::linkArchitectures(const Target &target, Language language) const {
  std::vector<std::string> result;
  bool found = false;
  auto inspect = [&](const Target &node) {
    for (const auto &source : node.sources) {
      if (source.language != language) continue;
      if (!found) {
        result = source.architectures;
        found = true;
      } else if (result != source.architectures)
        throw std::runtime_error("incompatible GPU architecture sets in '" +
                                 target.name + "' and its dependencies");
    }
  };
  inspect(target);
  for (const auto &name : linkOrder(target)) inspect(targets_.at(name));
  return result;
}
void Project::exportCommands(const std::vector<std::string> &order) {
  std::ostringstream out;
  out << "[\n";
  bool first = true;
  for (const auto &name : order) {
    for (const auto &source : targets_.at(name).sources) {
      if (!first) out << ",\n";
      first = false;
      out << "  {\"directory\":" << jsonString(options_.root.string())
          << ",\"file\":" << jsonString(source.path.string())
          << ",\"output\":" << jsonString(source.object.string())
          << ",\"arguments\":[";
      bool firstArg = true;
      for (const auto &arg : source.command) {
        if (!firstArg) out << ',';
        firstArg = false;
        out << jsonString(arg);
      }
      out << "]}";
    }
  }
  out << "\n]\n";
  prepareOutput(buildDirectory_ / "compile_commands.json", buildDirectory_);
  writeIfChanged(buildDirectory_ / "compile_commands.json", out.str());
}
void Project::build(const std::vector<std::string> &roots) {
  if (options_.dryRun) {
    configure(roots);
    return;
  }
  auto ninja = findExecutable(options_.ninja.empty() ? "ninja" : options_.ninja);
  if (ninja.empty())
    throw std::runtime_error("Ninja not found; install ninja or use --ninja PATH");
  auto versionResult = execute({ninja.string(), "--version"}, options_.root);
  while (!versionResult.output.empty() &&
         (versionResult.output.back() == '\n' || versionResult.output.back() == '\r'))
    versionResult.output.pop_back();
  std::istringstream version(versionResult.output);
  int major = 0, minor = 0;
  char dot = 0;
  if (versionResult.status != 0 || !(version >> major >> dot >> minor) ||
      dot != '.' || minor < 0 || major < 1 || (major == 1 && minor < 10))
    throw std::runtime_error("Ninja 1.10+ is required; found " +
                             versionResult.output + " at " + ninja.string());
  auto graph = configure(roots);
  for (const auto &action : graph) {
    fs::remove(action.result);
    if (options_.force) {
      prepareOutput(action.force, buildDirectory_);
      writeAtomic(action.force, "force\n");
      updateFingerprint(action);
    }
  }
  std::vector<std::string> args{ninja.string(), "-C", buildDirectory_.string(),
                                "-j", std::to_string(options_.jobs)};
  if (options_.verbose) args.push_back("-v");
  checkedExecute(args, options_.root, options_.verbose);
  unsigned compiled = 0, linked = 0, restored = 0, reused = 0;
  for (const auto &action : graph) {
    auto result = fs::is_regular_file(action.result) ? readFile(action.result) : "";
    if (result == "compiled\n") ++compiled;
    else if (result == "linked\n") ++linked;
    else if (result == "restored\n") ++restored;
    else ++reused;
  }
  log("Build complete: " + std::to_string(compiled) +
      " compiled, " + std::to_string(linked) + " linked/archived, " +
      std::to_string(restored) + " restored, " + std::to_string(reused) + " reused.");
}
void Project::explain(const std::vector<std::string> &roots) {
  auto order = plan(roots);
  for (const auto &name : order) {
    const auto &target = targets_.at(name);
    for (const auto &source : target.sources) {
      auto why = reason(source.state, source.object,
                        inputKey(source.recipe, source.inputs, hashes_));
      log(source.path.lexically_relative(options_.root).generic_string() +
          ": " + (why.empty() ? "up to date" : why));
    }
    if (target.kind == Kind::Headers) continue;
    auto statePath = buildDirectory_ / "meta" / "targets" /
                     (target.directory.filename().string() + ".state");
    State state;
    std::string why = "build state missing";
    if (!fs::is_regular_file(target.output)) why = "output missing";
    else if (loadState(statePath, state)) {
      try {
        bool changed = false;
        for (const auto &source : target.sources) {
          auto sourceWhy = reason(source.state, source.object,
                                  inputKey(source.recipe, source.inputs, hashes_));
          changed = changed || !sourceWhy.empty();
        }
        for (const auto &dep : linkOrder(target)) {
          const auto &node = targets_.at(dep);
          for (const auto &source : node.sources)
            changed = changed || !reason(source.state, source.object,
                inputKey(source.recipe, source.inputs, hashes_)).empty();
        }
        why = changed ? "an input target needs rebuilding"
                      : "link state available; build validates its full recipe";
        if (hashes_.get(target.output) != state.outputHash)
          why = "output contents changed";
      } catch (const std::exception &) { why = "an input is missing"; }
    }
    log(target.output.lexically_relative(options_.root).generic_string() + ": " + why);
  }
}
int Project::run(const std::string &name, const std::vector<std::string> &args) {
  const auto &target = targets_.at(name);
  if (target.kind != Kind::Executable && target.kind != Kind::Test)
    throw std::runtime_error("run requires an .exe or .test target");
  build({name});
  if (options_.dryRun) return 0;
  std::vector<std::string> invocation{target.output.string()};
  invocation.insert(invocation.end(), args.begin(), args.end());
  auto result = execute(invocation, options_.root);
  std::cout << result.output;
  return result.status;
}
int Project::test() {
  auto roots = select({}, true);
  if (roots.empty()) throw std::runtime_error("no .test targets found");
  build(roots);
  if (options_.dryRun) return 0;
  unsigned failures = 0;
  for (const auto &name : roots) {
    auto result = execute({targets_.at(name).output.string()}, options_.root);
    if (!result.output.empty()) log(result.output);
    log(std::string(result.status == 0 ? "[PASS] " : "[FAIL] ") + name);
    if (result.status != 0) ++failures;
  }
  return failures ? 1 : 0;
}
} // namespace buildir
