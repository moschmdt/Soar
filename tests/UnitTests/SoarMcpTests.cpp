#include <gtest/gtest.h>

#include "mcp_server.h"
#include "question_classifier.h"
#include "sml_Client.h"

#include <cstdio>
#include <fstream>
#include <sstream>

namespace {

using nlohmann::json;

const char *const DATAMAP = R"({
  "datamap": {
    "rootId": "root",
    "vertices": [
      {"id": "root", "type": "SOAR_ID", "outEdges": [
        {"name": "jug", "toId": "jug"},
        {"name": "superstate", "toId": "nil"}]},
      {"id": "jug", "type": "SOAR_ID", "outEdges": [
        {"name": "contents", "toId": "int"},
        {"name": "volume", "toId": "int"}]},
      {"id": "nil", "type": "ENUMERATION", "choices": ["nil"]},
      {"id": "int", "type": "INTEGER"}]},
  "version": "6"})";

class SoarMcpTest : public ::testing::Test {
protected:
  void SetUp() override {
    kernel = sml::Kernel::CreateKernelInCurrentThread(true,
                                                      sml::Kernel::kUseAnyPort);
    agent = kernel->CreateAgent("soar-mcp-test");
    agent->ExecuteCommandLine(
        "sp {init (state <s> ^superstate nil) --> (<s> ^jug <a> ^jug <b>) "
        "(<a> ^volume 3 ^contents 3) (<b> ^volume 5 ^contents 0)}");
    agent->ExecuteCommandLine("run 1");
    ASSERT_TRUE(agent->SetDatamap(DATAMAP));
  }

  void TearDown() override {
    kernel->Shutdown();
    delete kernel;
  }

  /* Feeds the client messages to a server and returns what it sent */
  std::vector<json> Serve(const std::vector<json> &messages,
                          soar::mcp::Config config = {},
                          const soar::mcp::QuestionClassifier *c = nullptr) {
    std::stringstream in, out;
    for (const auto &m : messages) {
      in << m.dump() << "\n";
    }
    soar::mcp::Server server(agent, c, config, in, out);
    server.run();
    std::vector<json> sent;
    std::string line;
    while (std::getline(out, line)) {
      sent.push_back(json::parse(line));
    }
    return sent;
  }

  static json Initialize(json capabilities = json::object()) {
    return {{"jsonrpc", "2.0"},
            {"id", 100},
            {"method", "initialize"},
            {"params",
             {{"protocolVersion", "2025-06-18"},
              {"capabilities", capabilities},
              {"clientInfo", {{"name", "test"}, {"version", "1"}}}}}};
  }

  static json Ask(const std::string &question, int id = 101) {
    return {{"jsonrpc", "2.0"},
            {"id", id},
            {"method", "tools/call"},
            {"params",
             {{"name", "ask_agent"}, {"arguments", {{"question", question}}}}}};
  }

  static const json &Reply(const std::vector<json> &sent, int id) {
    for (const auto &m : sent) {
      if (m.value("id", json()) == id && !m.contains("method")) {
        return m;
      }
    }
    static const json none;
    return none;
  }

  sml::Kernel *kernel = nullptr;
  sml::Agent *agent = nullptr;
};

TEST_F(SoarMcpTest, InitializeAndListTools) {
  auto sent =
      Serve({Initialize(),
             {{"jsonrpc", "2.0"}, {"method", "notifications/initialized"}},
             {{"jsonrpc", "2.0"}, {"id", 102}, {"method", "tools/list"}}});
  ASSERT_EQ(sent.size(), 2u) << "notifications get no reply";
  EXPECT_EQ(Reply(sent, 100)["result"]["protocolVersion"], "2025-06-18");
  EXPECT_TRUE(Reply(sent, 100)["result"]["capabilities"].contains("tools"));
  const json &tools = Reply(sent, 102)["result"]["tools"];
  ASSERT_EQ(tools.size(), 1u);
  EXPECT_EQ(tools[0]["name"], "ask_agent");
  EXPECT_EQ(tools[0]["annotations"]["readOnlyHint"], true);
}

TEST_F(SoarMcpTest, AskReturnsWmesAndRisk) {
  auto sent = Serve({Initialize(), Ask("How much water is in the jugs?")});
  const json &result = Reply(sent, 101)["result"];
  ASSERT_EQ(result["isError"], false) << result.dump();
  const json &s = result["structuredContent"];
  EXPECT_EQ(s["language"], "en");
  EXPECT_EQ(s["translated"], false);
  EXPECT_TRUE(s["category"].is_null()) << "no classifier loaded";
  EXPECT_EQ(s["criticality"], 1.0);
  EXPECT_EQ(s["risk"]["worst"], 0.0) << "an exact match is certain";
  bool contents = false;
  for (const auto &w : s["results"]) {
    contents |= w["attr"] == "contents" && w["value"] == "3";
  }
  EXPECT_TRUE(contents) << s.dump();
  EXPECT_TRUE(s["elicitation"].is_null());
}

