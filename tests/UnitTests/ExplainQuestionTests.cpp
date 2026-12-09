#include <gtest/gtest.h>

#include "datamap_text.h"
#include "embedding_linker.h"
#include "explain_question.h"
#include "sml_Client.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <vector>

namespace {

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
    if (kernel) {
      kernel->Shutdown();
      delete kernel;
    }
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
      bool ok = r.value("type", "") == type &&
                (via.empty() || r.value("via", "") == via);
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
    /* value(): only WMEs have attr and value, and operator[] on a missing
       key of a const json is undefined */
    for (const auto &r : result["results"]) {
      if (r.value("attr", "") == attr && r.value("value", "") == value) {
        return true;
      }
    }
    return false;
  }

  sml::Kernel *kernel = nullptr;
  sml::Agent *agent = nullptr;
};

/* Asks questions, so it needs the bge-m3 model directory in
   SOAR_EMBEDDING_MODEL and a build with ONNX Runtime; skipped without them */
class ExplainQuestionLinkedTest : public ExplainQuestionTest {
protected:
  void SetUp() override {
    if (!std::getenv("SOAR_EMBEDDING_MODEL") ||
        !soar::explain::SentenceEmbedder::compiled_in()) {
      GTEST_SKIP()
          << "Needs SOAR_EMBEDDING_MODEL and a build with ONNXRUNTIME.";
    }
    ExplainQuestionTest::SetUp();
  }
};

TEST(ExplainQuestionDatamap, PathsValuesAndComments) {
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
  bool values = false, comment = false;
  for (const auto &item : dm.items) {
    values |= item.path == soar::explain::Path{"operator", "name"} &&
              item.choices == std::vector<std::string>{"fill", "pour"};
    comment |= item.path == soar::explain::Path{"jug", "volume"} &&
               item.comments == std::vector<std::string>{"capacity in liters"};
  }
  EXPECT_TRUE(values) << "the enumeration values of the operator's name";
  EXPECT_TRUE(comment);
}

TEST_F(ExplainQuestionLinkedTest, RetrievesTheJugContents) {
  ASSERT_TRUE(agent->SetDatamap(DATAMAP));
  nlohmann::json r = Ask("How much water is in the jugs?");
  EXPECT_EQ(r["question"], "How much water is in the jugs?");
  ASSERT_FALSE(r["mappings"].empty());
  EXPECT_LE(r["mappings"].size(),
            static_cast<size_t>(soar::explain::DEFAULT_TOP_K));
  EXPECT_EQ(r["mappings"][0]["targets"][0][0],
            (nlohmann::json{"jug", "contents"}))
      << r["mappings"].dump();
  EXPECT_TRUE(HasWme(r, "contents", "3"));
  EXPECT_TRUE(HasWme(r, "contents", "0"));
  std::set<double> scores;
  for (const auto &m : r["mappings"]) {
    scores.insert(m["score"].get<double>());
  }
  for (const auto &w : r["results"]) {
    if (w["via"] == "path") {
      EXPECT_EQ(w["type"], "wme");
      EXPECT_GT(w["timetag"].get<uint64_t>(), 0u);
      EXPECT_TRUE(scores.count(w["p"].get<double>()))
          << "the score of its link";
    }
  }
}

TEST_F(ExplainQuestionLinkedTest, ValueMatchFiltersOnTheEnumerationValue) {
  ASSERT_TRUE(agent->SetDatamap(DATAMAP));
  nlohmann::json r = Ask("Which jug do you fill?");
  EXPECT_TRUE(HasWme(r, "name", "fill"));
  EXPECT_TRUE(HasWme(r, "volume", "5")) << "the jug the operator fills";
}

