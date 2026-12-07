/*************************************************************************
 * PLEASE SEE THE FILE "license.txt" (INCLUDED WITH THIS SOFTWARE PACKAGE)
 * FOR LICENSE AND COPYRIGHT INFORMATION.
 *************************************************************************/

/*************************************************************************
 *
 *  file:  embedding_linker.cpp
 *
 * =======================================================================
 *  See embedding_linker.h.
 * =======================================================================
 */

#include "embedding_linker.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>
#include <unordered_map>

#include <nlohmann/json.hpp>

#ifdef SOAR_ONNXRUNTIME
#include <onnxruntime_cxx_api.h>
#endif

namespace soar {
namespace explain {

namespace embedding_detail {

using json = nlohmann::json;

const char *const SPACE_MARK = "\xE2\x96\x81"; /* U+2581, the SentencePiece
                                                   word-boundary mark */

std::string base64_decode(const std::string &in) {
  static const std::string alphabet =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  uint32_t buffer = 0;
  int bits = 0;
  for (unsigned char c : in) {
    size_t v = alphabet.find(static_cast<char>(c));
    if (v == std::string::npos) {
      continue; /* padding and line breaks */
    }
    buffer = (buffer << 6) | static_cast<uint32_t>(v);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out.push_back(static_cast<char>((buffer >> bits) & 0xFF));
    }
  }
  return out;
}

/* Length in bytes of the UTF-8 sequence that starts with the byte, or 1 for
   a byte that cannot start one */
size_t utf8_length(unsigned char lead) {
  if (lead >= 0xF0 && lead < 0xF8) {
    return 4;
  }
  if (lead >= 0xE0) {
    return lead < 0xF0 ? 3 : 1;
  }
  if (lead >= 0xC2) {
    return 2;
  }
  return 1;
}

/* Byte offsets of the code points of a UTF-8 string, and its end */
std::vector<size_t> utf8_offsets(const std::string &s) {
  std::vector<size_t> offsets;
  size_t pos = 0;
  while (pos < s.size()) {
    offsets.push_back(pos);
    pos += std::min(utf8_length(static_cast<unsigned char>(s[pos])),
                    s.size() - pos);
  }
  offsets.push_back(s.size());
  return offsets;
}

/* The normalization rules of a SentencePiece model: a Darts-clone double
   array that maps the longest matching prefix of the input to a replacement
   string in a pool */
class CharsMap {
public:
  bool load(const std::string &blob) {
    if (blob.size() < 4) {
      return false;
    }
    uint32_t trie_bytes;
    std::memcpy(&trie_bytes, blob.data(), 4);
    if (trie_bytes % 4 != 0 || 4 + static_cast<size_t>(trie_bytes) > blob.size()) {
      return false;
    }
    units.resize(trie_bytes / 4);
    std::memcpy(units.data(), blob.data() + 4, trie_bytes);
    pool = blob.substr(4 + trie_bytes);
    return !units.empty();
  }

  /* The longest rule that matches a prefix of the input: its length in
     bytes and the replacement. Returns false if there is none. */
  bool longest(const char *key, size_t size, size_t &length,
               const char *&replacement) const {
    size_t pos = 0;
    uint32_t unit = units[pos];
    pos ^= offset(unit);
    bool found = false;
    for (size_t i = 0; i < size; i++) {
      unsigned char c = static_cast<unsigned char>(key[i]);
      if (c == 0) {
        break;
      }
      pos ^= c;
      if (pos >= units.size()) {
        break;
      }
      unit = units[pos];
      if (label(unit) != c) {
        break;
      }
      pos ^= offset(unit);
      if (pos >= units.size()) {
        break;
      }
      if (has_leaf(unit)) {
        uint32_t value = units[pos] & 0x7FFFFFFFu;
        if (value < pool.size()) {
          found = true;
          length = i + 1;
          replacement = pool.c_str() + value;
        }
      }
    }
    return found;
  }

private:
  static bool has_leaf(uint32_t u) { return ((u >> 8) & 1) == 1; }
  static uint32_t label(uint32_t u) { return u & ((1u << 31) | 0xFF); }
  static uint32_t offset(uint32_t u) {
    return (u >> 10) << ((u & (1u << 9)) >> 6);
  }

