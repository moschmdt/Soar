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
 *  the evidence of 'explain question --json': the question, word for word
 *  and in any language the embedding model knows, is linked to the
 *  datamap, and the linked paths lead to working memory elements, each
 *  with the score p of its link. The question is never translated.
 * =======================================================================
 */

#ifndef SOAR_MCP_SERVER_H
#define SOAR_MCP_SERVER_H

#include <nlohmann/json.hpp>

#include <istream>
#include <ostream>
#include <string>

namespace sml {
class Agent;
}

namespace soar {
namespace mcp {

struct Config {
  double threshold = -1; /* minimum score of a link; below 0: the default */
  int top_k = 0;         /* datamap targets to link; 0: the default */
  bool all_states = false;
  std::string model_dir; /* empty: the kernel's SOAR_EMBEDDING_MODEL */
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

  sml::Agent *agent;
  Config config;
  std::istream &in;
  std::ostream &out;
};

} // namespace mcp
} // namespace soar

#endif
