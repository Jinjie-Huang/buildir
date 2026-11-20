#include <buildir/engine.h>

#include <algorithm>
#include <iostream>
#include <optional>
#include <regex>
#include <sstream>
#include <stdexcept>

namespace buildir {
namespace {
std::optional<Kind> directoryKind(const fs::path &path) {
  auto suffix = path.extension().string();
  if (suffix == ".a") return Kind::Static;
  if (suffix == ".so") return Kind::Shared;
  if (suffix == ".exe") return Kind::Executable;
  if (suffix == ".test") return Kind::Test;
  if (suffix == ".headers") return Kind::Headers;
  return {};
}
bool sourceFile(const fs::path &path) {
  auto ext = path.extension().string();
  return ext == ".cpp" || ext == ".cc" || ext == ".cxx" ||
         ext == ".cu" || ext == ".hip" || ext == ".sycl";
}
std::vector<std::string> policyArchitectures(const fs::path &directory,
                                            Language language) {
  const char *backend = language == Language::Cuda ? "cuda" : "hip";
  auto policy = directory / "targets" / backend;
  std::vector<std::string> result;
  if (fs::is_directory(policy)) {
    for (const auto &entry : fs::directory_iterator(policy)) {
      auto name = entry.path().filename().string();
      if (name.empty() || name[0] == '.') continue;
      const std::regex pattern(language == Language::Cuda
          ? "(sm|compute)_[0-9]+[af]?" : "gfx[0-9a-z]+");
      if (!std::regex_match(name, pattern))
        throw std::runtime_error("invalid architecture marker: " +
                                 entry.path().string());
      result.push_back(name);
    }
  }
  std::sort(result.begin(), result.end());
  return result;
}
} // namespace

std::string jsonString(const std::string &text) {
  static constexpr char digits[] = "0123456789abcdef";
  std::string out = "\"";
  for (unsigned char c : text) {
    switch (c) {
    case '"': out += "\\\""; break;
    case '\\': out += "\\\\"; break;
    case '\n': out += "\\n"; break;
    case '\r': out += "\\r"; break;
    case '\t': out += "\\t"; break;
    default:
      if (c < 32) {
        out += "\\u00";
        out += digits[c >> 4];
        out += digits[c & 15];
      } else out += static_cast<char>(c);
    }
  }
  return out + '"';
}
std::string kindName(Kind kind) {
  switch (kind) {
  case Kind::Static: return "static";
  case Kind::Shared: return "shared";
  case Kind::Executable: return "executable";
  case Kind::Test: return "test";
  case Kind::Headers: return "headers";
  }
  throw std::runtime_error("unknown target kind");
}
Project::Project(Options options)
    : options_(std::move(options)), tools_(options_) {
  options_.root = fs::canonical(options_.root);
  buildDirectory_ = options_.root / "build";
  if (!fs::is_directory(options_.root / "src"))
    throw std::runtime_error("project root must contain src/: " +
                             options_.root.string());
  if (fs::is_symlink(buildDirectory_))
    throw std::runtime_error("build/ must not be a symbolic link");
  discover();
}
fs::path Project::artifact(const Target &target) const {
  switch (target.kind) {
  case Kind::Static: return buildDirectory_ / "lib" / ("lib" + target.name + ".a");
  case Kind::Shared:
#ifdef __APPLE__
    return buildDirectory_ / "lib" / ("lib" + target.name + ".dylib");
#else
    return buildDirectory_ / "lib" / ("lib" + target.name + ".so");
#endif
  case Kind::Executable:
  case Kind::Test: return buildDirectory_ / "bin" / target.name;
  case Kind::Headers: return {};
  }
  throw std::runtime_error("unknown target kind");
}
void Project::discover() {
  auto sourceRoot = options_.root / "src";
  std::vector<fs::path> directories, allPaths;
  for (fs::recursive_directory_iterator it(sourceRoot), end; it != end; ++it) {
    auto path = it->path();
    auto filename = path.filename().string();
    if (!filename.empty() && filename[0] == '.') {
      if (it->is_directory()) it.disable_recursion_pending();
      continue;
    }
    allPaths.push_back(path.lexically_relative(sourceRoot));
    if (it->is_directory() && !it->is_symlink() && directoryKind(path))
      directories.push_back(path);
  }
  std::sort(directories.begin(), directories.end());
  std::sort(allPaths.begin(), allPaths.end());
  std::string layout;
  for (const auto &path : allPaths) {
    layout += path.generic_string() + '\n';
    if (fs::is_symlink(sourceRoot / path))
      layout += "->" + fs::read_symlink(sourceRoot / path).generic_string() + '\n';
  }
  topology_ = sha256(layout);
  for (const auto &directory : directories) {
    Target target;
    target.directory = directory;
    target.name = directory.stem().string();
    target.kind = *directoryKind(directory);
    if (!std::regex_match(target.name, std::regex("[A-Za-z0-9_][A-Za-z0-9_.-]*")))
      throw std::runtime_error("invalid target name: " + directory.string());
    auto relative = directory.lexically_relative(sourceRoot);
    target.example = relative.begin()->string() == "examples";
    if (targets_.count(target.name))
      throw std::runtime_error("ambiguous target name '" + target.name +
          "':\n" + targets_.at(target.name).directory.string() + "\n" +
          directory.string() +
          "\nEach logical name must be unique, including across .a/.so forms.");
    target.output = artifact(target);
    for (fs::recursive_directory_iterator it(directory), end; it != end; ++it) {
      auto path = it->path();
      auto filename = path.filename().string();
      if (it->is_directory() &&
          (directoryKind(path) || filename == "include" ||
           filename == "deps" || filename == "targets" ||
           (!filename.empty() && filename[0] == '.'))) {
        it.disable_recursion_pending();
        continue;
      }
      if (!it->is_regular_file() || !sourceFile(path)) continue;
      if (!within(fs::canonical(path), fs::canonical(sourceRoot)))
        throw std::runtime_error("source must remain inside src/: " +
                                 path.string());
      Source source;
      source.path = path;
      if (path.extension() == ".cu") source.language = Language::Cuda;
      else if (path.extension() == ".hip") source.language = Language::Hip;
      else if (path.extension() == ".sycl") source.language = Language::Sycl;
      else {
        for (const auto &part : path.lexically_relative(directory))
          if (part == "sycl") source.language = Language::Sycl;
      }
      target.sources.push_back(std::move(source));
    }
    std::sort(target.sources.begin(), target.sources.end(),
              [](const Source &a, const Source &b) { return a.path < b.path; });
    if (target.kind == Kind::Headers && !target.sources.empty())
      throw std::runtime_error(".headers target cannot contain translation units: " +
                               directory.string());
    if (target.kind != Kind::Headers && target.sources.empty())
      throw std::runtime_error("target contains no supported sources: " +
                               directory.string());
    auto include = directory / "include";
    if (fs::is_directory(include)) {
      publicIncludes_.push_back(include);
      for (fs::recursive_directory_iterator it(include), end; it != end; ++it) {
        const auto &entry = *it;
        auto filename = entry.path().filename().string();
        if (!filename.empty() && filename[0] == '.') {
          if (entry.is_directory()) it.disable_recursion_pending();
          continue;
        }
        if (!entry.is_regular_file()) continue;
        auto key = entry.path().lexically_relative(include).generic_string();
        if (publicHeaders_.count(key))
          throw std::runtime_error("ambiguous public header '" + key + "':\n" +
                                   publicHeaders_.at(key).string() + "\n" +
                                   entry.path().string());
        publicHeaders_[key] = entry.path();
      }
    }
    targets_.emplace(target.name, std::move(target));
  }
  std::sort(publicIncludes_.begin(), publicIncludes_.end());
  if (targets_.empty())
    throw std::runtime_error("no .a, .so, .exe, .test or .headers targets in src/");
}
std::vector<std::string>
Project::select(const std::vector<std::string> &requested, bool tests) const {
  std::vector<std::string> roots;
  for (const auto &request : requested) {
    std::string name = request;
    if (!targets_.count(name)) {
      fs::path path(request);
      if (!path.is_absolute()) path = options_.root / path;
      for (const auto &item : targets_)
        if (path.lexically_normal() == item.second.directory.lexically_normal())
          name = item.first;
    }
    if (!targets_.count(name))
      throw std::runtime_error("unknown target: " + request +
                               "\nUse 'buildir list' to see discovered targets.");
    roots.push_back(name);
  }
  if (roots.empty()) {
    for (const auto &item : targets_) {
      const auto &target = item.second;
      if (tests ? target.kind == Kind::Test
                : target.kind == Kind::Executable && !target.example)
        roots.push_back(item.first);
    }
    if (!tests && roots.empty())
      for (const auto &item : targets_)
        if (!item.second.example && item.second.kind != Kind::Test)
          roots.push_back(item.first);
  }
  std::sort(roots.begin(), roots.end());
  roots.erase(std::unique(roots.begin(), roots.end()), roots.end());
  return roots;
}
std::vector<fs::path> Project::previewInputs(const Source &source) const {
  static const std::regex include(R"(#\s*include\s*[<"]([^>"]+)[>"])");
  std::set<fs::path> visited;
  std::function<void(const fs::path &)> visit = [&](const fs::path &path) {
    auto canonical = fs::weakly_canonical(path);
    if (!visited.insert(canonical).second) return;
    auto text = readFile(path);
    for (std::sregex_iterator it(text.begin(), text.end(), include), end;
         it != end; ++it) {
      const auto name = (*it)[1].str();
      fs::path candidate = path.parent_path() / name;
      if (!fs::is_regular_file(candidate)) {
        candidate.clear();
        for (const auto &directory : source.includes)
          if (fs::is_regular_file(directory / name)) {
            candidate = directory / name;
            break;
          }
      }
      if (!candidate.empty()) visit(candidate);
    }
  };
  visit(source.path);
  return {visited.begin(), visited.end()};
}
void Project::addOwners(Target &target, const std::vector<fs::path> &inputs) {
  for (const auto &input : inputs) {
    const Target *owner = nullptr;
    for (const auto &item : targets_) {
      const auto &candidate = item.second;
      if (within(input, candidate.directory) &&
          (!owner || candidate.directory.string().size() >
                         owner->directory.string().size()))
        owner = &candidate;
    }
    if (!owner || owner->name == target.name) continue;
    if (!within(input, owner->directory / "include"))
      throw std::runtime_error("target '" + target.name +
                               "' accesses a private file of '" + owner->name +
                               "': " + input.string());
    if (owner->kind == Kind::Executable || owner->kind == Kind::Test)
      throw std::runtime_error("cannot link executable target '" + owner->name +
                               "' as a library dependency");
    target.dependencies.insert(owner->name);
  }
}
void Project::scan(Target &target) {
  if (target.scanned) return;
  auto deps = target.directory / "deps";
  if (fs::is_directory(deps)) {
    for (const auto &entry : fs::directory_iterator(deps)) {
      if (entry.path().extension() != ".dep") continue;
      if (!entry.is_regular_file() || fs::file_size(entry.path()) != 0)
        throw std::runtime_error("dependency markers must be empty files: " +
                                 entry.path().string());
      auto name = entry.path().stem().string();
      if (!targets_.count(name))
        throw std::runtime_error("unknown dependency marker: " +
                                 entry.path().string());
      if (targets_.at(name).kind == Kind::Executable ||
          targets_.at(name).kind == Kind::Test)
        throw std::runtime_error("dependency marker must name a library: " + name);
      target.dependencies.insert(name);
    }
  }
  bool pic = target.kind == Kind::Static || target.kind == Kind::Shared;
  for (auto &source : target.sources) {
    source.includes = {target.directory};
    source.includes.insert(source.includes.end(), publicIncludes_.begin(),
                           publicIncludes_.end());
    if (source.language == Language::Cuda)
      source.architectures = options_.cudaArchitectures.empty()
          ? policyArchitectures(target.directory, source.language)
          : options_.cudaArchitectures;
    else if (source.language == Language::Hip)
      source.architectures = options_.hipArchitectures.empty()
          ? policyArchitectures(target.directory, source.language)
          : options_.hipArchitectures;
    std::string material = tools_.identity(source.language) +
        kindName(target.kind) + options_.standard + (options_.debug ? "debug" : "release");
    for (const auto &define : options_.defines) material += '\0' + define;
    for (const auto &arch : source.architectures) material += '\0' + arch;
    auto variant = sha256(material).substr(0, 20);
    source.object = buildDirectory_ / "obj" / variant /
        target.directory.lexically_relative(options_.root / "src") /
        source.path.lexically_relative(target.directory);
    source.object += ".o";
    source.depfile = source.object.string() + ".d";
    source.state = source.object.string() + ".state";
    source.command = tools_.compile(source.language, source.path, source.object,
        source.depfile, source.includes, pic, source.architectures);
    source.recipe = "buildir-compile-v1\n" + tools_.identity(source.language) +
                    '\n' + commandString(source.command);
    if (options_.dryRun) {
      source.inputs = previewInputs(source);
      addOwners(target, source.inputs);
      continue;
    }
    prepareOutput(source.object, buildDirectory_);
    auto scanDepfile = fs::path(source.object.string() + ".scan.d");
    auto scanState = fs::path(source.object.string() + ".scan.state");
    auto args = tools_.scan(source.language, source.path, scanDepfile,
                            source.includes, pic, source.architectures);
    auto recipe = "buildir-scan-v1\n" + tools_.identity(source.language) +
                  topology_ + commandString(args);
    State old;
    bool reusable = !options_.force && loadState(scanState, old) &&
                    fs::is_regular_file(scanDepfile);
    if (reusable) {
      try {
        reusable = inputKey(recipe, old.inputs, hashes_) == old.key &&
                   hashes_.get(scanDepfile) == old.outputHash;
      } catch (const std::exception &) { reusable = false; }
    }
    if (reusable) {
      source.inputs = old.inputs;
    } else {
      prepareOutput(scanDepfile, buildDirectory_);
      auto temporary = fs::path(scanDepfile.string() + ".tmp");
      fs::remove(temporary);
      auto invocation = tools_.scan(source.language, source.path, temporary,
                                   source.includes, pic, source.architectures);
      if (options_.verbose) log("[SCAN] " + source.path.string());
      checkedExecute(invocation, options_.root, options_.verbose);
      source.inputs = parseDepfile(readFile(temporary), options_.root);
      fs::rename(temporary, scanDepfile);
      saveState(scanState, {inputKey(recipe, source.inputs, hashes_),
                            hashFile(scanDepfile), source.inputs});
    }
    addOwners(target, source.inputs);
  }
  target.scanned = true;
}
std::vector<std::string> Project::plan(const std::vector<std::string> &roots) {
  if (options_.dryRun)
    log("[PREVIEW] Include discovery is conservative; macro/conditional "
        "dependencies require a real compiler scan.");
  std::map<std::string, int> colors;
  std::vector<std::string> order, stack;
  std::function<void(const std::string &)> visit = [&](const std::string &name) {
    if (colors[name] == 2) return;
    if (colors[name] == 1) {
      std::string message = "dependency cycle: ";
      for (const auto &entry : stack) message += entry + " -> ";
      throw std::runtime_error(message + name);
    }
    colors[name] = 1;
    stack.push_back(name);
    auto &target = targets_.at(name);
    scan(target);
    for (const auto &dependency : target.dependencies) visit(dependency);
    stack.pop_back();
    colors[name] = 2;
    order.push_back(name);
  };
  for (const auto &root : roots) visit(root);
  return order;
}
std::vector<std::string> Project::linkOrder(const Target &target) const {
  std::set<std::string> nodes;
  std::function<void(const std::string &)> collect = [&](const std::string &name) {
    if (!nodes.insert(name).second) return;
    for (const auto &dep : targets_.at(name).dependencies) collect(dep);
  };
  for (const auto &dep : target.dependencies) collect(dep);
  std::map<std::string, unsigned> incoming;
  for (const auto &name : nodes) incoming[name] = 0;
  for (const auto &name : nodes)
    for (const auto &dep : targets_.at(name).dependencies) ++incoming[dep];
  std::set<std::string> ready;
  for (const auto &item : incoming) if (item.second == 0) ready.insert(item.first);
  std::vector<std::string> order;
  while (!ready.empty()) {
    auto name = *ready.begin();
    ready.erase(ready.begin());
    order.push_back(name);
    for (const auto &dep : targets_.at(name).dependencies)
      if (--incoming[dep] == 0) ready.insert(dep);
  }
  if (order.size() != nodes.size())
    throw std::runtime_error("cycle in link dependencies");
  return order;
}
void Project::list() const {
  for (const auto &item : targets_)
    log(item.first + "\t" + kindName(item.second.kind) + "\t" +
        item.second.directory.lexically_relative(options_.root).generic_string());
}
void Project::graph(const std::vector<std::string> &roots,
                    const std::string &format) {
  auto order = plan(roots);
  if (format == "json") {
    std::cout << "{\"targets\":[";
    bool first = true;
    for (const auto &name : order) {
      if (!first) std::cout << ',';
      first = false;
      const auto &target = targets_.at(name);
      std::cout << "{\"name\":" << jsonString(name)
                << ",\"kind\":" << jsonString(kindName(target.kind))
                << ",\"directory\":" << jsonString(target.directory.string())
                << ",\"output\":" << jsonString(target.output.string())
                << ",\"dependencies\":[";
      bool firstDep = true;
      for (const auto &dep : target.dependencies) {
        if (!firstDep) std::cout << ',';
        firstDep = false;
        std::cout << jsonString(dep);
      }
      std::cout << "]}";
    }
    std::cout << "]}\n";
  } else if (format == "dot") {
    std::cout << "digraph buildir {\n";
    for (const auto &name : order) {
      std::cout << "  " << jsonString(name) << ";\n";
      for (const auto &dep : targets_.at(name).dependencies)
        std::cout << "  " << jsonString(name) << " -> " << jsonString(dep) << ";\n";
    }
    std::cout << "}\n";
  } else {
    for (const auto &name : order) {
      const auto &target = targets_.at(name);
      std::string line = name + " [" + kindName(target.kind) + "]";
      for (const auto &dep : target.dependencies) line += " -> " + dep;
      log(line);
    }
  }
}
} // namespace buildir
