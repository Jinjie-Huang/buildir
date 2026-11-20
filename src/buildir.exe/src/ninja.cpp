#include <buildir/engine.h>

#include <algorithm>
#include <cstdlib>
#include <iomanip>
#include <sstream>
#include <stdexcept>

namespace buildir {
namespace {
// Ninja syntax and POSIX shell syntax are separate escaping layers.
std::string ninjaEscape(const std::string &text, bool path = false) {
  std::string out;
  for (char c : text) {
    if (c == '\n' || c == '\r' || (path && (c == '|' || c == '\t')))
      throw std::runtime_error("path/value cannot be represented in Ninja: " + text);
    if (c == '$') out += "$$";
    else if (path && c == ' ') out += "$ ";
    else if (path && c == ':') out += "$:";
    else out += c;
  }
  return out;
}
std::string node(const fs::path &path) {
  return ninjaEscape(path.generic_string(), true);
}
bool depfileCompatible(const fs::path &path) {
  // Ninja 1.10/1.11's GCC depfile lexer cannot represent quote characters
  // (even backslash-quoting them retains a literal backslash). In that case
  // the complete compiler-scanned input list remains explicit in the edge.
  const std::string punctuation = " +,/_:.~()}{%=@[]!-$#\\";
  for (unsigned char c : path.generic_string())
    if (!(c >= 128 || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
          (c >= '0' && c <= '9') || punctuation.find(c) != std::string::npos))
      return false;
  return true;
}
std::string selectedTool(const std::string &option, const char *env,
                         const char *fallback) {
  const char *value = std::getenv(env);
  auto name = !option.empty() ? option : value && *value ? value : fallback;
  auto executable = findExecutable(name);
  return executable.empty() ? name : executable.string();
}
} // namespace
std::vector<Action> Project::actions(const std::vector<std::string> &order) {
  std::vector<Action> result;
  auto add = [&](Action a) {
    a.root = options_.root;
    auto id = sha256(a.output.string()).substr(0, 24);
    auto prefix = buildDirectory_ / "meta/actions" / id;
    a.descriptor = prefix.string() + ".action";
    a.fingerprint = prefix.string() + ".fingerprint";
    a.result = prefix.string() + ".result";
    a.force = prefix.string() + ".force";
    result.push_back(std::move(a));
  };
  for (const auto &name : order) {
    const auto &target = targets_.at(name);
    std::vector<fs::path> objects;
    for (const auto &source : target.sources) {
      Action a;
      a.kind = languageName(source.language);
      a.label = source.path.lexically_relative(options_.root).generic_string();
      a.recipe = source.recipe;
      a.output = source.object; a.depfile = source.depfile; a.state = source.state;
      a.inputs = source.inputs; a.command = source.command;
      add(std::move(a));
      objects.push_back(source.object);
    }
    if (target.kind == Kind::Headers) continue;
    Action link;
    link.output = target.output;
    link.label = target.output.lexically_relative(options_.root).generic_string();
    link.state = buildDirectory_ / "meta/targets" /
                 (target.directory.filename().string() + ".state");
    std::string identity;
    if (target.kind == Kind::Static) {
      link.kind = "AR";
      link.command = {tools_.archiver(), "rcs", target.output.string()};
      for (const auto &object : objects) link.command.push_back(object.string());
      identity = tools_.archiverIdentity();
    } else {
      link.kind = "LINK";
      auto language = linkLanguage(target);
      auto architectures = linkArchitectures(target, language);
      bool shared = target.kind == Kind::Shared;
      auto dependencies = linkOrder(target);
      if (language == Language::Cuda) {
        std::vector<fs::path> deviceInputs;
        for (const auto &source : target.sources)
          if (source.language == Language::Cuda) deviceInputs.push_back(source.object);
        for (const auto &depName : dependencies) {
          const auto &dep = targets_.at(depName);
          if (dep.kind == Kind::Static &&
              std::any_of(dep.sources.begin(), dep.sources.end(),
                          [](const Source &s) { return s.language == Language::Cuda; }))
            deviceInputs.push_back(dep.output);
        }
        if (!deviceInputs.empty()) {
          Action device;
          auto variant = sha256(tools_.identity(language) +
              target.directory.string() + (shared ? "shared" : "exe"));
          device.output = buildDirectory_ / "obj" / variant.substr(0, 20) /
              target.directory.lexically_relative(options_.root / "src") /
              "__device_link.o";
          device.state = device.output.string() + ".state";
          device.kind = "DEVICE LINK";
          device.label = name;
          device.inputs = deviceInputs;
          device.command = tools_.deviceLink(deviceInputs, device.output, shared,
                                             architectures);
          device.recipe = "buildir-dlink-v2\n" + tools_.identity(language) +
                          commandString(device.command);
          objects.push_back(device.output);
          add(std::move(device));
        }
      }
      for (const auto &depName : dependencies) {
        const auto &dep = targets_.at(depName);
        if (dep.kind != Kind::Headers) objects.push_back(dep.output);
      }
      link.command = tools_.link(language, objects, target.output,
          target.output.filename().string(), shared, architectures);
      auto runtimes = tools_.runtimeInputs(language);
      objects.insert(objects.end(), runtimes.begin(), runtimes.end());
      identity = tools_.identity(language);
    }
    link.inputs = objects;
    link.recipe = "buildir-link-v2\n" + identity + commandString(link.command);
    add(std::move(link));
  }
  return result;
}
std::vector<Action> Project::configure(const std::vector<std::string> &roots) {
  auto order = plan(roots);
  auto graph = actions(order);
  if (options_.dryRun) {
    for (const auto &a : graph) log("[" + a.kind + "] " + commandString(a.command));
    return graph;
  }
  if (!fs::is_regular_file(options_.executable))
    throw std::runtime_error("cannot locate Buildir executable for Ninja workers");
  // Keep a content-addressed copy: a self-build can replace build/bin/buildir
  // while Ninja is launching more action workers.
  auto runner = buildDirectory_ / "meta/runners" /
                hashFile(options_.executable) / "buildir";
  prepareOutput(runner, buildDirectory_);
  if (!fs::is_regular_file(runner) ||
      hashFile(runner) != hashFile(options_.executable)) {
    auto temporary = fs::path(runner.string() + ".tmp");
    fs::remove(temporary);
    fs::copy_file(options_.executable, temporary);
    fs::permissions(temporary, fs::status(options_.executable).permissions());
    fs::rename(temporary, runner);
  }
  std::vector<std::string> config{"configure"};
  if (options_.selection == "explicit")
    config.insert(config.end(), roots.begin(), roots.end());
  else if (options_.selection == "tests")
    config.push_back("--internal-tests");
  config.insert(config.end(), {"--root", options_.root.string(),
      "--std", options_.standard, options_.debug ? "--debug" : "--release",
      "--cxx", selectedTool(options_.cxx, "CXX", "c++"),
      "--nvcc", selectedTool(options_.nvcc, "NVCC", "nvcc"),
      "--hipcc", selectedTool(options_.hipcc, "HIPCC", "hipcc"),
      "--sycl-cxx", selectedTool(options_.sycl, "SYCLCXX", "icpx"),
      "--ar", selectedTool(options_.ar, "AR", "ar")});
  for (const auto &define : options_.defines) {
    config.push_back("--define"); config.push_back(define);
  }
  auto addArchitectures = [&](const char *flag, const std::vector<std::string> &values) {
    if (values.empty()) return;
    std::string joined;
    for (const auto &value : values) joined += (joined.empty() ? "" : ",") + value;
    config.push_back(flag); config.push_back(joined);
  };
  addArchitectures("--cuda-arch", options_.cudaArchitectures);
  addArchitectures("--hip-arch", options_.hipArchitectures);
  if (options_.verbose) config.push_back("--verbose");
  auto configPath = buildDirectory_ / "meta/configure.args";
  std::ostringstream saved;
  saved << config.size() << '\n';
  for (const auto &arg : config) saved << std::quoted(arg) << '\n';
  prepareOutput(configPath, buildDirectory_);
  writeIfChanged(configPath, saved.str());

  std::ostringstream out;
  out << "# Generated by Buildir. Edit src/ or rerun buildir configure.\n"
      << "ninja_required_version = 1.10\n\n"
      << "rule configure\n  command = "
      << ninjaEscape(commandString({runner.string(), "--internal-configure",
                                     configPath.string()}))
      << "\n  description = CHECK directory protocol and content hashes\n"
      << "  generator = 1\n  restat = 1\n\n"
      << "build __buildir_check: phony\n"
      << "build build.ninja: configure | __buildir_check\n\n"
      << "rule compile\n  command = $worker\n  description = $label\n"
      << "  depfile = $dependency_file\n  deps = gcc\n  restat = 1\n\n"
      << "rule compile_explicit\n  command = $worker\n  description = $label\n"
      << "  restat = 1\n\n"
      << "rule action\n  command = $worker\n  description = $label\n"
      << "  restat = 1\n\n";
  for (const auto &a : graph) {
    saveAction(a);
    updateFingerprint(a);
    bool gccDeps = !a.depfile.empty() && depfileCompatible(a.output) &&
        std::all_of(a.inputs.begin(), a.inputs.end(), depfileCompatible);
    out << "build " << node(a.output) << ": "
        << (a.depfile.empty() ? "action" : gccDeps ? "compile" : "compile_explicit");
    // Explicit header inputs complement GCC depfiles and allow content
    // fingerprints to invalidate actions even with unchanged input mtimes.
    for (const auto &input : a.inputs) out << ' ' << node(input);
    out << " | " << node(a.descriptor) << ' ' << node(a.fingerprint)
        << ' ' << node(runner) << '\n';
    auto invocation = std::vector<std::string>{runner.string(),
                                               "--internal-action",
                                               a.descriptor.string()};
    if (options_.verbose) invocation.push_back("--verbose");
    out << "  worker = " << ninjaEscape(commandString(invocation)) << '\n'
        << "  label = " << ninjaEscape(a.kind + " " + a.label) << '\n';
    if (gccDeps)
      out << "  dependency_file = " << ninjaEscape(a.depfile.string()) << '\n';
    out << '\n';
  }
  for (const auto &name : order) {
    const auto &target = targets_.at(name);
    out << "build " << ninjaEscape(name, true) << ": phony";
    if (target.kind != Kind::Headers) out << ' ' << node(target.output);
    for (const auto &dep : target.dependencies) out << ' ' << ninjaEscape(dep, true);
    out << '\n';
  }
  // Reserve these names rather than silently overwriting target aliases.
  if (targets_.count("__buildir_check") || targets_.count("__buildir_default") ||
      targets_.count("build.ninja"))
    throw std::runtime_error("target name reserved by Ninja: "
                             "__buildir_check/__buildir_default/build.ninja");
  out << "\nbuild __buildir_default: phony";
  for (const auto &root : roots) out << ' ' << ninjaEscape(root, true);
  out << "\ndefault __buildir_default\n";
  exportCommands(order);
  auto manifest = buildDirectory_ / "build.ninja";
  prepareOutput(manifest, buildDirectory_);
  writeIfChanged(manifest, out.str());
  return graph;
}
} // namespace buildir
