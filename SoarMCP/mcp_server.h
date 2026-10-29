/*************************************************************************
 * PLEASE SEE THE FILE "license.txt" (INCLUDED WITH THIS SOFTWARE PACKAGE)
 * FOR LICENSE AND COPYRIGHT INFORMATION.
 *************************************************************************/

/*************************************************************************
 *
 *  file:  mcp_server.h
 *
 * =======================================================================
 *  A Model Context Protocol server for one Soar agent, over stdio
 *  (newline-delimited JSON-RPC 2.0).
 *
 *  The read-only tool ask_agent answers a question about the agent with
 *  working memory elements:
 *    1. detect the question's language; if it differs from the datamap's
 *       and the translate bridge is on, ask the client's LLM for a
 *       translation (MCP sampling);
 *    2. run 'explain question --json' in the kernel: question words ->
 *       datamap terms -> WMEs, each with its alignment score p;
 *    3. classify the question and compute its risk, criticality times the
 *       matching uncertainty 1 - p (worst case and average);
 *    4. above the risk threshold, let the user confirm or pick the datamap
 *       path (MCP elicitation) before the WMEs are returned.
 *  Steps 1 and 4 only happen when the client offers the capability.
 * =======================================================================
 */

#ifndef SOAR_MCP_SERVER_H
#define SOAR_MCP_SERVER_H

#include "question_classifier.h"

#include <nlohmann/json.hpp>

#include <deque>
#include <istream>
#include <ostream>
#include <string>

namespace sml {
class Agent;
}

namespace soar {
namespace mcp {

struct Config {
  std::string datamap_language = "en";
  bool translate = false;      /* language bridge: translate first */
  double risk_threshold = 0.5; /* ask the user above this worst-case risk */
  double threshold = 0.7;      /* alignment threshold of the matcher */
  int top_k = 0; /* 0: the linker's default */
  bool all_states = false;
  std::string linker = "lexical"; /* or "embedding" (needs model_dir) */
  std::string model_dir;
  int span_words = 3;
};

/* Free text as command-line words: no Soar tokenizer specials, no leading
   dashes (they would be read as options) */
std::string cli_words(const std::string &text);

class Server {
public:
  /* classifier may be null: then the category is unknown and the
     criticality 1 */
  Server(sml::Agent *agent, const QuestionClassifier *classifier, Config config,
         std::istream &in, std::ostream &out);

  /* Serves until the input ends */
  void run();

  /* The work of the ask_agent tool */
  nlohmann::json ask(const std::string &question);

private:
  bool read(nlohmann::json &message);
  void send(const nlohmann::json &message);
  void handle(const nlohmann::json &message);
  nlohmann::json call(const std::string &method, const nlohmann::json &params);
  /* Server-to-client request; waits for its response */
  nlohmann::json request(const std::string &method,
                         const nlohmann::json &params);

  std::string translate(const std::string &question,
                        const std::string &language);
  nlohmann::json confirm(const nlohmann::json &retrieval, double risk);

  sml::Agent *agent;
  const QuestionClassifier *classifier;
  Config config;
  std::istream &in;
  std::ostream &out;
  std::deque<nlohmann::json> pending; /* requests read while waiting */
  int64_t next_id = 1;
  bool can_sample = false;
  bool can_elicit = false;
};

} // namespace mcp
} // namespace soar

#endif