  std::vector<uint32_t> units;
  std::string pool;
};

} // namespace embedding_detail

using namespace embedding_detail;

/* ---------- UnigramTokenizer ---------- */

struct UnigramTokenizer::Impl {
  std::unordered_map<std::string, int32_t> ids;
  std::vector<std::string> pieces;
  std::vector<double> scores;
  size_t max_piece_chars = 1;
  int32_t unk_id = 3;
  double unk_score = 0.0;
  CharsMap charsmap;
  bool has_charsmap = false;

  static const int32_t FIRST_PLAIN_PIECE = 4; /* <s> <pad> </s> <unk> */

  /* Unicode normalization by the model's character map, then runs of spaces
     become one space */
  std::string normalize(const std::string &text) const {
    std::string mapped;
    mapped.reserve(text.size());
    size_t pos = 0;
    while (pos < text.size()) {
      size_t length = 0;
      const char *replacement = nullptr;
      if (has_charsmap &&
          charsmap.longest(text.data() + pos, text.size() - pos, length,
                           replacement)) {
        mapped += replacement;
        pos += length;
      } else {
        size_t n = std::min(utf8_length(static_cast<unsigned char>(text[pos])),
                            text.size() - pos);
        mapped.append(text, pos, n);
        pos += n;
      }
    }
    std::string out;
    for (char c : mapped) {
      if (c == ' ' && !out.empty() && out.back() == ' ') {
        continue;
      }
      out.push_back(c);
    }
    return out;
  }

  /* The most probable segmentation of one word that starts with the space
     mark */
  void encode_word(const std::string &word, std::vector<int64_t> &out) const {
    std::vector<size_t> off = utf8_offsets(word);
    size_t n = off.size() - 1;
    const double none = -std::numeric_limits<double>::infinity();
    std::vector<double> best(n + 1, none);
    std::vector<size_t> from(n + 1, 0);
    std::vector<int32_t> piece_id(n + 1, -1);
    best[0] = 0.0;
    for (size_t i = 0; i < n; i++) {
      if (best[i] == none) {
        continue;
      }
      bool single = false;
      size_t longest = std::min(max_piece_chars, n - i);
      for (size_t len = 1; len <= longest; len++) {
        auto it = ids.find(word.substr(off[i], off[i + len] - off[i]));
        if (it == ids.end() || it->second < FIRST_PLAIN_PIECE) {
          continue;
        }
        single = single || len == 1;
        double candidate = best[i] + scores[it->second];
        if (candidate > best[i + len]) {
          best[i + len] = candidate;
          from[i + len] = i;
          piece_id[i + len] = it->second;
        }
      }
      if (!single) {
        double candidate = best[i] + unk_score;
        if (candidate > best[i + 1]) {
          best[i + 1] = candidate;
          from[i + 1] = i;
          piece_id[i + 1] = unk_id;
        }
      }
    }
    std::vector<int64_t> reversed;
    for (size_t end = n; end > 0; end = from[end]) {
      reversed.push_back(piece_id[end]);
    }
    /* consecutive unknown characters make one unknown token */
    for (auto it = reversed.rbegin(); it != reversed.rend(); ++it) {
      if (*it == unk_id && !out.empty() && out.back() == unk_id) {
        continue;
      }
      out.push_back(*it);
    }
  }
};

UnigramTokenizer::UnigramTokenizer() : impl(new Impl) {}
UnigramTokenizer::~UnigramTokenizer() {}

bool UnigramTokenizer::load(const std::string &path, std::string &error) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    error = "Cannot read the tokenizer file '" + path + "'.";
    return false;
  }
  json t;
  try {
    t = json::parse(in);
  } catch (const std::exception &e) {
    error = "Cannot parse '" + path + "': " + e.what();
    return false;
  }
  try {
    const json &model = t.at("model");
    if (model.at("type").get<std::string>() != "Unigram") {
      error = "The tokenizer in '" + path + "' is not a Unigram tokenizer.";
      return false;
    }
    Impl &m = *impl;
    m.unk_id = model.value("unk_id", 3);
    double lowest = 0.0;
    for (const auto &entry : model.at("vocab")) {
      std::string piece = entry.at(0).get<std::string>();
      double score = entry.at(1).get<double>();
      m.ids.emplace(piece, static_cast<int32_t>(m.pieces.size()));
      m.pieces.push_back(piece);
      m.scores.push_back(score);
      lowest = std::min(lowest, score);
      m.max_piece_chars =
          std::max(m.max_piece_chars, utf8_offsets(piece).size() - 1);
    }
    m.unk_score = lowest - 10.0; /* SentencePiece's unknown-token penalty */
    if (t.contains("normalizer") && t["normalizer"].is_object()) {
      for (const auto &n : t["normalizer"].value("normalizers", json::array())) {
        if (n.value("type", "") == "Precompiled") {
          m.has_charsmap = m.charsmap.load(
              base64_decode(n.at("precompiled_charsmap").get<std::string>()));
        }
      }
    }
  } catch (const std::exception &e) {
    error = "Unexpected format of '" + path + "': " + e.what();
    return false;
  }
  return true;
}

