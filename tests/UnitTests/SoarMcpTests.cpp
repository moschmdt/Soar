#include <gtest/gtest.h>

#include "embedding_linker.h"
#include "mcp_server.h"
#include "sml_Client.h"

#include <nlohmann/json.hpp>

#include <cstdlib>
#include <sstream>
#include <string>
#include <vector>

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
                          soar::mcp::Config config = {}) {
    std::stringstream in, out;
    for (const auto &m : messages) {
      in << m.dump() << "\n";
    }
    soar::mcp::Server server(agent, config, in, out);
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

TEST_F(SoarMcpTest, InstructionsCarryTheDatamap) {
  auto sent = Serve({Initialize()});
  ASSERT_EQ(sent.size(), 1u);
  std::string text = Reply(sent, 100)["result"].value("instructions", "");
  EXPECT_EQ(text.find("Use ask_agent"), 0u) << text;
  EXPECT_NE(text.find("\n\nThe agent's datamap"), std::string::npos) << text;
  EXPECT_NE(text.find("\nTop state:\n"
                      "^jug: identifier\n"
                      "  ^contents: integer\n"
                      "  ^volume: integer\n"
                      "^superstate: enumeration nil\n"),
            std::string::npos)
      << text;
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

TEST(SoarMcpDatamapContext, EveryStateWithTypesAndEachIdentifierOnce) {
  const char *const datamap = kStatesDatamap;
  std::string text = soar::mcp::datamap_context(datamap);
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
TEST(SoarMcpDatamapContext, EntriesAreTheLinesOfTheText) {
  nlohmann::json entries =
      nlohmann::json::parse(soar::mcp::datamap_entries(kStatesDatamap));
  std::istringstream text(soar::mcp::datamap_context(kStatesDatamap));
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
  EXPECT_EQ(soar::mcp::datamap_entries("not json"), "");
}

TEST(SoarMcpDatamapContext, NothingWithoutADatamap) {
  EXPECT_EQ(soar::mcp::datamap_context(""), "");
  EXPECT_EQ(soar::mcp::datamap_context("not json"), "");
  EXPECT_EQ(soar::mcp::datamap_context(R"({"version": "6"})"), "");
  EXPECT_EQ(soar::mcp::datamap_context(
                R"({"datamap": {"rootId": "r", "vertices": [
                      {"id": "r", "type": "SOAR_ID"}]}})"),
            "");
}

/* Needs the bge-m3 model directory in SOAR_EMBEDDING_MODEL and a build with
   ONNX Runtime */
TEST_F(SoarMcpTest, AskReturnsWmes) {
  if (!std::getenv("SOAR_EMBEDDING_MODEL") ||
      !soar::explain::SentenceEmbedder::compiled_in()) {
    GTEST_SKIP() << "Needs SOAR_EMBEDDING_MODEL and a build with ONNXRUNTIME.";
  }
  /* in German: the question goes to the kernel word for word */
  auto sent = Serve({Initialize({{"sampling", json::object()}}),
                     Ask("Wie viel Wasser ist in den Krügen?")});
  ASSERT_EQ(sent.size(), 2u) << "no request to the client, no translation";
  const json &reply = Reply(sent, 101);
  ASSERT_TRUE(reply.contains("result")) << reply.dump();
  const json &result = reply["result"];
  ASSERT_EQ(result.value("isError", true), false) << result.dump();
  const json &s = result["structuredContent"];
  EXPECT_EQ(s["question"], "Wie viel Wasser ist in den Krügen?");
  EXPECT_FALSE(s["mappings"].empty());
  /* value(): decisions, statistics and other context elements have no attr,
     and operator[] on a missing key of a const json is undefined */
  bool contents = false;
  for (const auto &w : s["results"]) {
    contents |=
        w.value("attr", "") == "contents" && w.value("value", "") == "3";
  }
  EXPECT_TRUE(contents) << s.dump();
  /* the text an LLM reads is the same result as compact JSON, on one line */
  const std::string text = result["content"][0].value("text", "");
  EXPECT_EQ(text.find('\n'), std::string::npos);
  EXPECT_EQ(json::parse(text), s);
}

TEST_F(SoarMcpTest, AFailedQuestionIsAToolError) {
  soar::mcp::Config config;
  config.model_dir = "/nonexistent/model";
  auto sent =
      Serve({Initialize(), Ask("How much water is in the jugs?")}, config);
  const json &result = Reply(sent, 101)["result"];
  EXPECT_EQ(result["isError"], true) << result.dump();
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

} // namespace
