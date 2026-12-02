#include <gtest/gtest.h>

#include <onnxruntime_cxx_api.h>

#include <array>
#include <cstdint>
#include <string>

namespace {

/* y = x + [1, 2, 3] for a float tensor x of shape [3]: an ONNX model (IR 8,
   opset 17) serialized with the onnx Python package */
const unsigned char ADD_MODEL[] = {
    0x08, 0x08, 0x12, 0x09, 0x73, 0x6f, 0x61, 0x72, 0x2d, 0x74, 0x65, 0x73,
    0x74, 0x3a, 0x4e, 0x0a, 0x0e, 0x0a, 0x01, 0x78, 0x0a, 0x01, 0x63, 0x12,
    0x01, 0x79, 0x22, 0x03, 0x41, 0x64, 0x64, 0x12, 0x03, 0x61, 0x64, 0x64,
    0x2a, 0x15, 0x08, 0x03, 0x10, 0x01, 0x22, 0x0c, 0x00, 0x00, 0x80, 0x3f,
    0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x40, 0x40, 0x42, 0x01, 0x63, 0x5a,
    0x0f, 0x0a, 0x01, 0x78, 0x12, 0x0a, 0x0a, 0x08, 0x08, 0x01, 0x12, 0x04,
    0x0a, 0x02, 0x08, 0x03, 0x62, 0x0f, 0x0a, 0x01, 0x79, 0x12, 0x0a, 0x0a,
    0x08, 0x08, 0x01, 0x12, 0x04, 0x0a, 0x02, 0x08, 0x03, 0x42, 0x04, 0x0a,
    0x00, 0x10, 0x11
};

} // namespace

/* The ONNX Runtime that cmake/OnnxRuntime.cmake pins, not one found on the
   system */
TEST(OnnxRuntime, IsThePinnedVersion) {
  EXPECT_EQ(std::string(Ort::GetVersionString()), SOAR_ONNXRUNTIME_VERSION);
}

/* The library's CPU kernels are registered, so a model runs */
TEST(OnnxRuntime, RunsAModelFromMemory) {
  Ort::Env env(ORT_LOGGING_LEVEL_WARNING, "soar-test");
  Ort::SessionOptions options;
  options.SetIntraOpNumThreads(1);
  Ort::Session session(env, ADD_MODEL, sizeof(ADD_MODEL), options);

  std::array<float, 3> x{10.0f, 20.0f, 30.0f};
  std::array<int64_t, 1> shape{3};
  Ort::MemoryInfo memory =
      Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
  Ort::Value input = Ort::Value::CreateTensor<float>(
      memory, x.data(), x.size(), shape.data(), shape.size());
  const char *inputs[] = {"x"};
  const char *outputs[] = {"y"};
  auto result =
      session.Run(Ort::RunOptions{nullptr}, inputs, &input, 1, outputs, 1);

  ASSERT_EQ(result.size(), 1u);
  const float *y = result[0].GetTensorData<float>();
  EXPECT_FLOAT_EQ(y[0], 11.0f);
  EXPECT_FLOAT_EQ(y[1], 22.0f);
  EXPECT_FLOAT_EQ(y[2], 33.0f);
}