std::vector<int64_t> UnigramTokenizer::encode(const std::string &text) const {
  const Impl &m = *impl;
  std::string normalized = m.normalize(text);
  std::vector<int64_t> ids{0}; /* <s> */
  if (!normalized.empty()) {
    /* spaces become the mark, which every word starts with */
    std::string marked;
    for (char c : normalized) {
      marked += c == ' ' ? std::string(SPACE_MARK) : std::string(1, c);
    }
    if (marked.compare(0, 3, SPACE_MARK) != 0) {
      marked = SPACE_MARK + marked;
    }
    size_t start = 0;
    while (start < marked.size()) {
      size_t next = marked.find(SPACE_MARK, start + 3);
      if (next == std::string::npos) {
        next = marked.size();
      }
      m.encode_word(marked.substr(start, next - start), ids);
      start = next;
    }
  }
  ids.push_back(2); /* </s> */
  return ids;
}

std::string UnigramTokenizer::piece(int64_t id) const {
  return id >= 0 && static_cast<size_t>(id) < impl->pieces.size()
             ? impl->pieces[id]
             : "";
}

double dot(const std::vector<float> &a, const std::vector<float> &b) {
  double sum = 0.0;
  size_t n = std::min(a.size(), b.size());
  for (size_t i = 0; i < n; i++) {
    sum += static_cast<double>(a[i]) * b[i];
  }
  return sum;
}

/* ---------- SentenceEmbedder ---------- */

namespace {

/* model.onnx and tokenizer.json in the directory or its subdirectory onnx */
[[maybe_unused]] bool find_model_files(const std::string &dir, std::string &model,
                      std::string &tokenizer, std::string &error) {
  for (const std::string &base : {dir, dir + "/onnx"}) {
    if (std::ifstream(base + "/model.onnx") &&
        std::ifstream(base + "/tokenizer.json")) {
      model = base + "/model.onnx";
      tokenizer = base + "/tokenizer.json";
      return true;
    }
  }
  error = "The model directory '" + dir +
          "' holds no model.onnx and tokenizer.json (nor an 'onnx' "
          "subdirectory with them).";
  return false;
}

const char *const PRECOMPUTED_FILE = "embeddings.jsonl";

/* Embeddings computed outside the kernel by any model, one JSON object per
   line: {"text": ..., "vector": [...]}. A model directory that holds this
   file instead of an ONNX model runs explain question unchanged with that
   model's vectors, so that models can be compared on the same pipeline. A
   text without a vector is an error that names every such text, so that the
   caller can compute them; nothing is scored with a vector it lacks. */
class PrecomputedEmbedder : public SentenceEmbedder {
public:
  bool init(const std::string &path, std::string &error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
      error = "Cannot read '" + path + "'.";
      return false;
    }
    std::string line;
    size_t number = 0, size = 0;
    while (std::getline(in, line)) {
      number++;
      if (line.find_first_not_of(" \t\r") == std::string::npos) {
        continue;
      }
      nlohmann::json j = nlohmann::json::parse(line, nullptr, false);
      std::vector<float> v;
      bool valid = j.is_object() && j.contains("text") &&
                   j["text"].is_string() && j.contains("vector") &&
                   j["vector"].is_array() && !j["vector"].empty();
      for (size_t i = 0; valid && i < j["vector"].size(); i++) {
        valid = j["vector"][i].is_number();
        if (valid) {
          v.push_back(j["vector"][i].get<float>());
        }
      }
      double norm = valid ? std::sqrt(dot(v, v)) : 0.0;
      if (!valid || norm == 0.0 || (size && v.size() != size)) {
        error = path + ":" + std::to_string(number) +
                ": not {\"text\": ..., \"vector\": [...]} with a nonzero "
                "vector of the same size as the others.";
        return false;
      }
      size = v.size();
      for (auto &x : v) {
        x = static_cast<float>(x / norm);
      }
      vectors[j["text"].get<std::string>()] = std::move(v);
    }
    file = path;
    return true;
  }

