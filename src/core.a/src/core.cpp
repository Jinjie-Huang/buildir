#include <buildir/core.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <thread>

#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

namespace buildir {
namespace {
class SHA256 {
  std::array<uint32_t, 8> h_{{0x6a09e667, 0xbb67ae85, 0x3c6ef372,
                            0xa54ff53a, 0x510e527f, 0x9b05688c,
                            0x1f83d9ab, 0x5be0cd19}};
  std::array<unsigned char, 64> buffer_{};
  size_t used_ = 0;
  uint64_t bytes_ = 0;
  static uint32_t rotate(uint32_t x, unsigned n) {
    return (x >> n) | (x << (32 - n));
  }
  void block(const unsigned char *p) {
    static constexpr uint32_t k[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b,
        0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01,
        0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7,
        0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
        0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152,
        0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
        0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc,
        0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819,
        0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08,
        0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f,
        0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
        0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
    uint32_t w[64];
    for (unsigned i = 0; i < 16; ++i)
      w[i] = (uint32_t(p[i * 4]) << 24) |
             (uint32_t(p[i * 4 + 1]) << 16) |
             (uint32_t(p[i * 4 + 2]) << 8) | uint32_t(p[i * 4 + 3]);
    for (unsigned i = 16; i < 64; ++i) {
      uint32_t s0 = rotate(w[i - 15], 7) ^ rotate(w[i - 15], 18) ^
                    (w[i - 15] >> 3);
      uint32_t s1 = rotate(w[i - 2], 17) ^ rotate(w[i - 2], 19) ^
                    (w[i - 2] >> 10);
      w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    auto a = h_[0], b = h_[1], c = h_[2], d = h_[3];
    auto e = h_[4], f = h_[5], g = h_[6], h = h_[7];
    for (unsigned i = 0; i < 64; ++i) {
      uint32_t s1 = rotate(e, 6) ^ rotate(e, 11) ^ rotate(e, 25);
      uint32_t ch = (e & f) ^ (~e & g);
      uint32_t t1 = h + s1 + ch + k[i] + w[i];
      uint32_t s0 = rotate(a, 2) ^ rotate(a, 13) ^ rotate(a, 22);
      uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
      uint32_t t2 = s0 + maj;
      h = g;
      g = f;
      f = e;
      e = d + t1;
      d = c;
      c = b;
      b = a;
      a = t1 + t2;
    }
    h_[0] += a; h_[1] += b; h_[2] += c; h_[3] += d;
    h_[4] += e; h_[5] += f; h_[6] += g; h_[7] += h;
  }

public:
  void add(const char *data, size_t size) {
    bytes_ += size;
    while (size) {
      size_t n = std::min(size, buffer_.size() - used_);
      std::copy_n(reinterpret_cast<const unsigned char *>(data), n,
                  buffer_.begin() + used_);
      data += n;
      size -= n;
      used_ += n;
      if (used_ == 64) {
        block(buffer_.data());
        used_ = 0;
      }
    }
  }
  std::string finish() {
    uint64_t bits = bytes_ * 8;
    buffer_[used_++] = 0x80;
    if (used_ > 56) {
      std::fill(buffer_.begin() + used_, buffer_.end(), 0);
      block(buffer_.data());
      used_ = 0;
    }
    std::fill(buffer_.begin() + used_, buffer_.begin() + 56, 0);
    for (unsigned i = 0; i < 8; ++i)
      buffer_[63 - i] = static_cast<unsigned char>(bits >> (8 * i));
    block(buffer_.data());
    std::ostringstream out;
    out << std::hex << std::setfill('0');
    for (auto value : h_)
      out << std::setw(8) << value;
    return out.str();
  }
};
std::mutex logMutex;
std::atomic<unsigned long> temporaryCounter{0};
} // namespace

std::string sha256(const std::string &data) {
  SHA256 h;
  h.add(data.data(), data.size());
  return h.finish();
}
std::string hashFile(const fs::path &path) {
  std::ifstream in(path, std::ios::binary);
  if (!in)
    throw std::runtime_error("cannot read input: " + path.string());
  SHA256 h;
  std::array<char, 65536> buffer;
  while (in) {
    in.read(buffer.data(), buffer.size());
    h.add(buffer.data(), static_cast<size_t>(in.gcount()));
  }
  if (!in.eof())
    throw std::runtime_error("failed reading input: " + path.string());
  return h.finish();
}
std::string readFile(const fs::path &path) {
  std::ifstream in(path, std::ios::binary);
  if (!in)
    throw std::runtime_error("cannot read: " + path.string());
  std::ostringstream out;
  out << in.rdbuf();
  return out.str();
}
void writeAtomic(const fs::path &path, const std::string &data) {
  fs::create_directories(path.parent_path());
  fs::path temporary = path.string() + ".tmp." + std::to_string(getpid()) +
                       "." + std::to_string(temporaryCounter++);
  try {
    {
      std::ofstream out(temporary, std::ios::binary);
      out.write(data.data(), static_cast<std::streamsize>(data.size()));
      out.close();
      if (!out)
        throw std::runtime_error("cannot write: " + temporary.string());
    }
    fs::rename(temporary, path);
  } catch (...) {
    std::error_code ignored;
    fs::remove(temporary, ignored);
    throw;
  }
}
std::string quote(const std::string &arg) {
  std::string out = "'";
  for (char c : arg)
    out += c == '\'' ? "'\\''" : std::string(1, c);
  return out + "'";
}
std::string commandString(const std::vector<std::string> &args) {
  std::string out;
  for (const auto &arg : args) {
    if (!out.empty()) out += ' ';
    out += quote(arg);
  }
  return out;
}
fs::path findExecutable(const std::string &name) {
  if (name.find('/') != std::string::npos) {
    fs::path p = fs::absolute(name);
    if (access(p.c_str(), X_OK) == 0 && fs::is_regular_file(p))
      return p.lexically_normal();
    return {};
  }
  const char *env = std::getenv("PATH");
  std::istringstream paths(env ? env : "");
  std::string directory;
  while (std::getline(paths, directory, ':')) {
    fs::path p = (directory.empty() ? fs::current_path() : fs::path(directory)) /
                 name;
    if (access(p.c_str(), X_OK) == 0 && fs::is_regular_file(p))
      return fs::absolute(p).lexically_normal();
  }
  return {};
}
bool within(const fs::path &path, const fs::path &parent) {
  auto p = path.lexically_normal(), root = parent.lexically_normal();
  auto i = p.begin();
  for (auto j = root.begin(); j != root.end(); ++j, ++i)
    if (i == p.end() || *i != *j) return false;
  return true;
}
void prepareOutput(const fs::path &path, const fs::path &build) {
  auto output = path.lexically_normal();
  auto root = build.lexically_normal();
  if (!within(output, root))
    throw std::runtime_error("output must remain inside build/: " + path.string());
  auto current = root;
  if (fs::is_symlink(current))
    throw std::runtime_error("build output path must not be a symbolic link: " +
                             current.string());
  for (const auto &part : output.parent_path().lexically_relative(root)) {
    if (part == ".") continue;
    current /= part;
    if (fs::is_symlink(current))
      throw std::runtime_error("build output path must not be a symbolic link: " +
                               current.string());
  }
  fs::create_directories(output.parent_path());
}
std::vector<fs::path> parseDepfile(const std::string &text,
                                 const fs::path &cwd) {
  std::string flattened;
  for (size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '\\' && i + 1 < text.size() && text[i + 1] == '\n') {
      flattened += ' ';
      ++i;
    } else if (text[i] == '\\' && i + 2 < text.size() &&
               text[i + 1] == '\r' && text[i + 2] == '\n') {
      flattened += ' ';
      i += 2;
    } else {
      flattened += text[i];
    }
  }
  auto colon = flattened.find(':');
  if (colon == std::string::npos)
    throw std::runtime_error("invalid compiler dependency file");
  std::vector<fs::path> result;
  std::string token;
  auto flush = [&] {
    if (token.empty()) return;
    fs::path p(token);
    result.push_back(fs::weakly_canonical(p.is_absolute() ? p : cwd / p));
    token.clear();
  };
  for (size_t i = colon + 1; i < flattened.size(); ++i) {
    char c = flattened[i];
    if (c == '\\' && i + 1 < flattened.size())
      token += flattened[++i];
    else if (c == '$' && i + 1 < flattened.size() &&
             flattened[i + 1] == '$') {
      token += '$';
      ++i;
    } else if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
      flush();
    else
      token += c;
  }
  flush();
  std::sort(result.begin(), result.end());
  result.erase(std::unique(result.begin(), result.end()), result.end());
  if (result.empty())
    throw std::runtime_error("compiler dependency file contains no inputs");
  return result;
}
ProcessResult execute(const std::vector<std::string> &args,
                      const fs::path &cwd) {
  if (args.empty()) throw std::runtime_error("empty command");
  std::vector<char *> argv;
  for (const auto &arg : args)
    argv.push_back(const_cast<char *>(arg.c_str()));
  argv.push_back(nullptr);
  int pipefd[2];
  if (pipe(pipefd) != 0) throw std::runtime_error("cannot create process pipe");
  pid_t pid = fork();
  if (pid == -1) {
    close(pipefd[0]); close(pipefd[1]);
    throw std::runtime_error("cannot fork compiler process");
  }
  if (pid == 0) {
    close(pipefd[0]);
    if (dup2(pipefd[1], STDOUT_FILENO) == -1 ||
        dup2(pipefd[1], STDERR_FILENO) == -1 || chdir(cwd.c_str()) != 0)
      _exit(126);
    close(pipefd[1]);
    execvp(argv[0], argv.data());
    static constexpr char message[] = "buildir: failed to execute command\n";
    (void)write(STDERR_FILENO, message, sizeof(message) - 1);
    _exit(127);
  }
  close(pipefd[1]);
  ProcessResult result;
  std::array<char, 8192> buffer;
  for (;;) {
    ssize_t n = read(pipefd[0], buffer.data(), buffer.size());
    if (n > 0)
      result.output.append(buffer.data(), static_cast<size_t>(n));
    else if (n == -1 && errno == EINTR)
      continue;
    else
      break;
  }
  close(pipefd[0]);
  int status = 0;
  while (waitpid(pid, &status, 0) == -1)
    if (errno != EINTR) throw std::runtime_error("cannot wait for command");
  result.status = WIFEXITED(status) ? WEXITSTATUS(status)
                                  : 128 + WTERMSIG(status);
  return result;
}
void checkedExecute(const std::vector<std::string> &args,
                    const fs::path &cwd, bool verbose) {
  if (verbose) log(commandString(args));
  auto result = execute(args, cwd);
  if (result.status != 0)
    throw std::runtime_error("command failed (" +
                             std::to_string(result.status) + "):\n" +
                             commandString(args) + "\n" + result.output);
  if (!result.output.empty()) log(result.output);
}
void log(const std::string &message) {
  std::lock_guard<std::mutex> guard(logMutex);
  std::cout << message;
  if (message.empty() || message.back() != '\n') std::cout << '\n';
  std::cout.flush();
}
void parallelFor(size_t count, unsigned jobs,
                 const std::function<void(size_t)> &function) {
  if (count == 0) return;
  std::atomic<size_t> next{0};
  std::atomic<bool> failed{false};
  std::exception_ptr error;
  std::mutex mutex;
  std::vector<std::thread> threads;
  for (unsigned i = 0; i < std::min<size_t>(std::max(1u, jobs), count); ++i)
    threads.emplace_back([&] {
      while (!failed) {
        size_t index = next++;
        if (index >= count) break;
        try {
          function(index);
        } catch (...) {
          std::lock_guard<std::mutex> guard(mutex);
          if (!error) error = std::current_exception();
          failed = true;
        }
      }
    });
  for (auto &thread : threads) thread.join();
  if (error) std::rethrow_exception(error);
}
std::string FileHashes::get(const fs::path &path) {
  std::lock_guard<std::mutex> guard(mutex_);
  auto found = hashes_.find(path);
  if (found != hashes_.end()) return found->second;
  auto value = hashFile(path);
  hashes_.emplace(path, value);
  return value;
}
void FileHashes::invalidate() {
  std::lock_guard<std::mutex> guard(mutex_);
  hashes_.clear();
}
bool loadState(const fs::path &path, State &state) {
  std::ifstream in(path);
  std::string magic;
  if (!std::getline(in, magic) || magic != "BUILDIR_STATE_1") return false;
  State loaded;
  size_t count = 0;
  if (!(in >> std::quoted(loaded.key) >> std::quoted(loaded.outputHash) >> count) ||
      count > 1000000) return false;
  for (size_t i = 0; i < count; ++i) {
    std::string p;
    if (!(in >> std::quoted(p))) return false;
    loaded.inputs.emplace_back(p);
  }
  state = std::move(loaded);
  return true;
}
void saveState(const fs::path &path, const State &state) {
  std::ostringstream out;
  out << "BUILDIR_STATE_1\n" << std::quoted(state.key) << '\n'
      << std::quoted(state.outputHash) << '\n' << state.inputs.size() << '\n';
  for (const auto &p : state.inputs) out << std::quoted(p.string()) << '\n';
  writeAtomic(path, out.str());
}
std::string inputKey(const std::string &recipe,
                     const std::vector<fs::path> &inputs, FileHashes &hashes) {
  std::string material = recipe;
  for (const auto &p : inputs) {
    material += '\0';
    material += p.string();
    material += '\0';
    material += hashes.get(p);
  }
  return sha256(material);
}
BuildLock::BuildLock(const fs::path &build)
    : directory_(build / "meta" / "lock") {
  if (fs::is_symlink(build))
    throw std::runtime_error("build/ must not be a symbolic link");
  prepareOutput(directory_, build);
  if (fs::is_symlink(directory_))
    throw std::runtime_error("build lock must not be a symbolic link");
  if (!fs::create_directory(directory_)) {
    pid_t owner = 0;
    std::ifstream(directory_ / "pid") >> owner;
    if (owner <= 0 || kill(owner, 0) == 0 || errno != ESRCH)
      throw std::runtime_error("another Buildir process owns build/meta/lock");
    fs::remove_all(directory_);
    if (!fs::create_directory(directory_))
      throw std::runtime_error("cannot acquire build directory lock");
  }
  try {
    writeAtomic(directory_ / "pid", std::to_string(getpid()) + "\n");
  } catch (...) {
    fs::remove_all(directory_);
    throw;
  }
}
BuildLock::~BuildLock() {
  std::error_code ignored;
  fs::remove_all(directory_, ignored);
}
} // namespace buildir
