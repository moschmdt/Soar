#include <gtest/gtest.h>

#include "embedding_linker.h"
#include "explain_question.h"
#include "sml_Client.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>

namespace {

using soar::explain::cosine;
using soar::explain::detect_language;
using soar::explain::extract_concepts;
using soar::explain::ngrams;
using soar::explain::tokens;
using soar::explain::word_forms;

/* A two-jug state and its operators, as VisualSoar stores them */
const char *const DATAMAP = R"({
  "datamap": {
    "rootId": "root",
    "vertices": [
      {"id": "root", "type": "SOAR_ID", "outEdges": [
        {"name": "jug", "toId": "jug"},
        {"name": "operator", "toId": "op"},
        {"name": "superstate", "toId": "nil"}]},
      {"id": "jug", "type": "SOAR_ID", "outEdges": [
        {"name": "contents", "toId": "int"},
        {"name": "volume", "toId": "int", "comment": "capacity in liters"}]},
      {"id": "op", "type": "SOAR_ID", "outEdges": [
        {"name": "name", "toId": "opnames"},
        {"name": "fill-jug", "toId": "jug"}]},
      {"id": "opnames", "type": "ENUMERATION", "choices": ["fill", "pour"]},
      {"id": "nil", "type": "ENUMERATION", "choices": ["nil"]},
      {"id": "int", "type": "INTEGER"}]},
  "version": "6"})";

const char *const RULES[] = {
    "sp {init (state <s> ^superstate nil) --> (<s> ^jug <a> ^jug <b>) "
    "(<a> ^volume 3 ^contents 3) (<b> ^volume 5 ^contents 0)}",
    "sp {propose*fill (state <s> ^jug <j>) (<j> ^volume 5) --> "
    "(<s> ^operator <o> +) (<o> ^name fill ^fill-jug <j>)}",
    /* a second candidate: the first decision is a recorded tie */
    "sp {propose*pour (state <s> ^superstate nil ^jug <j>) (<j> ^volume 3) "
    "--> (<s> ^operator <o> +) (<o> ^name pour ^fill-jug <j>)}"};

class ExplainQuestionTest : public ::testing::Test {
protected:
  void SetUp() override {
    kernel = sml::Kernel::CreateKernelInCurrentThread(true,
                                                      sml::Kernel::kUseAnyPort);
    ASSERT_NE(kernel, nullptr);
    agent = kernel->CreateAgent("explain-question-test");
    ASSERT_NE(agent, nullptr);
    agent->ExecuteCommandLine("explain track-operator --all");
    for (const char *rule : RULES) {
      agent->ExecuteCommandLine(rule);
      ASSERT_FALSE(agent->HadError()) << agent->GetLastErrorDescription();
    }
    agent->ExecuteCommandLine("run 1");
  }

  void TearDown() override {
    kernel->Shutdown();
    delete kernel;
  }

  nlohmann::json Ask(const std::string &question) {
    std::string out = agent->ExecuteCommandLine(
        ("explain question --json " + question).c_str());
    EXPECT_TRUE(agent->GetLastCommandLineResult()) << out;
    return nlohmann::json::parse(out);
  }

  /* The first result element of this type and via with these field values */
  static const nlohmann::json *
  Find(const nlohmann::json &result, const std::string &type,
       const std::string &via,
       const std::vector<std::pair<std::string, nlohmann::json>> &fields = {}) {
    for (const auto &r : result["results"]) {
      bool ok = r["type"] == type && (via.empty() || r["via"] == via);
      for (const auto &f : fields) {
        ok = ok && r.value(f.first, nlohmann::json()) == f.second;
      }
      if (ok) {
        return &r;
      }
    }
    return nullptr;
  }

  static bool HasWme(const nlohmann::json &result, const std::string &attr,
                     const std::string &value) {
    for (const auto &r : result["results"]) {
      if (r["attr"] == attr && r["value"] == value) {
        return true;
      }
    }
    return false;
  }

  sml::Kernel *kernel = nullptr;
  sml::Agent *agent = nullptr;
};

TEST(ExplainQuestionText, TokensExpandContractions) {
  EXPECT_EQ(tokens("Why haven't you started? You're done."),
            (std::vector<std::string>{"why", "have", "not", "you", "started",
                                      "you", "are", "done"}));
  EXPECT_EQ(tokens("Wie viel Wasser ist in den Krügen?").back(), "krügen");
}

TEST(ExplainQuestionText, DetectsLanguage) {
  EXPECT_EQ(detect_language("How much water is in the jugs?"), "en");
  EXPECT_EQ(detect_language("Wie viel Wasser ist in den Krügen?"), "de");
}

TEST(ExplainQuestionText, ConceptsDropQuestionAndFillerWords) {
  EXPECT_EQ(extract_concepts("How much water is in the jugs?", "en"),
            (std::vector<std::string>{"water", "jugs"}));
  EXPECT_EQ(extract_concepts("Wie viel Wasser ist in den Krügen?", "de"),
            (std::vector<std::string>{"wasser", "krügen"}));
}

