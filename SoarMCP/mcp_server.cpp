/*************************************************************************
 * PLEASE SEE THE FILE "license.txt" (INCLUDED WITH THIS SOFTWARE PACKAGE)
 * FOR LICENSE AND COPYRIGHT INFORMATION.
 *************************************************************************/

#include "mcp_server.h"

#include "explain_question.h"
#include "sml_Client.h"

#include <algorithm>
#include <cstring>
#include <iterator>
#include <sstream>
#include <stdexcept>

namespace soar {
namespace mcp {

namespace {

using json = nlohmann::json;

const char *const PROTOCOL_VERSIONS[] = {"2025-06-18", "2025-03-26",
                                         "2024-11-05"};

struct RpcError : std::runtime_error {
  int code;
  RpcError(int code, const std::string &message)
      : std::runtime_error(message), code(code) {}
};

std::string trim(const std::string &s) {
  size_t b = s.find_first_not_of(" \t\r\n");
  size_t e = s.find_last_not_of(" \t\r\n");
  return b == std::string::npos ? "" : s.substr(b, e - b + 1);
}

std::string language_name(const std::string &code) {
  return code == "en" ? "English" : code == "de" ? "German" : code;
}

json tool_definition() {
  return {
      {"name", "ask_agent"},
      {"title", "Ask the Soar agent"},
      {"description",
       "Answers a question about the Soar agent's current state from its "
       "working memory, its decision log and its rules. Pass the user's "
       "question word for word; do not rephrase or translate it. Returns the "
       "datamap terms and rule names the question matched, and the evidence: "
       "WMEs along the matched paths, decisions, candidates, "
       "preferences, rules and firing counts of the operators it names, and "
       "episodes in which what it names changed, facts from semantic memory, "
       "the agent's current deliberation (goal stack, goal, latest "
       "decisions, statistics). Each element says how it was found (via) "
       "and, if it was matched, its alignment score p. Base the answer only "
       "on this evidence; if it does not contain the answer, say so."},
      {"inputSchema",
       {{"type", "object"},
        {"properties",
         {{"question",
           {{"type", "string"},
            {"description", "The user's question, word for word"}}}}},
        {"required", {"question"}}}},
      {"annotations", {{"readOnlyHint", true}, {"openWorldHint", false}}}};
}

json error_response(const json &id, int code, const std::string &message) {
  return {{"jsonrpc", "2.0"},
          {"id", id},
          {"error", {{"code", code}, {"message", message}}}};
}

} // namespace

std::string cli_words(const std::string &text) {
  std::string cleaned = text;
  for (char &c : cleaned) {
    if (c == '\0' || std::strchr(";#\"|{}\\\n\r", c)) {
      c = ' ';
    }
  }
  std::istringstream words(cleaned);
  std::string word, out;
  while (words >> word) {
    word.erase(0, word.find_first_not_of('-'));
    if (!word.empty()) {
      out += (out.empty() ? "" : " ") + word;
    }
  }
  return out;
}

Server::Server(sml::Agent *agent, Config config, std::istream &in,
               std::ostream &out)
    : agent(agent), config(config), in(in), out(out) {}

bool Server::read(json &message) {
  if (!pending.empty()) {
    message = pending.front();
    pending.pop_front();
    return true;
  }
  std::string line;
  while (std::getline(in, line)) {
    if (trim(line).empty()) {
      continue;
    }
    message = json::parse(line, nullptr, false);
    if (message.is_discarded()) {
      send(error_response(nullptr, -32700, "Parse error"));
      continue;
    }
    return true;
  }
  return false;
}

void Server::send(const json &message) {
  out << message.dump(-1, ' ', false, json::error_handler_t::replace) << "\n"
      << std::flush;
}

void Server::run() {
  json message;
  while (read(message)) {
    handle(message);
  }
}

void Server::handle(const json &message) {
  if (!message.is_object() || !message.contains("method")) {
    return; /* a response nobody waits for */
  }
  if (!message.contains("id")) {
    return; /* notifications: initialized, cancelled */
  }
  const json &id = message["id"];
  try {
    json params = message.value("params", json::object());
    send({{"jsonrpc", "2.0"},
          {"id", id},
          {"result", call(message["method"].get<std::string>(), params)}});
  } catch (const RpcError &e) {
    send(error_response(id, e.code, e.what()));
  } catch (const std::exception &e) {
    send(error_response(id, -32603, e.what()));
  }
}

json Server::call(const std::string &method, const json &params) {
  if (method == "initialize") {
    json caps = params.value("capabilities", json::object());
    can_sample = caps.contains("sampling");
    std::string version = params.value("protocolVersion", "");
    if (std::find(std::begin(PROTOCOL_VERSIONS), std::end(PROTOCOL_VERSIONS),
                  version) == std::end(PROTOCOL_VERSIONS)) {
      version = PROTOCOL_VERSIONS[0];
    }
    return {{"protocolVersion", version},
            {"capabilities", {{"tools", {{"listChanged", false}}}}},
            {"serverInfo",
             {{"name", "soar-mcp"},
              {"version", agent->GetKernel()->GetSoarKernelVersion()}}},
            {"instructions",
             "Use ask_agent for every question about the Soar agent. Pass "
             "the user's question word for word, and answer only from the "
             "working memory elements it returns."}};
  }
  if (method == "ping") {
    return json::object();
  }
  if (method == "tools/list") {
    return {{"tools", json::array({tool_definition()})}};
  }
  if (method == "tools/call") {
    if (params.value("name", "") != "ask_agent") {
      throw RpcError(-32602, "Unknown tool: " + params.value("name", ""));
    }
    json args = params.value("arguments", json::object());
    if (!args.contains("question") || !args["question"].is_string()) {
      throw RpcError(-32602, "ask_agent needs the argument 'question'.");
    }
    try {
      json result = ask(args["question"].get<std::string>());
      return {{"content",
               json::array({{{"type", "text"}, {"text", result.dump(1)}}})},
              {"structuredContent", result},
              {"isError", false}};
    } catch (const std::exception &e) {
      return {
          {"content", json::array({{{"type", "text"}, {"text", e.what()}}})},
          {"isError", true}};
    }
  }
  throw RpcError(-32601, "Method not found: " + method);
}

json Server::request(const std::string &method, const json &params) {
  int64_t id = next_id++;
  send(
      {{"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", params}});
  std::string line;
  while (std::getline(in, line)) {
    if (trim(line).empty()) {
      continue;
    }
    json message = json::parse(line, nullptr, false);
    if (message.is_discarded() || !message.is_object()) {
      send(error_response(nullptr, -32700, "Parse error"));
      continue;
    }
    if (message.contains("method")) {
      if (message["method"] == "ping" && message.contains("id")) {
        send({{"jsonrpc", "2.0"},
              {"id", message["id"]},
              {"result", json::object()}});
      } else if (message.contains("id")) {
        pending.push_back(message); /* answered after the current request */
      }
      continue;
    }
    if (message.value("id", json()) == json(id)) {
      if (message.contains("error")) {
        throw std::runtime_error("The client could not answer " + method +
                                 ": " + message["error"].dump());
      }
      return message.value("result", json::object());
    }
  }
  throw std::runtime_error("The input ended while waiting for " + method + ".");
}

std::string Server::translate(const std::string &question,
                              const std::string &language) {
  json params = {
      {"messages",
       json::array(
           {{{"role", "user"},
             {"content",
              {{"type", "text"},
               {"text",
                "Translate this question from " + language_name(language) +
                    " into " + language_name(config.datamap_language) +
                    ". Reply with the translation only.\n\n" + question}}}}})},
      {"systemPrompt", "You translate questions for a database lookup. Keep "
                       "every name and number. Reply with the translation "
                       "only."},
      {"temperature", 0},
      {"maxTokens", 200}};
  json result = request("sampling/createMessage", params);
  if (!result.contains("content") ||
      result["content"].value("type", "") != "text") {
    throw std::runtime_error("The translation came back without text.");
  }
  return trim(result["content"].value("text", ""));
}

json Server::ask(const std::string &question) {
  std::string language = soar::explain::detect_language(question);
  std::string question_en = question;
  bool translated = false;
  if (config.translate && language != config.datamap_language && can_sample) {
    question_en = translate(question, language);
    translated = true;
  }

  std::ostringstream cmd;
  cmd << "explain question --json";
  if (config.threshold >= 0) {
    cmd << " --threshold " << config.threshold;
  }
  cmd << " --scope " << (config.all_states ? "all" : "top") << " --linker "
      << config.linker << " --span " << config.span_words;
  if (config.top_k > 0) {
    cmd << " --top-k " << config.top_k;
  }
  if (!config.model_dir.empty()) {
    cmd << " --model {" << config.model_dir << "}";
  }
  if (translated) {
    cmd << " --language " << config.datamap_language;
  }
  cmd << " " << cli_words(question_en);
  std::string output = agent->ExecuteCommandLine(cmd.str().c_str());
  if (!agent->GetLastCommandLineResult()) {
    throw std::runtime_error("explain question failed: " + output);
  }
  json retrieval = json::parse(output, nullptr, false);
  if (retrieval.is_discarded()) {
    throw std::runtime_error("explain question returned no JSON: " + output);
  }
  return {{"question", question},
          {"language", language},
          {"translated", translated},
          {"question_en", question_en},
          {"concepts", retrieval["concepts"]},
          {"mappings", retrieval["mappings"]},
          {"rule_mappings", retrieval["rule_mappings"]},
          {"smem_mappings", retrieval["smem_mappings"]},
          {"query", retrieval["query"]},
          {"decision_log", retrieval["decision_log"]},
          {"results", retrieval["results"]}};
}

} // namespace mcp
} // namespace soar