/* An agent whose jug fills up over several decisions, with EpMem on */
class ExplainQuestionMemoryTest : public ExplainQuestionLinkedTest {
protected:
  void SetUp() override {
    ExplainQuestionLinkedTest::SetUp();
    if (IsSkipped()) {
      return;
    }
    kernel->DestroyAgent(agent);
    agent = kernel->CreateAgent("explain-question-memory-test");
    for (const char *rule :
         {"sp {propose*init (state <s> ^superstate nil -^jug) --> "
          "(<s> ^operator <o> + =) (<o> ^name init)}",
          "sp {apply*init (state <s> ^operator.name init) --> (<s> ^jug <j>) "
          "(<j> ^contents 0 ^volume 5)}",
          "sp {propose*fill (state <s> ^jug <j>) (<j> ^contents { <c> < 3 }) --> "
          "(<s> ^operator <o> + =) (<o> ^name fill)}",
          "sp {apply*fill (state <s> ^operator.name fill ^jug <j>) "
          "(<j> ^contents <c>) --> (<j> ^contents <c> - (+ <c> 1))}"}) {
      agent->ExecuteCommandLine(rule);
      ASSERT_FALSE(agent->HadError()) << agent->GetLastErrorDescription();
    }
    ASSERT_TRUE(agent->SetDatamap(DATAMAP));
  }

  std::string Output(const char *command) {
    return agent->ExecuteCommandLine(command);
  }

  /* The statistics without SQLite's memory counters, which any read moves */
  std::string Stats(const char *command) {
    std::istringstream lines(Output(command));
    std::string line, kept;
    while (std::getline(lines, line)) {
      if (line.rfind("Memory", 0) != 0) {
        kept += line + "\n";
      }
    }
    return kept;
  }

  static std::vector<nlohmann::json> Via(const nlohmann::json &r,
                                         const std::string &via) {
    std::vector<nlohmann::json> found;
    for (const auto &e : r["results"]) {
      if (e["via"] == via) {
        found.push_back(e);
      }
    }
    return found;
  }
};

TEST_F(ExplainQuestionMemoryTest, EpisodesShowWhenAValueChanged) {
  Output("epmem --set learning on");
  Output("run 12");
  nlohmann::json r = Ask("How did the contents of the jug change?");
  std::set<std::pair<int64_t, std::string>> contents;
  for (const auto &e : Via(r, "epmem")) {
    EXPECT_EQ(e["type"], "episode-wme");
    EXPECT_TRUE(e["p"].is_number());
    if (e["attr"] == "contents") {
      contents.insert({e["episode"].get<int64_t>(), e["value"].get<std::string>()});
    }
  }
  /* before and after each change, in episodes that really hold these values */
  std::set<std::string> values;
  for (const auto &c : contents) {
    values.insert(c.second);
    std::string episode = Output(("epmem --print " + std::to_string(c.first)).c_str());
    EXPECT_NE(episode.find("^contents " + c.second), std::string::npos) << episode;
  }
  EXPECT_EQ(values, (std::set<std::string>{"0", "1", "2", "3"}));
  EXPECT_TRUE(Find(r, "episode-wme", "epmem", {{"attr", "volume"}, {"value", "5"}}))
      << "the object stays identifiable";
}

TEST_F(ExplainQuestionMemoryTest, EpisodeEvidenceIsLimitedAndReadOnly) {
  Output("epmem --set learning on");
  Output("run 12");
  std::string wm = Output("print --internal (* ^* *)");
  std::string stats = Stats("epmem --stats");
  nlohmann::json r = Ask("How did the contents of the jug change?");
  EXPECT_EQ(Output("print --internal (* ^* *)"), wm);
  EXPECT_EQ(Stats("epmem --stats"), stats) << "no retrieval, no new episode";
  std::set<int64_t> episodes;
  for (const auto &e : Via(r, "epmem")) {
    episodes.insert(e["episode"].get<int64_t>());
  }
  EXPECT_LE(episodes.size(), 6u) << "at most 3 changes, each before and after";
}

TEST_F(ExplainQuestionMemoryTest, NoEpisodeEvidenceWithoutEpmem) {
  Output("epmem --set learning off");
  Output("run 12");
  EXPECT_TRUE(Via(Ask("How did the contents of the jug change?"), "epmem").empty());
}

