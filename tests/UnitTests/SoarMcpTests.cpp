#include <gtest/gtest.h>

#include "embedding_linker.h"
#include "mcp_server.h"
#include "sml_Client.h"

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
