#include <buildir/toolchain.h>

#include <algorithm>
#include <iostream>
#include <stdexcept>

int main() {
  using namespace buildir;
  Options options;
  options.root = fs::current_path();
  options.dryRun = true;
  options.nvcc = "/nonexistent/buildir-test-nvcc";
  options.hipcc = "/nonexistent/buildir-test-hipcc";
  options.sycl = "/nonexistent/buildir-test-sycl";
  Toolchains tools(options);
  auto has = [](const std::vector<std::string> &args, const std::string &arg) {
    return std::find(args.begin(), args.end(), arg) != args.end();
  };
  auto require = [](bool condition, const char *message) {
    if (!condition) throw std::runtime_error(message);
  };
  auto cuda = tools.compile(Language::Cuda, "/tmp/kernel.cu", "/tmp/kernel.o",
      "/tmp/kernel.d", {"/tmp/include path"}, true, {"sm_90"});
  require(has(cuda, "-rdc=true"), "CUDA separate compilation policy");
  require(has(cuda, "-gencode=arch=compute_90,code=sm_90"), "CUDA architecture");
  require(has(cuda, "-fPIC"), "CUDA host PIC forwarding");
  require(has(cuda, "-MT") && !has(cuda, "-MQ"),
          "CUDA dependency target uses supported nvcc options");
  auto link = tools.deviceLink({"/tmp/kernel.o", "/tmp/libhelper.a"},
                               "/tmp/device.o", true, {"sm_90"});
  require(has(link, "-dlink") && has(link, "/tmp/libhelper.a"),
          "CUDA device-link inputs");
  auto hip = tools.compile(Language::Hip, "/tmp/kernel.hip", "/tmp/kernel.o",
                            "/tmp/kernel.d", {}, true, {"gfx90a"});
  require(has(hip, "-fgpu-rdc") && has(hip, "--offload-arch=gfx90a"),
          "HIP separate compilation and target");
  auto sycl = tools.compile(Language::Sycl, "/tmp/kernel.sycl", "/tmp/kernel.o",
                             "/tmp/kernel.d", {}, false, {});
  require(has(sycl, "-fsycl"), "SYCL compilation mode");
  std::cout << "Backend command planning checks passed (no GPU execution)\n";
}
