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
 *       datamap terms -> WMEs, each with its alignment score p.
 *  Step 1 only happens when the client offers the capability.
 * =======================================================================
 */

#ifndef SOAR_MCP_SERVER_H
#define SOAR_MCP_SERVER_H

#include <nlohmann/json.hpp>

#include <cstdint>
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
  bool translate = false; /* language bridge: translate first */
  double threshold = -1; /* minimum score of a link; below 0: the linker's default */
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
  Server(sml::Agent *agent, Config config, std::istream &in, std::ostream &out);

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

  sml::Agent *agent;
  Config config;
  std::istream &in;
  std::ostream &out;
  std::deque<nlohmann::json> pending; /* requests read while waiting */
  int64_t next_id = 1;
  bool can_sample = false;
};

} // namespace mcp
} // namespace soar

#endif
