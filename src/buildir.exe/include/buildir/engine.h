#pragma once

#include <buildir/toolchain.h>

#include <set>

namespace buildir {
enum class Kind { Static, Shared, Executable, Test, Headers };
struct Source {
  fs::path path;
  fs::path object;
  fs::path depfile;
  fs::path state;
  Language language = Language::Cxx;
  std::vector<std::string> architectures;
  std::vector<fs::path> inputs;
  std::vector<fs::path> includes;
  std::vector<std::string> command;
  std::string recipe;
};
struct Target {
  std::string name;
  fs::path directory;
  Kind kind;
  bool example = false;
  std::vector<Source> sources;
  std::set<std::string> dependencies;
  fs::path output;
  bool scanned = false;
};
// Serialized actions are data, not shell programs. Ninja invokes a small
// worker which validates content keys and executes the argument vector.
struct Action {
  std::string kind, label, recipe;
  fs::path root, output, depfile, state, fingerprint, descriptor, result, force;
  std::vector<fs::path> inputs;
  std::vector<std::string> command;
};
void saveAction(const Action &action);
Action loadAction(const fs::path &path);
void updateFingerprint(const Action &action);
int executeAction(const fs::path &path, bool verbose);
void writeIfChanged(const fs::path &path, const std::string &text);
std::vector<std::string> loadArguments(const fs::path &path);
std::string jsonString(const std::string &text);
std::string kindName(Kind kind);
int cli(int argc, char **argv);

class Project {
public:
  explicit Project(Options options);
  std::vector<std::string> select(const std::vector<std::string> &requested,
                                  bool tests = false) const;
  std::vector<std::string> plan(const std::vector<std::string> &roots);
  void build(const std::vector<std::string> &roots);
  std::vector<Action> configure(const std::vector<std::string> &roots);
  void explain(const std::vector<std::string> &roots);
  void graph(const std::vector<std::string> &roots, const std::string &format);
  void list() const;
  int run(const std::string &target, const std::vector<std::string> &args);
  int test();

private:
  Options options_;
  Toolchains tools_;
  std::map<std::string, Target> targets_;
  std::vector<fs::path> publicIncludes_;
  std::map<std::string, fs::path> publicHeaders_;
  std::string topology_;
  fs::path buildDirectory_;
  FileHashes hashes_;
  void discover();
  void scan(Target &target);
  std::vector<fs::path> previewInputs(const Source &source) const;
  void addOwners(Target &target, const std::vector<fs::path> &inputs);
  std::vector<std::string> linkOrder(const Target &target) const;
  fs::path artifact(const Target &target) const;
  std::vector<Action> actions(const std::vector<std::string> &order);
  std::string reason(const fs::path &state, const fs::path &output,
                     const std::string &key);
  Language linkLanguage(const Target &target) const;
  std::vector<std::string> linkArchitectures(const Target &target,
                                            Language language) const;
  void exportCommands(const std::vector<std::string> &order);
};
} // namespace buildir