TEST_F(ExplainQuestionMemoryTest, SemanticMemoryFindsTheFactsInQuestion) {
  Output("smem --set learning on");
  Output("smem --add {(<a> ^name zero ^digit 0 ^next <b>) (<b> ^name one ^digit 1) "
         "(<c> ^name banana ^colour yellow)}");
  Output("run 2");
  std::string wm = Output("print --internal (* ^* *)");
  std::string stats = Stats("smem --stats");
  /* With bge-m3 the fact named zero scores 0.67, one 0.45 and banana 0.33, so
     at 0.5 only the first links. */
  nlohmann::json r = Ask("--threshold 0.5 What is called zero?");
  EXPECT_EQ(Output("print --internal (* ^* *)"), wm);
  EXPECT_EQ(Stats("smem --stats"), stats) << "no retrieval, no new activation";
  EXPECT_TRUE(Find(r, "smem-wme", "smem", {{"attr", "name"}, {"value", "zero"}})) << r.dump();
  EXPECT_TRUE(Find(r, "smem-wme", "smem", {{"attr", "digit"}, {"value", "0"}})) << r.dump();
  EXPECT_FALSE(Find(r, "smem-wme", "smem", {{"attr", "colour"}})) << "nothing like the question";
  EXPECT_FALSE(Find(r, "smem-wme", "smem", {{"attr", "digit"}, {"value", "1"}})) << "another fact";
  ASSERT_FALSE(r["smem_mappings"].empty());
  EXPECT_NE(r["smem_mappings"][0]["document"].get<std::string>().find("zero"),
            std::string::npos);
}

TEST_F(ExplainQuestionMemoryTest, MemoriesAreLeftOutOfThePathOnlyResult) {
  Output("epmem --set learning on");
  Output("smem --set learning on");
  Output("smem --add {(<a> ^name zero ^digit 0)}");
  Output("run 12");
  nlohmann::json r = Ask("--wm-only How did the contents of the jug change?");
  EXPECT_TRUE(Via(r, "epmem").empty());
  EXPECT_TRUE(Via(r, "smem").empty());
}

