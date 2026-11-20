#include <cuda_runtime.h>
#include <iostream>

__global__ void add(const float *a, const float *b, float *out) {
  const unsigned i = threadIdx.x;
  out[i] = a[i] + b[i];
}
int main() {
  constexpr unsigned count = 4;
  float *a = nullptr, *b = nullptr, *out = nullptr;
  auto check = [](cudaError_t status) {
    if (status != cudaSuccess) {
      std::cerr << cudaGetErrorString(status) << '\n';
      return false;
    }
    return true;
  };
  if (!check(cudaMallocManaged(&a, count * sizeof(float))) ||
      !check(cudaMallocManaged(&b, count * sizeof(float))) ||
      !check(cudaMallocManaged(&out, count * sizeof(float)))) {
    cudaFree(a); cudaFree(b); cudaFree(out);
    return 1;
  }
  for (unsigned i = 0; i < count; ++i) { a[i] = float(i); b[i] = 10.0f; }
  add<<<1, count>>>(a, b, out);
  if (!check(cudaGetLastError()) || !check(cudaDeviceSynchronize())) {
    cudaFree(a); cudaFree(b); cudaFree(out);
    return 1;
  }
  bool correct = true;
  for (unsigned i = 0; i < count; ++i)
    correct = correct && out[i] == float(i) + 10.0f;
  cudaFree(a); cudaFree(b); cudaFree(out);
  std::cout << (correct ? "CUDA vector add passed\n" : "CUDA vector add failed\n");
  return correct ? 0 : 1;
}
