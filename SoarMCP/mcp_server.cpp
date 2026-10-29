/*************************************************************************
 * PLEASE SEE THE FILE "license.txt" (INCLUDED WITH THIS SOFTWARE PACKAGE)
 * FOR LICENSE AND COPYRIGHT INFORMATION.
 *************************************************************************/

#include "mcp_server.h"

#include "sml_Client.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <sstream>
#include <stdexcept>
#include <tuple>

namespace soar {
namespace mcp {

namespace {

using json = nlohmann::json;

const char *const PROTOCOL_VERSIONS[] = {"2025-06-18", "2025-03-26",
                                         "2024-11-05"};
const char *const NONE_OF_THESE = "none of these";

struct RpcError : std::runtime_error {
  int code;
  RpcError(int code, const std::string &message)
      : std::runtime_error(message), code(code) {}
};

double round4(double x) { return std::round(x * 10000.0) / 10000.0; }

std::string trim(const std::string &s) {
  size_t b = s.find_first_not_of(" \t\r\n");
  size_t e = s.find_last_not_of(" \t\r\n");
  return b == std::string::npos ? "" : s.substr(b, e - b + 1);
}

std::string language_name(const std::string &code) {
  return code == "en" ? "English" : code == "de" ? "German" : code;
}

std::string path_label(const json &query_path) {
  std::string label;
  for (const auto &a : query_path["path"]) {
    label += (label.empty() ? "" : ".") + a.get<std::string>();
  }
  if (!query_path["value"].is_null()) {
    label += " = " + query_path["value"].get<std::string>();
  }
  return label;
}

json tool_definition() {
  return {
      {"name", "ask_agent"},
      {"title", "Ask the Soar agent"},
      {"description",
       "Answers a question about the Soar agent's current state from its "
       "working memory, its decision log and its rules. Pass the user's "
       "question word for word; do not rephrase or translate it. Returns the "
       "datamap terms and rule names the question matched, a risk score, and "
       "the evidence: WMEs along the matched paths, decisions, candidates, "
       "preferences, rules and firing counts of the operators it names, and "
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

Server::Server(sml::Agent *agent, const QuestionClassifier *classifier,
               Config config, std::istream &in, std::ostream &out)
    : agent(agent), classifier(classifier), config(config), in(in), out(out) {}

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
    can_elicit = caps.contains("elicitation");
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

json Server::confirm(const json &retrieval, double risk) {
  json options = json::array();
  for (const auto &q : retrieval["query"]) {
    options.push_back(path_label(q));
  }
  options.push_back(NONE_OF_THESE);
  std::ostringstream message;
  message << "The question \"" << retrieval["question"].get<std::string>()
          << "\" matched these parts of the agent's memory, with a risk of "
          << risk << ". Which one did you mean?";
  json params = {{"message", message.str()},
                 {"requestedSchema",
                  {{"type", "object"},
                   {"properties",
                    {{"path",
                      {{"type", "string"},
                       {"title", "Datamap path"},
                       {"enum", options}}}}},
                   {"required", {"path"}}}}};
  json answer = request("elicitation/create", params);

  json elicitation = {{"action", answer.value("action", "cancel")}};
  json chosen_path = nullptr;
  if (elicitation["action"] == "accept" && answer.contains("content") &&
      answer["content"].contains("path")) {
    std::string chosen = answer["content"]["path"].get<std::string>();
    elicitation["path"] = chosen;
    for (const auto &q : retrieval["query"]) {
      if (path_label(q) == chosen) {
        chosen_path = q["path"];
      }
    }
  }
  /* The question is about the chosen path: other path WMEs and their
     provenance go. Declined, cancelled or none of these: no path WMEs.
     Operator, rule and context evidence does not depend on the choice. */
  json results = json::array();
  for (const auto &r : retrieval["results"]) {
    bool on_path = r["via"] == "path" || r["via"] == "provenance";
    if (!on_path ||
        (!chosen_path.is_null() && r.value("path", json()) == chosen_path)) {
      results.push_back(r);
    }
  }
  json confirmed = retrieval;
  confirmed["results"] = results;
  confirmed["elicitation"] = elicitation;
  return confirmed;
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
  cmd << "explain question --json --threshold " << config.threshold
      << " --scope " << (config.all_states ? "all" : "top") << " --linker "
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
  retrieval["question"] = question;

  std::string category;
  double confidence = 0.0;
  if (classifier && !classifier->empty()) {
    std::tie(category, confidence) = classifier->classify(question_en);
  }
  double criticality = classifier ? classifier->criticality(category) : 1.0;

  /* risk grows with the criticality and the matching uncertainty 1 - p */
  double worst = criticality;
  double average = criticality;
  if (!retrieval["mappings"].empty()) {
    double min_score = 1.0;
    double sum = 0.0;
    for (const auto &m : retrieval["mappings"]) {
      min_score = std::min(min_score, m["score"].get<double>());
      sum += m["score"].get<double>();
    }
    worst = criticality * (1.0 - min_score);
    average = criticality * (1.0 - sum / retrieval["mappings"].size());
  }
  worst = round4(worst);
  average = round4(average);

  json elicitation = nullptr;
  if (can_elicit && worst >= config.risk_threshold &&
      !retrieval["query"].empty()) {
    retrieval = confirm(retrieval, worst);
    elicitation = retrieval["elicitation"];
  }

  return {{"question", question},
          {"language", language},
          {"translated", translated},
          {"question_en", question_en},
          {"concepts", retrieval["concepts"]},
          {"category", category.empty() ? json(nullptr) : json(category)},
          {"category_confidence", round4(confidence)},
          {"criticality", round4(criticality)},
          {"risk", {{"worst", worst}, {"average", average}}},
          {"mappings", retrieval["mappings"]},
          {"rule_mappings", retrieval["rule_mappings"]},
          {"query", retrieval["query"]},
          {"decision_log", retrieval["decision_log"]},
          {"results", retrieval["results"]},
          {"elicitation", elicitation}};
}

} // namespace mcp
} // namespace soar