TEST_F(ExplainQuestionLinkedTest, ContextHasStackDecisionsRulesAndStats) {
  ASSERT_TRUE(agent->SetDatamap(DATAMAP));
  /* nothing links at 1, so the context is all there is */
  nlohmann::json r = Ask("--threshold 1 Is the cat around?");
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

TEST_F(ExplainQuestionLinkedTest, OperatorNamedInTheQuestion) {
  ASSERT_TRUE(agent->SetDatamap(DATAMAP));
  /* its best link is the operator name fill (0.64 with bge-m3) */
  nlohmann::json r = Ask("Why did you fill?");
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

TEST_F(ExplainQuestionLinkedTest, ProvenanceOfStateWmes) {
  ASSERT_TRUE(agent->SetDatamap(DATAMAP));
  nlohmann::json r = Ask("How much water is in the jugs?");
  const nlohmann::json *pref =
      Find(r, "preference", "provenance", {{"attr", "jug"}});
  ASSERT_NE(pref, nullptr);
  EXPECT_EQ((*pref)["rule"], "init");
  EXPECT_NE(Find(r, "rule", "provenance", {{"name", "init"}}), nullptr);
}

TEST_F(ExplainQuestionLinkedTest, WmOnlyKeepsThePathWmes) {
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

TEST_F(ExplainQuestionLinkedTest, LoadsTheDatamapFromAFile) {
  std::string path = ::testing::TempDir() + "explain_question_datamap.vsa.json";
  std::ofstream(path) << DATAMAP;
  std::string out = agent->ExecuteCommandLine(
      ("explain question --datamap " + path + " What is in the jugs?").c_str());
  EXPECT_TRUE(agent->GetLastCommandLineResult()) << out;
  EXPECT_NE(out.find("Mappings:"), std::string::npos) << out;
  EXPECT_FALSE(agent->GetDatamap().empty()) << "the file is stored for later";
  std::remove(path.c_str());
}

TEST_F(ExplainQuestionTest, LoadDatamapStoresTheProjectFile) {
  std::string path = ::testing::TempDir() + "load_datamap.vsa.json";
  std::ofstream(path) << DATAMAP;
  std::string out =
      agent->ExecuteCommandLine(("load datamap {" + path + "}").c_str());
  ASSERT_TRUE(agent->GetLastCommandLineResult()) << out;
  EXPECT_NE(out.find("Datamap loaded: "), std::string::npos) << out;
  EXPECT_EQ(agent->GetDatamap(), DATAMAP) << "as set_datamap stores it";
  std::remove(path.c_str());
}

TEST_F(ExplainQuestionTest, SourceStoresAProjectFile) {
  std::string path = ::testing::TempDir() + "source_datamap.vsa.json";
  std::ofstream(path) << DATAMAP;
  std::string out =
      agent->ExecuteCommandLine(("source {" + path + "}").c_str());
  ASSERT_TRUE(agent->GetLastCommandLineResult()) << out;
  EXPECT_NE(out.find("Datamap loaded: "), std::string::npos) << out;
  EXPECT_EQ(agent->GetDatamap(), DATAMAP);
  std::remove(path.c_str());

  /* in any case, and through SML's LoadProductions(), which sources */
  path = ::testing::TempDir() + "source_datamap.VSA.JSON";
  std::ofstream(path) << DATAMAP;
  ASSERT_TRUE(agent->SetDatamap("{}")); // set_datamap stores any text
  ASSERT_TRUE(agent->LoadProductions(path.c_str()))
      << agent->GetLastErrorDescription();
  EXPECT_EQ(agent->GetDatamap(), DATAMAP);
  std::remove(path.c_str());
}

TEST_F(ExplainQuestionTest, SourceStoresAProjectFileNextToTheRules) {
  /* a relative path in an agent's source is relative to that file */
  std::string dir = ::testing::TempDir();
  std::string agentFile = dir + "source_agent.soar";
  std::string datamapFile = dir + "source_agent.vsa.json";
  std::ofstream(datamapFile) << DATAMAP;
  std::ofstream(agentFile) << "source source_agent.vsa.json\n"
                              "sp {source*agent*rule (state <s> ^superstate "
                              "nil) --> (<s> ^sourced yes)}\n";
  std::string out =
      agent->ExecuteCommandLine(("source {" + agentFile + "}").c_str());
  ASSERT_TRUE(agent->GetLastCommandLineResult()) << out;
  EXPECT_EQ(agent->GetDatamap(), DATAMAP);
  EXPECT_NE(out.find("1 production"), std::string::npos) << out;
  std::remove(agentFile.c_str());
  std::remove(datamapFile.c_str());
}

TEST_F(ExplainQuestionTest, LoadDatamapKeepsTheStoredOneOnAnError) {
  ASSERT_TRUE(agent->SetDatamap(DATAMAP));
  std::string path = ::testing::TempDir() + "not_a_datamap.vsa.json";
  std::ofstream(path) << R"({"version": "6"})";
  for (const std::string &command :
       {"load datamap {" + path + "}", std::string("load datamap"),
        std::string("load datamap /nonexistent/x.vsa.json"),
        "source {" + path + "}",
        std::string("source /nonexistent/x.vsa.json")}) {
    agent->ExecuteCommandLine(command.c_str());
    EXPECT_FALSE(agent->GetLastCommandLineResult()) << command;
    EXPECT_EQ(agent->GetDatamap(), DATAMAP) << command;
  }
  std::remove(path.c_str());
}

TEST_F(ExplainQuestionTest, PrecomputedVectorsStandInForTheModel) {
  /* a model directory with embeddings.jsonl: no model runs, in any build */
  ASSERT_TRUE(agent->SetDatamap(DATAMAP));
  const std::string question = "Which jug is full?";
  std::map<std::string, std::vector<float>> known;
  std::string linked; /* the one document that points where the question does */
  nlohmann::json result;
  for (int round = 0; round < 5 && result.is_null(); round++) {
    /* a new directory each round, because the kernel keeps an embedder */
    std::string dir =
        ::testing::TempDir() + "precomputed_" + std::to_string(round);
    std::filesystem::create_directories(dir);
    {
      std::ofstream f(dir + "/embeddings.jsonl");
      for (const auto &kv : known) {
        f << nlohmann::json{{"text", kv.first}, {"vector", kv.second}}.dump()
          << "\n";
      }
    }
    std::string out = agent->ExecuteCommandLine(
        ("explain question --json --threshold 0 --top-k 1 --model {" + dir +
         "} " + question)
            .c_str());
    if (agent->GetLastCommandLineResult()) {
      result = nlohmann::json::parse(out);
    } else {
      /* every text without a vector is named, so that a caller can add it */
      size_t open = out.find('['), close = out.rfind(']');
      ASSERT_TRUE(open != std::string::npos && close > open) << out;
      nlohmann::json missing =
          nlohmann::json::parse(out.substr(open, close - open + 1));
      ASSERT_FALSE(missing.empty()) << out;
      for (const auto &t : missing) {
        std::string text = t.get<std::string>();
        if (round == 0 && linked.empty() && text != question) {
          linked = text; /* the first datamap document */
        }
        bool same = text == question || text == linked;
        known[text] = same ? std::vector<float>{2.0f, 0.0f}
                           : std::vector<float>{0.0f, 3.0f};
      }
      if (round == 0) {
        EXPECT_EQ(missing[0], question) << "the question comes first";
      }
    }
    std::filesystem::remove_all(dir);
  }
  ASSERT_FALSE(result.is_null()) << "a text was still missing";
  ASSERT_EQ(result["mappings"].size(), 1u) << result.dump();
  EXPECT_EQ(result["mappings"][0]["datamap_term"], linked);
  EXPECT_DOUBLE_EQ(result["mappings"][0]["score"].get<double>(), 1.0)
      << "the vectors are normalized";
}

TEST_F(ExplainQuestionTest, PrecomputedVectorsMustBeValid) {
  ASSERT_TRUE(agent->SetDatamap(DATAMAP));
  std::string dir = ::testing::TempDir() + "precomputed_invalid";
  std::filesystem::create_directories(dir);
  std::ofstream(dir + "/embeddings.jsonl")
      << R"({"text": "a", "vector": [1, 0]})" << "\n"
      << R"({"text": "b", "vector": [1, 0, 0]})" << "\n";
  std::string out = agent->ExecuteCommandLine(
      ("explain question --model {" + dir + "} Which jug?").c_str());
  EXPECT_FALSE(agent->GetLastCommandLineResult());
  EXPECT_NE(out.find("embeddings.jsonl:2"), std::string::npos) << out;
  std::filesystem::remove_all(dir);
}

TEST_F(ExplainQuestionTest, QuestionOptionsOnlyWithQuestion) {
  agent->ExecuteCommandLine("explain --threshold 0.5 operator fill");
  EXPECT_FALSE(agent->GetLastCommandLineResult());
}

TEST_F(ExplainQuestionLinkedTest, ScopeAllFollowsEveryState) {
  ASSERT_TRUE(agent->SetDatamap(DATAMAP));
  nlohmann::json top = Ask("--scope top Which jug?");
  nlohmann::json all = Ask("--scope all Which jug?");
  EXPECT_GE(all["results"].size(), top["results"].size());
}

TEST_F(ExplainQuestionTest, NeedsTheModel) {
  ASSERT_TRUE(agent->SetDatamap(DATAMAP));
  std::string out = agent->ExecuteCommandLine(
      "explain question --model /nonexistent/model Which jug?");
  EXPECT_FALSE(agent->GetLastCommandLineResult());
  EXPECT_FALSE(out.empty());
}

TEST_F(ExplainQuestionLinkedTest, LinksAGermanQuestion) {
  ASSERT_TRUE(agent->SetDatamap(DATAMAP));
  nlohmann::json r =
      Ask("--threshold 0 --top-k 4 Wie viel Wasser ist in den Krügen?");
  EXPECT_EQ(r["mappings"].size(), 4u);
  for (const auto &m : r["mappings"]) {
    EXPECT_LE(m["score"].get<double>(), 1.0);
    EXPECT_GT(m["score"].get<double>(), 0.0);
  }
  EXPECT_TRUE(HasWme(r, "contents", "3")) << r["mappings"].dump();
}

TEST_F(ExplainQuestionLinkedTest, ThresholdDropsWeakLinks) {
  ASSERT_TRUE(agent->SetDatamap(DATAMAP));
  const std::string question = "How much water is in the jugs?";

  nlohmann::json all = Ask("--threshold 0 " + question);
  ASSERT_EQ(all["mappings"].size(), 5u) << "at 0, the DEFAULT_TOP_K best";
  double lowest = all["mappings"].back()["score"].get<double>();
  double highest = all["mappings"].front()["score"].get<double>();
  ASSERT_LT(lowest, highest);

  nlohmann::json some =
      Ask("--threshold " + std::to_string(highest) + " " + question);
  ASSERT_FALSE(some["mappings"].empty()) << "a link at the threshold stays";
  EXPECT_LT(some["mappings"].size(), all["mappings"].size());
  for (const auto &m : some["mappings"]) {
    EXPECT_GE(m["score"].get<double>(), highest);
  }

  /* Nothing reaches it: no links and no evidence from them, only the context */
  nlohmann::json none = Ask("--threshold 1 Is the cat around?");
  EXPECT_TRUE(none["mappings"].empty());
  EXPECT_TRUE(none["query"].empty());
  EXPECT_TRUE(none["rule_mappings"].empty());
  EXPECT_TRUE(none["smem_mappings"].empty());
  for (const auto &e : none["results"]) {
    EXPECT_EQ(e["via"], "context") << e.dump();
  }
}

TEST_F(ExplainQuestionLinkedTest, DefaultThresholdAndTopK) {
  ASSERT_LT(soar::explain::DEFAULT_THRESHOLD, 1.0);
  ASSERT_TRUE(agent->SetDatamap(DATAMAP));
  /* An explicit threshold wins over the default */
  nlohmann::json at_default = Ask("How much water is in the jugs?");
  EXPECT_FALSE(at_default["mappings"].empty());
  for (const auto &m : at_default["mappings"]) {
    EXPECT_GE(m["score"].get<double>(), soar::explain::DEFAULT_THRESHOLD);
  }
  nlohmann::json strict = Ask("--threshold 1 How much water is in the jugs?");
  EXPECT_TRUE(strict["mappings"].empty());
}

/* A top state, a substate of the high-level operator pour, and a tie impasse
 * below it */
const char *const kStatesDatamap = R"({"datamap": {"rootId": "r", "vertices": [
      {"id": "r", "type": "SOAR_ID", "outEdges": [
        {"name": "name", "toId": "n", "comment": "what the agent is:\n a robot"},
        {"name": "operator", "toId": "o1"},
        {"name": "jug", "toId": "j"},
        {"name": "operator", "toId": "o2"},
        {"name": "superstate", "toId": "nil"}]},
      {"id": "n", "type": "ENUMERATION", "choices": ["sander", "water-jug"]},
      {"id": "nil", "type": "ENUMERATION", "choices": ["nil"]},
      {"id": "j", "type": "SOAR_ID", "outEdges": [
        {"name": "contents", "toId": "c"},
        {"name": "count", "toId": "k"}]},
      {"id": "c", "type": "INTEGER", "min": 0, "max": 9},
      {"id": "k", "type": "INTEGER", "min": 1},
      {"id": "o1", "type": "SOAR_ID", "outEdges": [
        {"name": "name", "toId": "fill"},
        {"name": "jug", "toId": "j"}]},
      {"id": "o2", "type": "SOAR_ID", "outEdges": [
        {"name": "name", "toId": "pour"}]},
      {"id": "fill", "type": "ENUMERATION", "choices": ["fill"]},
      {"id": "pour", "type": "ENUMERATION", "choices": ["pour"]},
      {"id": "s", "type": "SOAR_ID", "outEdges": [
        {"name": "superstate", "toId": "r"},
        {"name": "jug", "toId": "j"},
        {"name": "ratio", "toId": "f"},
        {"name": "note", "toId": "t"}]},
      {"id": "f", "type": "FLOAT"},
      {"id": "t", "type": "STRING"},
      {"id": "i", "type": "SOAR_ID", "outEdges": [
        {"name": "superstate", "toId": "s"},
        {"name": "item", "toId": "o1"}]}]},
    "layout": {"type": "OPERATOR_ROOT", "name": "agent", "children": [
      {"type": "FILE_OPERATOR", "name": "elaborations"},
      {"type": "HIGH_LEVEL_OPERATOR", "name": "pour", "dmId": "s",
       "children": [{"type": "HIGH_LEVEL_IMPASSE_OPERATOR",
                     "name": "Impasse__Operator_Tie", "dmId": "i"}]}]},
    "version": "6"})";