  std::vector<std::vector<float>> embed(const std::vector<std::string> &texts,
                                        std::string &error) override {
    std::vector<std::vector<float>> out;
    nlohmann::json missing = nlohmann::json::array();
    std::set<std::string> seen;
    for (const auto &t : texts) {
      auto it = vectors.find(t);
      if (it != vectors.end()) {
        out.push_back(it->second);
      } else if (seen.insert(t).second) {
        missing.push_back(t);
      }
    }
    if (!missing.empty()) {
      error = std::to_string(missing.size()) + " texts have no vector in " +
              file + ": " +
              missing.dump(-1, ' ', false,
                           nlohmann::json::error_handler_t::replace);
      return {};
    }
    return out;
  }

  std::vector<int64_t> tokenize(const std::string &) const override {
    return {};
  }

private:
  std::string file;
  std::unordered_map<std::string, std::vector<float>> vectors;
};

} // namespace

#ifdef SOAR_ONNXRUNTIME

namespace {

class OnnxEmbedder : public SentenceEmbedder {
public:
  bool init(const std::string &dir, std::string &error) {
    std::string model_path, tokenizer_path;
    if (!find_model_files(dir, model_path, tokenizer_path, error) ||
        !tokenizer.load(tokenizer_path, error)) {
      return false;
    }
    try {
      env.reset(new Ort::Env(ORT_LOGGING_LEVEL_WARNING, "soar-embedding"));
      Ort::SessionOptions options;
      unsigned threads = std::thread::hardware_concurrency() / 2;
      if (const char *e = std::getenv("SOAR_EMBEDDING_THREADS")) {
        threads = static_cast<unsigned>(std::max(1, std::atoi(e)));
      }
      options.SetIntraOpNumThreads(static_cast<int>(
          std::min(8u, std::max(1u, threads))));
#ifdef _WIN32
      std::wstring path(model_path.begin(), model_path.end());
#else
      const std::string &path = model_path;
#endif
      session.reset(new Ort::Session(*env, path.c_str(), options));
    } catch (const std::exception &e) {
      error = "Cannot load the model '" + model_path + "': " + e.what();
      return false;
    }
    return true;
  }

  std::vector<std::vector<float>>
  embed(const std::vector<std::string> &texts, std::string &error) override {
    std::lock_guard<std::mutex> lock(mutex);
    std::vector<std::string> missing;
    for (const auto &t : texts) {
      if (!cache.count(t) &&
          std::find(missing.begin(), missing.end(), t) == missing.end()) {
        missing.push_back(t);
      }
    }
    try {
      run(missing);
    } catch (const std::exception &e) {
      error = std::string("The embedding model failed: ") + e.what();
      return {};
    }
    std::vector<std::vector<float>> out;
    for (const auto &t : texts) {
      out.push_back(cache[t]);
    }
    return out;
  }

