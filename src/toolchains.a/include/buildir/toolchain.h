#pragma once

#include <buildir/core.h>

#include <map>
#include <string>
#include <vector>

namespace buildir {
enum class Language { Cxx, Cuda, Hip, Sycl };
std::string languageName(Language language);

struct Options {
  fs::path root;
  unsigned jobs = 1;
  std::string cxx;
  std::string nvcc;
  std::string hipcc;
  std::string sycl;
  std::string ar;
  std::string ninja;
  fs::path executable;
  std::string selection = "explicit";
  std::string standard = "17";
  bool debug = false;
  bool dryRun = false;
  bool verbose = false;
  bool force = false;
  std::vector<std::string> defines;
  std::vector<std::string> cudaArchitectures;
  std::vector<std::string> hipArchitectures;
};

// A backend plans actions; it does not execute them or decide cache hits.
class Toolchains {
public:
  explicit Toolchains(const Options &options);
  std::string compiler(Language language);
  std::string identity(Language language);
  std::string archiver();
  std::string archiverIdentity();
  std::vector<fs::path> runtimeInputs(Language language);
  std::vector<std::string>
  scan(Language language, const fs::path &source, const fs::path &depfile,
       const std::vector<fs::path> &includes, bool pic,
       const std::vector<std::string> &architectures);
  std::vector<std::string>
  compile(Language language, const fs::path &source, const fs::path &object,
          const fs::path &depfile, const std::vector<fs::path> &includes,
          bool pic, const std::vector<std::string> &architectures);
  std::vector<std::string>
  deviceLink(const std::vector<fs::path> &inputs, const fs::path &output,
             bool pic, const std::vector<std::string> &architectures);
  std::vector<std::string>
  link(Language language, const std::vector<fs::path> &inputs,
       const fs::path &output, const std::string &artifactName, bool shared,
       const std::vector<std::string> &architectures);

private:
  const Options &options_;
  std::map<Language, std::string> compilers_;
  std::map<Language, std::string> identities_;
  std::string ar_;
  std::string arIdentity_;
  bool filesystemProbed_ = false;
  fs::path filesystemLibrary_;
  void probeFilesystem();
  std::string resolve(const std::string &name, const std::string &description);
  std::string identify(const std::string &path);
  std::vector<std::string>
  flags(Language language, bool pic,
        const std::vector<std::string> &architectures);
};
} // namespace buildir