TEST(ExplainQuestionText, WordFormsAndSimilarity) {
  EXPECT_EQ(word_forms("jugs", "en"),
            (std::vector<std::string>{"jugs", "jug"}));
  EXPECT_DOUBLE_EQ(cosine(ngrams("jug"), ngrams("jug")), 1.0);
  EXPECT_LT(cosine(ngrams("water"), ngrams("volume")), 0.2);
  /* trigrams count code points: "üge" is one trigram, not three bytes */
  EXPECT_EQ(ngrams("krüge").size(), 5u);
}

TEST(ExplainQuestionText, DatamapPathsAndTerms) {
  soar::explain::Datamap dm;
  std::string error;
  ASSERT_TRUE(dm.parse(DATAMAP, 4, error)) << error;
  std::vector<soar::explain::Path> paths;
  for (const auto &item : dm.items) {
    paths.push_back(item.path);
  }
  EXPECT_NE(std::find(paths.begin(), paths.end(),
                      soar::explain::Path{"jug", "contents"}),
            paths.end());
  EXPECT_NE(std::find(paths.begin(), paths.end(),
                      soar::explain::Path{"operator", "fill-jug", "volume"}),
            paths.end());
  bool part = false, comment = false;
  for (const auto &t : dm.terms) {
    part |= t.text == "jug" && t.kind == "attribute";
    comment |= t.text == "liters" && t.kind == "comment";
  }
  EXPECT_TRUE(part) << "fill-jug yields the part term jug";
  EXPECT_TRUE(comment);
}

TEST_F(ExplainQuestionTest, RetrievesTheJugContents) {
  ASSERT_TRUE(agent->SetDatamap(DATAMAP));
  nlohmann::json r = Ask("How much water is in the jugs?");
  EXPECT_EQ(r["concepts"], (nlohmann::json{"water", "jugs"}));
  ASSERT_FALSE(r["mappings"].empty());
  EXPECT_EQ(r["mappings"][0]["datamap_term"], "jug");
  EXPECT_DOUBLE_EQ(r["mappings"][0]["score"].get<double>(), 1.0);
  EXPECT_TRUE(HasWme(r, "contents", "3"));
  EXPECT_TRUE(HasWme(r, "contents", "0"));
  for (const auto &w : r["results"]) {
    if (w["via"] == "path") {
      EXPECT_EQ(w["type"], "wme");
      EXPECT_GT(w["timetag"].get<uint64_t>(), 0u);
      EXPECT_EQ(w["p"], 1.0);
    }
  }
}

TEST_F(ExplainQuestionTest, ValueMatchFiltersOnTheEnumerationValue) {
  ASSERT_TRUE(agent->SetDatamap(DATAMAP));
  nlohmann::json r = Ask("Which jug do you fill?");
  EXPECT_TRUE(HasWme(r, "name", "fill"));
  EXPECT_TRUE(HasWme(r, "volume", "5")) << "the jug the operator fills";
}

TEST_F(ExplainQuestionTest, NoMatchGivesOnlyTheContext) {
  ASSERT_TRUE(agent->SetDatamap(DATAMAP));
  nlohmann::json r = Ask("Is the cat around?");
  EXPECT_TRUE(r["mappings"].empty());
  for (const auto &e : r["results"]) {
    EXPECT_EQ(e["via"], "context") << e.dump();
    EXPECT_TRUE(e["p"].is_null());
  }
}

TEST_F(ExplainQuestionTest, ContextHasStackDecisionsRulesAndStats) {
  ASSERT_TRUE(agent->SetDatamap(DATAMAP));
  nlohmann::json r = Ask("Is the cat around?");
  EXPECT_TRUE(r["decision_log"].get<bool>());
  EXPECT_NE(Find(r, "wme", "context", {{"attr", "impasse"}, {"value", "tie"}}),
            nullptr)
      << "the tie substate";
  EXPECT_NE(Find(r, "decision", "context", {{"impasse", "tie"}}), nullptr);
  EXPECT_NE(Find(r, "candidate", "context", {{"op_name", "pour"}}), nullptr);
  EXPECT_NE(Find(r, "preference", "context", {{"pref", "acceptable"}}),
            nullptr);
  EXPECT_NE(Find(r, "rule", "context", {{"name", "propose*fill"}}), nullptr)
      << "proposal rules say what the agent can do";
  EXPECT_NE(Find(r, "stat", "context", {{"name", "decision-cycles"}}), nullptr);
  const nlohmann::json *count =
      Find(r, "aggregate", "context", {{"agg", "count"}});
  ASSERT_NE(count, nullptr);
  EXPECT_EQ((*count)["value"], 1) << "one recorded decision";
}

