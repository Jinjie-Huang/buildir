#include <buildir/toolchain.h>

#include <cstdlib>
#include <stdexcept>

namespace buildir {
namespace {
std::string environment(const char *key, const char *fallback) {
  const char *value = std::getenv(key);
  return value && *value ? value : fallback;
}
void append(std::vector<std::string> &args,
            const std::vector<std::string> &extra) {
  args.insert(args.end(), extra.begin(), extra.end());
}
void linkerFlag(std::vector<std::string> &args, Language language,
                const std::string &flag, const std::string &value) {
  if (language == Language::Cuda)
    append(args, {"-Xlinker", flag, "-Xlinker", value});
  else
    args.push_back("-Wl," + flag + "," + value);
}
} // namespace
std::string languageName(Language language) {
  switch (language) {
  case Language::Cxx: return "CXX";
  case Language::Cuda: return "CUDA";
  case Language::Hip: return "HIP";
  case Language::Sycl: return "SYCL";
  }
  throw std::runtime_error("unknown source language");
}
Toolchains::Toolchains(const Options &options) : options_(options) {}
std::string Toolchains::resolve(const std::string &name,
                               const std::string &description) {
  auto path = findExecutable(name);
  if (!path.empty()) return path.string();
  if (options_.dryRun) return name;
  throw std::runtime_error(description + " not found: " + name +
                           "\nInstall its toolchain or select its executable "
                           "with the corresponding command-line option.");
}
std::string Toolchains::compiler(Language language) {
  auto existing = compilers_.find(language);
  if (existing != compilers_.end()) return existing->second;
  std::string name;
  switch (language) {
  case Language::Cxx:
    name = options_.cxx.empty() ? environment("CXX", "c++") : options_.cxx;
    break;
  case Language::Cuda:
    name = options_.nvcc.empty() ? environment("NVCC", "nvcc") : options_.nvcc;
    break;
  case Language::Hip:
    name = options_.hipcc.empty() ? environment("HIPCC", "hipcc") : options_.hipcc;
    break;
  case Language::Sycl:
    name = options_.sycl.empty() ? environment("SYCLCXX", "icpx") : options_.sycl;
    break;
  }
  auto value = resolve(name, languageName(language) + " compiler");
  compilers_[language] = value;
  return value;
}
std::string Toolchains::identify(const std::string &path) {
  if (options_.dryRun) return "preview:" + path;
  auto result = execute({path, "--version"}, options_.root);
  if (result.status != 0)
    throw std::runtime_error("cannot identify tool: " + path + "\n" +
                             result.output);
  std::string material = path + '\0' + hashFile(path) + '\0' + result.output;
  for (const char *name : {"PATH", "CPATH", "CPLUS_INCLUDE_PATH",
                          "C_INCLUDE_PATH", "LIBRARY_PATH", "SDKROOT",
                          "MACOSX_DEPLOYMENT_TARGET",
                          "COMPILER_PATH", "GCC_EXEC_PREFIX",
                          "CUDA_HOME", "CUDA_PATH", "ROCM_PATH"}) {
    material += '\0';
    material += name;
    const char *value = std::getenv(name);
    material += '\0';
    if (value) material += value;
  }
  return sha256(material);
}
std::string Toolchains::identity(Language language) {
  auto existing = identities_.find(language);
  if (existing != identities_.end()) return existing->second;
  std::string value = identify(compiler(language));
  if (language == Language::Cuda)
    value = sha256(value + identity(Language::Cxx));
  identities_[language] = value;
  return value;
}
std::string Toolchains::archiver() {
  if (ar_.empty())
    ar_ = resolve(options_.ar.empty() ? environment("AR", "ar") : options_.ar,
                  "archiver");
  return ar_;
}
std::string Toolchains::archiverIdentity() {
  // Apple's ar does not accept --version.
  if (arIdentity_.empty()) {
    const char *zeroDate = std::getenv("ZERO_AR_DATE");
    arIdentity_ = options_.dryRun ? "preview:" + archiver()
                                 : sha256(archiver() + hashFile(archiver()) +
                                          (zeroDate ? zeroDate : ""));
  }
  return arIdentity_;
}
void Toolchains::probeFilesystem() {
  if (filesystemProbed_ || options_.dryRun) return;
  auto driver = compiler(Language::Cxx);
  auto lookup = execute({driver, "-print-file-name=libstdc++fs.a"}, options_.root);
  auto name = lookup.output;
  while (!name.empty() && (name.back() == '\n' || name.back() == '\r'))
    name.pop_back();
  fs::path candidate;
  if (lookup.status == 0 && !name.empty()) {
    auto path = fs::path(name);
    if (path.is_relative()) path = options_.root / path;
    if (fs::is_regular_file(path)) candidate = path.lexically_normal();
  }
  auto recipe = "buildir-filesystem-v1\n" + identity(Language::Cxx) +
                "\n" + options_.standard + "\n" + candidate.string();
  auto build = options_.root / "build";
  auto directory = build / "meta/toolchains" / sha256(recipe);
  auto source = directory / "filesystem.cpp";
  auto resultPath = directory / "filesystem.library";
  auto statePath = directory / "filesystem.state";
  auto binary = directory / "filesystem.tmp";
  auto depfile = directory / "filesystem.d.tmp";
  for (const auto &path : {source, resultPath, statePath, binary, depfile})
    prepareOutput(path, build);
  const std::string text = "#include <filesystem>\n"
      "int main() { return std::filesystem::exists(\".\") ? 0 : 1; }\n";
  if (!fs::is_regular_file(source) || readFile(source) != text)
    writeAtomic(source, text);
  State old;
  FileHashes hashes;
  if (loadState(statePath, old) && fs::is_regular_file(resultPath)) {
    try {
      if (inputKey(recipe, old.inputs, hashes) == old.key &&
          hashes.get(resultPath) == old.outputHash) {
        filesystemLibrary_ = readFile(resultPath);
        filesystemProbed_ = true;
        return;
      }
    } catch (const std::exception &) {}
  }
  fs::remove(binary);
  fs::remove(depfile);
  std::vector<std::string> args{driver, "-std=c++" + options_.standard,
      "-pthread", "-MD", "-MF", depfile.string(), source.string(),
      "-o", binary.string()};
  if (options_.verbose) log("[PROBE] C++ filesystem: " + driver);
  auto result = execute(args, options_.root);
  if (result.status != 0 && !candidate.empty()) {
    args.push_back(candidate.string());
    result = execute(args, options_.root);
    if (result.status == 0) filesystemLibrary_ = candidate;
  }
  if (result.status != 0) {
    fs::remove(binary);
    fs::remove(depfile);
    throw std::runtime_error("C++ compiler cannot link std::filesystem: " +
                             driver + "\n" + result.output);
  }
  auto inputs = parseDepfile(readFile(depfile), options_.root);
  if (!filesystemLibrary_.empty()) inputs.push_back(filesystemLibrary_);
  FileHashes fresh;
  writeAtomic(resultPath, filesystemLibrary_.string());
  saveState(statePath, {inputKey(recipe, inputs, fresh),
                        hashFile(resultPath), inputs});
  fs::remove(binary);
  fs::remove(depfile);
  filesystemProbed_ = true;
}
std::vector<fs::path> Toolchains::runtimeInputs(Language language) {
  // CUDA uses the selected C++ host compiler; HIP/SYCL own their runtimes.
  if (language != Language::Cxx && language != Language::Cuda) return {};
  probeFilesystem();
  if (filesystemLibrary_.empty()) return {};
  return {filesystemLibrary_};
}
std::vector<std::string>
Toolchains::flags(Language language, bool pic,
                  const std::vector<std::string> &architectures) {
  std::vector<std::string> args{"-std=c++" + options_.standard,
                               options_.debug ? "-O0" : "-O2"};
  if (options_.debug)
    args.push_back("-g");
  else
    args.push_back("-DNDEBUG");
  for (const auto &define : options_.defines) args.push_back("-D" + define);
  if (language == Language::Cuda) {
    append(args, {"-ccbin", compiler(Language::Cxx), "-rdc=true",
                  "-Xcompiler", "-pthread"});
    if (pic) append(args, {"-Xcompiler", "-fPIC"});
    for (const auto &arch : architectures) {
      auto suffix = arch.substr(arch.find('_') + 1);
      args.push_back("-gencode=arch=compute_" + suffix + ",code=" + arch);
    }
  } else {
    args.push_back("-pthread");
    if (pic) args.push_back("-fPIC");
    if (language == Language::Hip) {
      append(args, {"-x", "hip", "-fgpu-rdc"});
      for (const auto &arch : architectures)
        args.push_back("--offload-arch=" + arch);
    } else if (language == Language::Sycl)
      args.push_back("-fsycl");
  }
  return args;
}
std::vector<std::string>
Toolchains::scan(Language language, const fs::path &source,
                 const fs::path &depfile, const std::vector<fs::path> &includes,
                 bool pic, const std::vector<std::string> &architectures) {
  std::vector<std::string> args{compiler(language)};
  append(args, flags(language, pic, architectures));
  for (const auto &path : includes) append(args, {"-I", path.string()});
  append(args, {"-M", "-MT", "buildir", "-MF", depfile.string(), source.string()});
  return args;
}
std::vector<std::string>
Toolchains::compile(Language language, const fs::path &source,
                    const fs::path &object, const fs::path &depfile,
                    const std::vector<fs::path> &includes, bool pic,
                    const std::vector<std::string> &architectures) {
  std::vector<std::string> args{compiler(language)};
  append(args, flags(language, pic, architectures));
  for (const auto &path : includes) append(args, {"-I", path.string()});
  // nvcc supports -MT, but not GCC/Clang's Make-quoting option -MQ.
  // The action worker normalizes its dependency target for Ninja.
  append(args, {"-MD", language == Language::Cuda ? "-MT" : "-MQ",
                language == Language::Cuda ? "buildir" : object.string(),
                "-MF", depfile.string(),
                "-c", source.string(), "-o", object.string()});
  return args;
}
std::vector<std::string>
Toolchains::deviceLink(const std::vector<fs::path> &inputs,
                       const fs::path &output, bool pic,
                       const std::vector<std::string> &architectures) {
  std::vector<std::string> args{compiler(Language::Cuda), "-dlink",
                               "-ccbin", compiler(Language::Cxx)};
  if (pic) append(args, {"-Xcompiler", "-fPIC"});
  for (const auto &arch : architectures) {
    auto suffix = arch.substr(arch.find('_') + 1);
    args.push_back("-gencode=arch=compute_" + suffix + ",code=" + arch);
  }
  for (const auto &input : inputs) args.push_back(input.string());
  append(args, {"-o", output.string()});
  return args;
}
std::vector<std::string>
Toolchains::link(Language language, const std::vector<fs::path> &inputs,
                 const fs::path &output, const std::string &artifactName,
                 bool shared, const std::vector<std::string> &architectures) {
  std::vector<std::string> args{compiler(language)};
  if (shared) args.push_back("-shared");
  if (language == Language::Cuda) {
    append(args, {"-ccbin", compiler(Language::Cxx),
                  "-Xcompiler", "-pthread"});
  } else {
    args.push_back("-pthread");
    if (language == Language::Hip) {
      args.push_back("-fgpu-rdc");
      for (const auto &arch : architectures)
        args.push_back("--offload-arch=" + arch);
    }
    if (language == Language::Sycl) args.push_back("-fsycl");
  }
  for (const auto &input : inputs) args.push_back(input.string());
  for (const auto &runtime : runtimeInputs(language))
    args.push_back(runtime.string());
#ifdef __APPLE__
  linkerFlag(args, language, "-rpath",
             shared ? "@loader_path" : "@loader_path/../lib");
  if (shared)
    linkerFlag(args, language, "-install_name", "@rpath/" + artifactName);
#else
  linkerFlag(args, language, "-rpath", shared ? "$ORIGIN" : "$ORIGIN/../lib");
  if (shared) linkerFlag(args, language, "-soname", artifactName);
#endif
  append(args, {"-o", output.string()});
  return args;
}
} // namespace buildir
