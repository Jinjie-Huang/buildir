#include <buildir/engine.h>

#include <algorithm>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <stdexcept>

#include <unistd.h>

namespace buildir {
void writeIfChanged(const fs::path &path, const std::string &text) {
  if (fs::is_regular_file(path) && readFile(path) == text) return;
  writeAtomic(path, text);
}
namespace {
void paths(std::ostream &out, const std::vector<fs::path> &values) {
  out << values.size() << '\n';
  for (const auto &value : values) out << std::quoted(value.string()) << '\n';
}
std::vector<std::string> strings(std::istream &in) {
  size_t count = 0;
  if (!(in >> count) || count > 1000000)
    throw std::runtime_error("invalid Buildir metadata");
  std::vector<std::string> values;
  for (size_t i = 0; i < count; ++i) {
    std::string value;
    if (!(in >> std::quoted(value)))
      throw std::runtime_error("truncated Buildir metadata");
    values.push_back(value);
  }
  return values;
}
std::string status(const Action &action, const std::string &key,
                   FileHashes &hashes, bool forced) {
  if (forced) return "forced rebuild";
  if (!fs::is_regular_file(action.output)) return "output missing";
  State state;
  if (!loadState(action.state, state)) return "build state missing or invalid";
  if (state.key != key) return "input contents or build recipe changed";
  if (state.outputHash != hashes.get(action.output))
    return "output contents changed";
  return {};
}
std::string fingerprint(const std::string &key, bool valid) {
  return key + (valid ? "\nvalid\n" : "\ninvalid\n");
}
std::string makePath(const fs::path &path) {
  std::string result;
  for (char c : path.generic_string()) {
    if (c == '$') result += "$$";
    else {
      if (c == ' ' || c == '#' || c == '\\' || c == ':') result += '\\';
      result += c;
    }
  }
  return result;
}
fs::path cacheDirectory(const Action &action, const std::string &key) {
  return action.root / "build/cache/artifacts" / key.substr(0, 2) / key;
}
// Cache records are independently validated. Missing, partial or corrupt
// entries are misses, never a reason to trust an unverified artifact.
bool restore(const Action &action, const std::string &key,
             const fs::path &temporary, const fs::path &depTemporary) {
  auto directory = cacheDirectory(action, key);
  prepareOutput(directory / "output", action.root / "build");
  State record;
  try {
    if (!loadState(directory / "state", record) || record.key != key ||
        record.inputs != action.inputs ||
        !fs::is_regular_file(directory / "output") ||
        hashFile(directory / "output") != record.outputHash)
      return false;
    if (!action.depfile.empty()) {
      State depState;
      if (!loadState(directory / "dep.state", depState) ||
          depState.key != key ||
          hashFile(directory / "depfile") != depState.outputHash ||
          parseDepfile(readFile(directory / "depfile"), action.root) != action.inputs)
        return false;
      fs::copy_file(directory / "depfile", depTemporary,
                    fs::copy_options::overwrite_existing);
    }
    fs::copy_file(directory / "output", temporary,
                  fs::copy_options::overwrite_existing);
    // Preserve executable bits; the final output might previously be corrupt.
    fs::permissions(temporary, fs::status(directory / "output").permissions());
    return true;
  } catch (const std::exception &) {
    return false;
  }
}
void publishCache(const Action &action, const State &state) {
  auto directory = cacheDirectory(action, state.key);
  prepareOutput(directory / "output", action.root / "build");
  auto staging = fs::path(directory.string() + ".tmp." + std::to_string(getpid()));
  prepareOutput(staging / "output", action.root / "build");
  try {
    fs::copy_file(action.output, staging / "output",
                  fs::copy_options::overwrite_existing);
    saveState(staging / "state", state);
    if (!action.depfile.empty()) {
      fs::copy_file(action.depfile, staging / "depfile",
                    fs::copy_options::overwrite_existing);
      saveState(staging / "dep.state",
                {state.key, hashFile(action.depfile), action.inputs});
    }
    // Each output has a distinct recipe/key, so independent Ninja workers
    // never publish the same entry.
    fs::remove_all(directory);
    fs::rename(staging, directory);
  } catch (...) {
    std::error_code ignored;
    fs::remove_all(staging, ignored);
    throw;
  }
}
} // namespace
void saveAction(const Action &a) {
  std::ostringstream out;
  out << "BUILDIR_ACTION_1\n";
  for (const auto &value : {a.kind, a.label, a.recipe, a.root.string(),
                           a.output.string(), a.depfile.string(), a.state.string(),
                           a.fingerprint.string(), a.descriptor.string(),
                           a.result.string(), a.force.string()})
    out << std::quoted(value) << '\n';
  paths(out, a.inputs);
  out << a.command.size() << '\n';
  for (const auto &arg : a.command) out << std::quoted(arg) << '\n';
  prepareOutput(a.descriptor, a.root / "build");
  writeIfChanged(a.descriptor, out.str());
}
Action loadAction(const fs::path &path) {
  std::ifstream in(path);
  std::string magic;
  std::getline(in, magic);
  if (magic != "BUILDIR_ACTION_1")
    throw std::runtime_error("invalid action: " + path.string());
  Action a;
  std::string root, output, depfile, state, stamp, descriptor, result, force;
  if (!(in >> std::quoted(a.kind) >> std::quoted(a.label) >> std::quoted(a.recipe)
           >> std::quoted(root) >> std::quoted(output) >> std::quoted(depfile)
           >> std::quoted(state) >> std::quoted(stamp) >> std::quoted(descriptor)
           >> std::quoted(result) >> std::quoted(force)))
    throw std::runtime_error("truncated action: " + path.string());
  a.root = root; a.output = output; a.depfile = depfile; a.state = state;
  a.fingerprint = stamp; a.descriptor = descriptor; a.result = result; a.force = force;
  for (const auto &p : strings(in)) a.inputs.emplace_back(p);
  a.command = strings(in);
  return a;
}
std::vector<std::string> loadArguments(const fs::path &path) {
  std::ifstream in(path);
  return strings(in);
}
void updateFingerprint(const Action &a) {
  FileHashes hashes;
  std::string text;
  try {
    auto key = inputKey(a.recipe, a.inputs, hashes);
    text = fingerprint(key, status(a, key, hashes, fs::exists(a.force)).empty());
  } catch (const std::exception &) {
    // Missing generated objects will be produced by preceding Ninja edges.
    text = sha256(a.recipe) + "\npending\n";
  }
  prepareOutput(a.fingerprint, a.root / "build");
  writeIfChanged(a.fingerprint, text);
}
int executeAction(const fs::path &path, bool verbose) {
  auto a = loadAction(path);
  auto build = a.root / "build";
  for (const auto &output : {a.output, a.state, a.fingerprint, a.result, a.force})
    prepareOutput(output, build);
  if (!a.depfile.empty()) prepareOutput(a.depfile, build);
  FileHashes hashes;
  auto key = inputKey(a.recipe, a.inputs, hashes);
  bool forced = fs::exists(a.force);
  auto why = status(a, key, hashes, forced);
  auto finish = [&](const std::string &result) {
    writeAtomic(a.result, result + '\n');
    fs::remove(a.force);
  };
  if (why.empty()) {
    if (verbose) log("[CACHE] " + a.label);
    // A changed command with byte-identical inputs can schedule an action
    // even when its content state is already current.
    writeIfChanged(a.fingerprint, fingerprint(key, true));
    finish("reused");
    return 0;
  }
  auto temporary = fs::path(a.output.string() + ".tmp");
  auto depTemporary = fs::path(a.depfile.string() + ".tmp");
  fs::remove(temporary);
  if (!a.depfile.empty()) fs::remove(depTemporary);
  try {
    bool restored = !forced && restore(a, key, temporary, depTemporary);
    log("[" + (restored ? std::string("RESTORE ") : std::string()) +
        a.kind + "] " + a.label + " (" + why + ")");
    if (!restored) {
      auto args = a.command;
      // -MQ/-MT names the final object, while -o/-MF name temporary files.
      for (size_t i = 1; i < args.size(); ++i) {
        if (args[i - 1] == "-o" || (a.kind == "AR" && i == 2))
          args[i] = temporary.string();
        else if (args[i - 1] == "-MF")
          args[i] = depTemporary.string();
      }
      checkedExecute(args, a.root, verbose);
    }
    auto inputs = a.depfile.empty() ? a.inputs
        : parseDepfile(readFile(depTemporary), a.root);
    FileHashes fresh;
    if (inputs != a.inputs || inputKey(a.recipe, inputs, fresh) != key)
      throw std::runtime_error("inputs changed during action: " + a.label +
                               "\nRun the build again.");
    if (!a.depfile.empty() && a.kind == "CUDA" && !restored) {
      std::string dep = makePath(a.output) + ":";
      for (const auto &input : inputs) dep += " \\\n  " + makePath(input);
      writeAtomic(depTemporary, dep + '\n');
    }
    State state{key, hashFile(temporary), inputs};
    // Publish the fingerprint before the output so Ninja's timestamp checks
    // agree with the content checks on the next invocation.
    writeIfChanged(a.fingerprint, fingerprint(key, true));
    fs::rename(temporary, a.output);
    fs::last_write_time(a.output, fs::file_time_type::clock::now());
    if (!a.depfile.empty()) fs::rename(depTemporary, a.depfile);
    saveState(a.state, state);
    if (!restored) publishCache(a, state);
    finish(restored ? "restored" : (a.depfile.empty() ? "linked" : "compiled"));
  } catch (...) {
    std::error_code ignored;
    fs::remove(temporary, ignored);
    if (!a.depfile.empty()) fs::remove(depTemporary, ignored);
    throw;
  }
  return 0;
}
} // namespace buildir