TEST(DatamapText, EveryStateWithTypesAndEachIdentifierOnce) {
  const char *const datamap = kStatesDatamap;
  std::string text = soar::explain::datamap_text(datamap);
  size_t states = text.find("\nTop state:\n");
  ASSERT_NE(states, std::string::npos) << text;
  EXPECT_EQ(text.substr(states),
            "\nTop state:\n"
            "^jug: identifier\n"
            "  ^contents: integer 0..9\n"
            "  ^count: integer from 1\n"
            "^name: enumeration sander, water-jug  # what the agent is: a "
            "robot\n"
            "^operator: identifier\n"
            "  ^jug: identifier, like ^jug\n"
            "  ^name: enumeration fill\n"
            "^operator: identifier\n"
            "  ^name: enumeration pour\n"
            "^superstate: enumeration nil\n"
            "\nSubstate pour:\n"
            "^jug: identifier, like ^jug in the top state\n"
            "^note: string\n"
            "^ratio: float\n"
            "^superstate: identifier, the top state\n"
            "\nSubstate pour > Impasse__Operator_Tie:\n"
            "^item: identifier, like ^operator (fill) in the top state\n"
            "^superstate: identifier, the state of pour\n");
}

/* One entry per line of the text, with the path that 'like ^x' refers to */
TEST(DatamapText, EntriesAreTheLinesOfTheText) {
  nlohmann::json entries = soar::explain::datamap_entries(kStatesDatamap);
  std::istringstream text(soar::explain::datamap_text(kStatesDatamap));
  size_t lines = 0;
  for (std::string line; std::getline(text, line);) {
    lines += line.find_first_not_of(' ') != std::string::npos &&
             line[line.find_first_not_of(' ')] == '^';
  }
  ASSERT_EQ(entries.size(), 16u) << entries.dump(1);
  EXPECT_EQ(entries.size(), lines);
  EXPECT_EQ(entries[0],
            (nlohmann::json{
                {"state", "top"}, {"path", "jug"}, {"type", "identifier"}}));
  EXPECT_EQ(entries[3],
            (nlohmann::json{{"state", "top"},
                            {"path", "name"},
                            {"type", "enumeration sander, water-jug"}}))
      << "the type without the comment";
  EXPECT_EQ(entries[5], (nlohmann::json{{"state", "top"},
                                        {"path", "operator (fill).jug"},
                                        {"type", "identifier, like ^jug"}}));
  EXPECT_EQ(
      entries[14],
      (nlohmann::json{
          {"state", "pour > Impasse__Operator_Tie"},
          {"path", "item"},
          {"type", "identifier, like ^operator (fill) in the top state"}}));
  EXPECT_TRUE(soar::explain::datamap_entries("not json").empty());
}