TEST_F(ExplainQuestionTest, OperatorNamedInTheQuestion) {
  ASSERT_TRUE(agent->SetDatamap(DATAMAP));
  nlohmann::json r = Ask("Why do you fill a jug?");
  EXPECT_NE(Find(r, "decision", "operator"), nullptr)
      << "the decision in which fill took part";
  EXPECT_NE(Find(r, "candidate", "operator", {{"op_name", "fill"}}), nullptr);
  EXPECT_NE(Find(r, "condition", "operator", {{"attr", "volume"}}), nullptr)
      << "the matched conditions of the fill candidate";
  EXPECT_NE(Find(r, "preference", "operator", {{"pref", "acceptable"}}),
            nullptr);
  EXPECT_NE(Find(r, "rule", "operator", {{"name", "propose*fill"}}), nullptr);
  const nlohmann::json *fc =
      Find(r, "firing-count", "operator", {{"rule", "propose*fill"}});
  ASSERT_NE(fc, nullptr);
  EXPECT_EQ((*fc)["count"], 1);
  EXPECT_NE(Find(r, "aggregate", "operator", {{"agg", "count"}}), nullptr);
}

TEST_F(ExplainQuestionTest, ProvenanceOfStateWmes) {
  ASSERT_TRUE(agent->SetDatamap(DATAMAP));
  nlohmann::json r = Ask("How much water is in the jugs?");
  const nlohmann::json *pref =
      Find(r, "preference", "provenance", {{"attr", "jug"}});
  ASSERT_NE(pref, nullptr);
  EXPECT_EQ((*pref)["rule"], "init");
  EXPECT_NE(Find(r, "rule", "provenance", {{"name", "init"}}), nullptr);
}

TEST_F(ExplainQuestionTest, WmOnlyKeepsThePathWmes) {
  ASSERT_TRUE(agent->SetDatamap(DATAMAP));
  nlohmann::json r = Ask("--wm-only How much water is in the jugs?");
  ASSERT_FALSE(r["results"].empty());
  for (const auto &e : r["results"]) {
    EXPECT_EQ(e["via"], "path");
  }
  EXPECT_TRUE(r["rule_mappings"].empty());
}

TEST_F(ExplainQuestionTest, NeedsADatamap) {
  agent->ExecuteCommandLine("explain question --json How much water?");
  EXPECT_FALSE(agent->GetLastCommandLineResult());
}

TEST_F(ExplainQuestionTest, LoadsTheDatamapFromAFile) {
  std::string path = ::testing::TempDir() + "explain_question_datamap.vsa.json";
  std::ofstream(path) << DATAMAP;
  std::string out = agent->ExecuteCommandLine(
      ("explain question --datamap " + path + " What is in the jugs?").c_str());
  EXPECT_TRUE(agent->GetLastCommandLineResult()) << out;
  EXPECT_NE(out.find("Mappings:"), std::string::npos) << out;
  EXPECT_FALSE(agent->GetDatamap().empty()) << "the file is stored for later";
  std::remove(path.c_str());
}

TEST_F(ExplainQuestionTest, QuestionOptionsOnlyWithQuestion) {
  agent->ExecuteCommandLine("explain --threshold 0.5 operator fill");
  EXPECT_FALSE(agent->GetLastCommandLineResult());
}

TEST_F(ExplainQuestionTest, ScopeAllFollowsEveryState) {
  ASSERT_TRUE(agent->SetDatamap(DATAMAP));
  nlohmann::json top = Ask("--scope top Which jug?");
  nlohmann::json all = Ask("--scope all Which jug?");
  EXPECT_GE(all["results"].size(), top["results"].size());
}

TEST_F(ExplainQuestionTest, RejectsAnUnknownLinker) {
  ASSERT_TRUE(agent->SetDatamap(DATAMAP));
  agent->ExecuteCommandLine("explain question --linker magic Which jug?");
  EXPECT_FALSE(agent->GetLastCommandLineResult());
}

TEST_F(ExplainQuestionTest, EmbeddingLinkerNeedsAModel) {
  ASSERT_TRUE(agent->SetDatamap(DATAMAP));
  std::string out = agent->ExecuteCommandLine(
      "explain question --linker embedding --model /nonexistent/model "
      "Which jug?");
  EXPECT_FALSE(agent->GetLastCommandLineResult());
  EXPECT_FALSE(out.empty());
}

/* Needs the bge-m3 model directory in SOAR_EMBEDDING_MODEL and a build with
   ONNX Runtime */
TEST_F(ExplainQuestionTest, EmbeddingLinkerLinksAGermanQuestion) {
  const char *model = std::getenv("SOAR_EMBEDDING_MODEL");
  if (!model || !soar::explain::SentenceEmbedder::compiled_in()) {
    GTEST_SKIP() << "Needs SOAR_EMBEDDING_MODEL and a build with ONNXRUNTIME.";
  }
  ASSERT_TRUE(agent->SetDatamap(DATAMAP));
  nlohmann::json r =
      Ask(std::string("--linker embedding --model {") + model +
          "} --top-k 4 Wie viel Wasser ist in den Krügen?");
  EXPECT_EQ(r["linker"], "embedding");
  EXPECT_EQ(r["mappings"].size(), 4u);
  for (const auto &m : r["mappings"]) {
    EXPECT_LE(m["score"].get<double>(), 1.0);
    EXPECT_GT(m["score"].get<double>(), 0.0);
  }
  /* the German words are not dropped as stopwords */
  EXPECT_EQ(r["concepts"][0], "Wie");
  EXPECT_FALSE(r["results"].empty());
}

} // namespace
