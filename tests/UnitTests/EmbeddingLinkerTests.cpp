#include <gtest/gtest.h>

#include "embedding_linker.h"

#include <nlohmann/json.hpp>

#include <cstdlib>
#include <fstream>
#include <string>

namespace {

using soar::explain::SentenceEmbedder;
using soar::explain::UnigramTokenizer;

/* The model directory with tokenizer.json, model.onnx and model.onnx_data
   (the onnx directory of https://huggingface.co/BAAI/bge-m3). The tests that
   need it are skipped without it. */
std::string model_dir() {
  const char *dir = std::getenv("SOAR_EMBEDDING_MODEL");
  return dir ? dir : "";
}

std::string tokenizer_file() {
  std::string dir = model_dir();
  for (const std::string &base : {dir, dir + "/onnx"}) {
    if (std::ifstream(base + "/tokenizer.json")) {
      return base + "/tokenizer.json";
    }
  }
  return "";
}

nlohmann::json read_json(const std::string &path) {
  std::ifstream in(path);
  return nlohmann::json::parse(in);
}

} // namespace

TEST(UnigramTokenizer, ReportsAMissingFile) {
  UnigramTokenizer tokenizer;
  std::string error;
  EXPECT_FALSE(tokenizer.load("/nonexistent/tokenizer.json", error));
  EXPECT_NE(error.find("Cannot read"), std::string::npos);
}

/* The ids of the reference tokenizer (Hugging Face tokenizers, same
   tokenizer.json) for questions in both languages, datamap documents, rule
   names and edge cases: whitespace, Unicode normalization, unknown
   characters. Set SOAR_TOKENIZER_CASES to use a larger set. */
TEST(UnigramTokenizer, GivesTheIdsOfTheReferenceTokenizer) {
  std::string file = tokenizer_file();
  if (file.empty()) {
    GTEST_SKIP() << "Set SOAR_EMBEDDING_MODEL to the bge-m3 model directory.";
  }
  UnigramTokenizer tokenizer;
  std::string error;
  ASSERT_TRUE(tokenizer.load(file, error)) << error;

  const char *custom = std::getenv("SOAR_TOKENIZER_CASES");
  nlohmann::json cases = read_json(
      custom ? custom : std::string(SOAR_TEST_DATA_DIR) + "/bge_m3_tokenizer_cases.json");
  int wrong = 0;
  for (const auto &c : cases["cases"]) {
    std::string text = c["text"].get<std::string>();
    std::vector<int64_t> expected = c["ids"].get<std::vector<int64_t>>();
    std::vector<int64_t> actual = tokenizer.encode(text);
    if (actual != expected && ++wrong <= 8) {
      ADD_FAILURE() << "text: " << c["text"].dump() << "\n  expected "
                    << nlohmann::json(expected).dump() << "\n  actual   "
                    << nlohmann::json(actual).dump();
    }
  }
  EXPECT_EQ(wrong, 0) << wrong << " of " << cases["cases"].size()
                      << " texts differ";
}

TEST(SentenceEmbedder, NeedsAModelDirectory) {
  std::string error;
  EXPECT_EQ(SentenceEmbedder::open("/nonexistent/model", error), nullptr);
  EXPECT_FALSE(error.empty());
}

/* Pairwise cosines of five texts, computed with the reference setup (Python
   onnxruntime on the same model.onnx) */
TEST(SentenceEmbedder, GivesTheCosinesOfTheReferenceSetup) {
  if (model_dir().empty() || !SentenceEmbedder::compiled_in()) {
    GTEST_SKIP() << "Needs SOAR_EMBEDDING_MODEL and a build with ONNXRUNTIME.";
  }
  std::string error;
  SentenceEmbedder *embedder = SentenceEmbedder::open(model_dir(), error);
  ASSERT_NE(embedder, nullptr) << error;
  nlohmann::json ref =
      read_json(std::string(SOAR_TEST_DATA_DIR) + "/bge_m3_cosines.json");
  auto texts = ref["texts"].get<std::vector<std::string>>();
  auto vectors = embedder->embed(texts, error);
  ASSERT_EQ(vectors.size(), texts.size()) << error;
  for (size_t i = 0; i < texts.size(); i++) {
    EXPECT_EQ(vectors[i].size(), 1024u);
    EXPECT_NEAR(soar::explain::dot(vectors[i], vectors[i]), 1.0, 1e-5);
    for (size_t j = 0; j < texts.size(); j++) {
      EXPECT_NEAR(soar::explain::dot(vectors[i], vectors[j]),
                  ref["cosine"][i][j].get<double>(), 1e-4)
          << texts[i] << " / " << texts[j];
    }
  }
}