  std::vector<int64_t> tokenize(const std::string &text) const override {
    return tokenizer.encode(text);
  }

private:
  void run(std::vector<std::string> &texts) {
    std::vector<std::vector<int64_t>> tokens;
    for (const auto &t : texts) {
      tokens.push_back(tokenizer.encode(t));
    }
    /* similar lengths in a batch keep the padding small */
    std::vector<size_t> order(texts.size());
    for (size_t i = 0; i < order.size(); i++) {
      order[i] = i;
    }
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
      return tokens[a].size() < tokens[b].size();
    });
    const size_t batch_size = 16;
    Ort::MemoryInfo memory =
        Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
    for (size_t b = 0; b < order.size(); b += batch_size) {
      size_t count = std::min(batch_size, order.size() - b);
      size_t width = tokens[order[b + count - 1]].size();
      std::vector<int64_t> input_ids(count * width, 1); /* <pad> */
      std::vector<int64_t> mask(count * width, 0);
      for (size_t r = 0; r < count; r++) {
        const auto &tk = tokens[order[b + r]];
        std::copy(tk.begin(), tk.end(), input_ids.begin() + r * width);
        std::fill(mask.begin() + r * width, mask.begin() + r * width + tk.size(),
                  1);
      }
      std::array<int64_t, 2> shape{static_cast<int64_t>(count),
                                   static_cast<int64_t>(width)};
      Ort::Value inputs[2] = {
          Ort::Value::CreateTensor<int64_t>(memory, input_ids.data(),
                                            input_ids.size(), shape.data(), 2),
          Ort::Value::CreateTensor<int64_t>(memory, mask.data(), mask.size(),
                                            shape.data(), 2)};
      const char *input_names[] = {"input_ids", "attention_mask"};
      const char *output_names[] = {"sentence_embedding"};
      auto result = session->Run(Ort::RunOptions{nullptr}, input_names, inputs,
                                 2, output_names, 1);
      auto dims = result[0].GetTensorTypeAndShapeInfo().GetShape();
      size_t size = static_cast<size_t>(dims.at(1));
      const float *data = result[0].GetTensorData<float>();
      for (size_t r = 0; r < count; r++) {
        std::vector<float> v(data + r * size, data + (r + 1) * size);
        double norm = std::sqrt(dot(v, v));
        for (auto &x : v) {
          x = static_cast<float>(x / (norm > 0 ? norm : 1.0));
        }
        cache[texts[order[b + r]]] = std::move(v);
      }
    }
  }

  UnigramTokenizer tokenizer;
  std::unique_ptr<Ort::Env> env;
  std::unique_ptr<Ort::Session> session;
  std::unordered_map<std::string, std::vector<float>> cache;
  std::mutex mutex;
};

} // namespace

bool SentenceEmbedder::compiled_in() { return true; }

#else /* no ONNX Runtime */

bool SentenceEmbedder::compiled_in() { return false; }

#endif

SentenceEmbedder *SentenceEmbedder::open(const std::string &dir,
                                         std::string &error) {
  static std::mutex registry_mutex;
  static std::map<std::string, std::unique_ptr<SentenceEmbedder>> registry;
  std::lock_guard<std::mutex> lock(registry_mutex);
  auto it = registry.find(dir);
  if (it != registry.end()) {
    return it->second.get();
  }
  std::unique_ptr<SentenceEmbedder> embedder;
  std::string precomputed = dir + "/" + PRECOMPUTED_FILE;
  if (std::ifstream(precomputed)) {
    std::unique_ptr<PrecomputedEmbedder> e(new PrecomputedEmbedder);
    if (!e->init(precomputed, error)) {
      return nullptr;
    }
    embedder = std::move(e);
  } else {
#ifdef SOAR_ONNXRUNTIME
    std::unique_ptr<OnnxEmbedder> e(new OnnxEmbedder);
    if (!e->init(dir, error)) {
      return nullptr;
    }
    embedder = std::move(e);
#else
    error = "This build of Soar has no ONNX Runtime. Configure it with "
            "-DONNXRUNTIME=ON and build again, or give a model directory "
            "with precomputed vectors (" +
            std::string(PRECOMPUTED_FILE) + ").";
    return nullptr;
#endif
  }
  return registry.emplace(dir, std::move(embedder)).first->second.get();
}

} // namespace explain
} // namespace soar