TEST(DatamapText, NothingWithoutADatamap) {
  EXPECT_EQ(soar::explain::datamap_text(""), "");
  EXPECT_EQ(soar::explain::datamap_text("not json"), "");
  EXPECT_EQ(soar::explain::datamap_text(R"({"version": "6"})"), "");
  EXPECT_EQ(soar::explain::datamap_text(
                R"({"datamap": {"rootId": "r", "vertices": [
                      {"id": "r", "type": "SOAR_ID"}]}})"),
            "");
}

/* explain datamap prints the stored datamap as datamap_text does, and with
   --json its entries */
TEST_F(ExplainQuestionTest, ExplainDatamapPrintsTheStoredDatamap) {
  ASSERT_TRUE(agent->SetDatamap(kStatesDatamap));
  std::string text = agent->ExecuteCommandLine("explain datamap");
  ASSERT_TRUE(agent->GetLastCommandLineResult()) << text;
  EXPECT_EQ(text, soar::explain::datamap_text(kStatesDatamap));
  std::string entries = agent->ExecuteCommandLine("explain datamap --json");
  ASSERT_TRUE(agent->GetLastCommandLineResult()) << entries;
  EXPECT_EQ(nlohmann::json::parse(entries),
            soar::explain::datamap_entries(kStatesDatamap));
}

TEST_F(ExplainQuestionTest, ExplainDatamapNeedsADatamap) {
  agent->ExecuteCommandLine("explain datamap");
  EXPECT_FALSE(agent->GetLastCommandLineResult());
  ASSERT_TRUE(agent->SetDatamap(R"({"version": "6"})"));
  agent->ExecuteCommandLine("explain datamap");
  EXPECT_FALSE(agent->GetLastCommandLineResult()) << "not a datamap";
  ASSERT_TRUE(agent->SetDatamap(kStatesDatamap));
  for (const char *wrong :
       {"explain datamap extra", "explain datamap --top-k 3",
        "explain datamap --last 2"}) {
    agent->ExecuteCommandLine(wrong);
    EXPECT_FALSE(agent->GetLastCommandLineResult()) << wrong;
  }
}

} // namespace
