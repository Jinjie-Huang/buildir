#pragma once

#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace buildir {
namespace fs = std::filesystem;

std::string sha256(const std::string &data);
std::string hashFile(const fs::path &path);
std::string readFile(const fs::path &path);
void writeAtomic(const fs::path &path, const std::string &data);
std::string quote(const std::string &arg);
std::string commandString(const std::vector<std::string> &args);
fs::path findExecutable(const std::string &name);
bool within(const fs::path &path, const fs::path &parent);
void prepareOutput(const fs::path &path, const fs::path &build);
std::vector<fs::path> parseDepfile(const std::string &text,
                                 const fs::path &cwd);

struct ProcessResult {
  int status = 0;
  std::string output;
};
ProcessResult execute(const std::vector<std::string> &args,
                      const fs::path &cwd);
void checkedExecute(const std::vector<std::string> &args,
                    const fs::path &cwd, bool verbose);
void log(const std::string &message);
void parallelFor(size_t count, unsigned jobs,
                 const std::function<void(size_t)> &function);

class FileHashes {
public:
  std::string get(const fs::path &path);
  void invalidate();

private:
  std::mutex mutex_;
  std::map<fs::path, std::string> hashes_;
};

struct State {
  std::string key;
  std::string outputHash;
  std::vector<fs::path> inputs;
};
bool loadState(const fs::path &path, State &state);
void saveState(const fs::path &path, const State &state);
std::string inputKey(const std::string &recipe,
                     const std::vector<fs::path> &inputs, FileHashes &hashes);

class BuildLock {
public:
  explicit BuildLock(const fs::path &build);
  ~BuildLock();
  BuildLock(const BuildLock &) = delete;
  BuildLock &operator=(const BuildLock &) = delete;

private:
  fs::path directory_;
};
} // namespace buildir
