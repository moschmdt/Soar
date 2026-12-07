/*************************************************************************
 * PLEASE SEE THE FILE "license.txt" (INCLUDED WITH THIS SOFTWARE PACKAGE)
 * FOR LICENSE AND COPYRIGHT INFORMATION.
 *************************************************************************/

/*************************************************************************
 *
 *  file:  embedding_linker.h
 *
 * =======================================================================
 *  Language-independent linking of a question to the English terms of a
 *  datamap with a multilingual sentence-embedding model (BAAI/bge-m3).
 *
 *  UnigramTokenizer reads the tokenizer.json of a Hugging Face model with
 *  a SentencePiece Unigram vocabulary (XLM-RoBERTa) and gives the same
 *  token ids as the reference tokenizer, including the Unicode
 *  normalization of its precompiled character map.
 *  One deliberate difference: the text "<s>" in a question is ordinary
 *  text here, not the control token it is for the reference tokenizer.
 *
 *  SentenceEmbedder runs the ONNX export of the model with ONNX Runtime.
 *  It exists only if Soar is built with the CMake option ONNXRUNTIME;
 *  without it, open() reports an error.
 *
 *  A model directory holds model.onnx (with its model.onnx_data) and
 *  tokenizer.json, directly or in a subdirectory "onnx".
 * =======================================================================
 */

#ifndef EMBEDDING_LINKER_H
#define EMBEDDING_LINKER_H

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace soar {
namespace explain {

class UnigramTokenizer {
public:
  UnigramTokenizer();
  ~UnigramTokenizer();

  /* Reads a tokenizer.json; returns false and sets error on failure */
  bool load(const std::string &tokenizer_json_path, std::string &error);

  /* <s>, the pieces of the text, </s> */
  std::vector<int64_t> encode(const std::string &text) const;

  /* The text of a token id, for diagnostics */
  std::string piece(int64_t id) const;

private:
  struct Impl;
  std::unique_ptr<Impl> impl;
};

class SentenceEmbedder {
public:
  virtual ~SentenceEmbedder() {}

  /* True if this build can run the model (CMake option ONNXRUNTIME) */
  static bool compiled_in();

  /* The embedder of a model directory. The model is loaded on the first call
     and kept for the life of the process. A directory that holds
     embeddings.jsonl ({"text": ..., "vector": [...]} per line) gives those
     vectors instead of running a model, in any build, so that another
     embedding model can be compared on the same pipeline; a text without a
     vector is then an error that names every such text. Returns nullptr and
     sets error on failure. */
  static SentenceEmbedder *open(const std::string &model_dir,
                                std::string &error);

  /* Unit-length embeddings of the texts (CLS pooling, as BGE M3 defines
     them). The embedding of a text is computed once and kept. */
  virtual std::vector<std::vector<float>>
  embed(const std::vector<std::string> &texts, std::string &error) = 0;

  /* The model's token ids of a text, for tests */
  virtual std::vector<int64_t> tokenize(const std::string &text) const = 0;
};

/* Dot product of two vectors of the same size */
double dot(const std::vector<float> &a, const std::vector<float> &b);

} // namespace explain
} // namespace soar

#endif /* EMBEDDING_LINKER_H */