TEST_F(SoarMcpTest, TranslatesThroughSampling) {
  soar::mcp::Config config;
  config.translate = true;
  json sampled = {
      {"jsonrpc", "2.0"},
      {"id", 1},
      {"result",
       {{"role", "assistant"},
        {"content",
         {{"type", "text"}, {"text", "How much water is in the jugs?"}}},
        {"model", "scripted"}}}};
  auto sent = Serve({Initialize({{"sampling", json::object()}}),
                     Ask("Wie viel Wasser ist in den Krügen?"), sampled},
                    config);
  ASSERT_EQ(sent[1]["method"], "sampling/createMessage");
  const json &s = Reply(sent, 101)["result"]["structuredContent"];
  EXPECT_EQ(s["language"], "de");
  EXPECT_EQ(s["translated"], true);
  EXPECT_EQ(s["question_en"], "How much water is in the jugs?");
  EXPECT_FALSE(s["results"].empty());
}

TEST_F(SoarMcpTest, NoTranslationWithoutTheClientCapability) {
  soar::mcp::Config config;
  config.translate = true;
  auto sent =
      Serve({Initialize(), Ask("Wie viel Wasser ist in den Krügen?")}, config);
  EXPECT_EQ(Reply(sent, 101)["result"]["structuredContent"]["translated"],
            false);
}

TEST_F(SoarMcpTest, ElicitationKeepsOnlyTheChosenPath) {
  soar::mcp::Config config;
  config.risk_threshold = 0.0;
  json answer = {
      {"jsonrpc", "2.0"},
      {"id", 1},
      {"result", {{"action", "accept"}, {"content", {{"path", "jug"}}}}}};
  json ping = {{"jsonrpc", "2.0"}, {"id", 7}, {"method", "ping"}};
  auto sent = Serve({Initialize({{"elicitation", json::object()}}),
                     Ask("How much water is in the jugs?"), ping, answer},
                    config);
  ASSERT_EQ(sent[1]["method"], "elicitation/create");
  EXPECT_TRUE(Reply(sent, 7).contains("result"))
      << "pings are answered while waiting";
  const json &s = Reply(sent, 101)["result"]["structuredContent"];
  EXPECT_EQ(s["elicitation"]["action"], "accept");
  bool any_path = false;
  for (const auto &w : s["results"]) {
    if (w["via"] == "path") {
      any_path = true;
      EXPECT_EQ(w["path"], (json{"jug"}));
    }
  }
  EXPECT_TRUE(any_path);
}

TEST_F(SoarMcpTest, DeclinedElicitationReturnsNoWmes) {
  soar::mcp::Config config;
  config.risk_threshold = 0.0;
  json answer = {
      {"jsonrpc", "2.0"}, {"id", 1}, {"result", {{"action", "decline"}}}};
  auto sent = Serve({Initialize({{"elicitation", json::object()}}),
                     Ask("How much water is in the jugs?"), answer},
                    config);
  const json &s = Reply(sent, 101)["result"]["structuredContent"];
  EXPECT_EQ(s["elicitation"]["action"], "decline");
  for (const auto &w : s["results"]) {
    EXPECT_NE(w["via"], "path") << "no matched path is confirmed";
  }
}

TEST_F(SoarMcpTest, ProtocolErrors) {
  auto sent = Serve(
      {Initialize(),
       {{"jsonrpc", "2.0"}, {"id", 102}, {"method", "resources/read"}},
       {{"jsonrpc", "2.0"},
        {"id", 103},
        {"method", "tools/call"},
        {"params", {{"name", "ask_agent"}, {"arguments", json::object()}}}}});
  EXPECT_EQ(Reply(sent, 102)["error"]["code"], -32601);
  EXPECT_EQ(Reply(sent, 103)["error"]["code"], -32602);
}

TEST(SoarMcpCliWords, RemovesTokenizerSpecialsAndLeadingDashes) {
  EXPECT_EQ(soar::mcp::cli_words("What's {in} the \"jug\"; --now?"),
            "What's in the jug now?");
}

TEST(SoarMcpClassifier, ReadsQuotedCsvAndVotes) {
  std::string path = ::testing::TempDir() + "soar_mcp_questions.csv";
  std::ofstream(path) << "Question;Group;Q_Importance\n"
                      << "Why did you pick that cup?;why;4.0\n"
                      << "\"Why did you stop; \"\"really\"\"?\";why;5.0\n"
                      << "How long did it take?;time;2.0\n"
                      << "\"When did you\nstart?\";time, why;3.0\n";
  soar::mcp::QuestionClassifier c(2);
  std::string error;
  ASSERT_TRUE(c.load(path, error)) << error;
  std::remove(path.c_str());
  auto category = c.classify("Why did you stop moving?");
  EXPECT_EQ(category.first, "why");
  EXPECT_GT(category.second, 0.5);
  EXPECT_DOUBLE_EQ(c.criticality("time"), 0.375);
  EXPECT_DOUBLE_EQ(c.criticality("why"), (4.0 + 5.0 + 3.0) / 3 / 4 - 0.25);
  EXPECT_DOUBLE_EQ(c.criticality("unknown"), 1.0);
}

} // namespace
