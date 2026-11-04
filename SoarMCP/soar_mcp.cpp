/*************************************************************************
 * PLEASE SEE THE FILE "license.txt" (INCLUDED WITH THIS SOFTWARE PACKAGE)
 * FOR LICENSE AND COPYRIGHT INFORMATION.
 *************************************************************************/

/* soar-mcp: an MCP server (stdio) that answers questions about a Soar agent.
   It either connects to a running kernel, e.g. the one soar_ros hosts, or
   starts its own kernel and loads a snapshot into it. All diagnostics go to
   stderr; stdout carries only MCP messages. */

#include "mcp_server.h"

#include "sml_Client.h"

#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

namespace {

const char *const USAGE =
    "Usage: soar-mcp (--connect <host:port> [--agent <name>] | --snapshot "
    "<dir>)\n"
    "                [--datamap <file.vsa.json>] [--datamap-language en]\n"
    "                [--bridge none|translate]\n"
    "                [--threshold 0.7] [--top-k n] [--scope top|all]\n"
    "                [--linker lexical|embedding] [--model <dir>] [--span 3]\n"
    "\n"
    "  --connect     use the agent of a running kernel (soar -l, soar_ros)\n"
    "  --snapshot    start a kernel and load this Soar snapshot (needs "
    "--datamap)\n"
    "  --datamap     store this .vsa.json in the agent (SML set_datamap)\n"
    "  --bridge      translate questions into the datamap language via MCP "
    "sampling\n"
    "  --linker      lexical: character trigrams of the content words "
    "(English, German);\n"
    "                embedding: sentence embeddings of word spans, any language "
    "the model\n"
    "                knows (needs --model or SOAR_EMBEDDING_MODEL and a build "
    "with ONNX Runtime)\n"
    "  --model       directory with the bge-m3 model.onnx and tokenizer.json\n";

bool read_file(const std::string &path, std::string &contents) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return false;
  }
  std::ostringstream s;
  s << in.rdbuf();
  contents = s.str();
  return true;
}

int fail(const std::string &message) {
  std::cerr << "soar-mcp: " << message << "\n";
  return 1;
}

} // namespace

int main(int argc, char **argv) {
  std::string connect, agent_name, snapshot, datamap_file;
  soar::mcp::Config config;
  for (int i = 1; i < argc; i++) {
    std::string a = argv[i];
    auto value = [&](std::string &dest) {
      if (i + 1 >= argc) {
        return false;
      }
      dest = argv[++i];
      return true;
    };
    std::string v;
    bool ok = true;
    if (a == "--connect") {
      ok = value(connect);
    } else if (a == "--agent") {
      ok = value(agent_name);
    } else if (a == "--snapshot") {
      ok = value(snapshot);
    } else if (a == "--datamap") {
      ok = value(datamap_file);
    } else if (a == "--datamap-language") {
      ok = value(config.datamap_language);
    } else if (a == "--bridge" && value(v)) {
      ok = v == "none" || v == "translate";
      config.translate = v == "translate";
    } else if (a == "--threshold" && value(v)) {
      config.threshold = std::stod(v);
    } else if (a == "--top-k" && value(v)) {
      config.top_k = std::stoi(v);
    } else if (a == "--linker" && value(v)) {
      ok = v == "lexical" || v == "embedding";
      config.linker = v;
    } else if (a == "--model" && value(v)) {
      config.model_dir = v;
    } else if (a == "--span" && value(v)) {
      config.span_words = std::stoi(v);
    } else if (a == "--scope" && value(v)) {
      ok = v == "top" || v == "all";
      config.all_states = v == "all";
    } else if (a == "--help" || a == "-h") {
      std::cout << USAGE;
      return 0;
    } else {
      ok = false;
    }
    if (!ok) {
      std::cerr << USAGE;
      return fail("invalid argument '" + a + "'");
    }
  }
  if (connect.empty() == snapshot.empty()) {
    std::cerr << USAGE;
    return fail("give either --connect or --snapshot");
  }

  std::string datamap;
  if (!datamap_file.empty() && !read_file(datamap_file, datamap)) {
    return fail("cannot read " + datamap_file);
  }
  if (!snapshot.empty() && datamap.empty()) {
    return fail("--snapshot needs --datamap");
  }

  sml::Kernel *kernel = nullptr;
  sml::Agent *agent = nullptr;
  if (!connect.empty()) {
    size_t colon = connect.rfind(':');
    std::string host =
        colon == std::string::npos ? connect : connect.substr(0, colon);
    int port = colon == std::string::npos
                   ? sml::Kernel::kDefaultSMLPort
                   : std::stoi(connect.substr(colon + 1));
    kernel = sml::Kernel::CreateRemoteConnection(true, host.c_str(), port);
    if (kernel->HadError()) {
      return fail(std::string("cannot connect to ") + connect + ": " +
                  kernel->GetLastErrorDescription());
    }
    agent = agent_name.empty() ? kernel->GetAgentByIndex(0)
                               : kernel->GetAgent(agent_name.c_str());
    if (!agent) {
      return fail("the kernel has no agent " + agent_name);
    }
  } else {
    /* no listener: a robot kernel on the same machine keeps its port */
    kernel = sml::Kernel::CreateKernelInCurrentThread(
        false, sml::Kernel::kSuppressListener);
    agent = kernel->CreateAgent("soar");
    agent->ExecuteCommandLine("output console off");
    std::string out =
        agent->ExecuteCommandLine(("snapshot load {" + snapshot + "}").c_str());
    if (!agent->GetLastCommandLineResult()) {
      return fail("snapshot load failed: " + out);
    }
  }
  if (!datamap.empty() && !agent->SetDatamap(datamap.c_str())) {
    return fail("cannot store the datamap in the agent");
  }

  std::cerr << "soar-mcp: serving agent '" << agent->GetAgentName()
            << "' on stdio\n";
  soar::mcp::Server server(agent, config, std::cin, std::cout);
  server.run();

  kernel->Shutdown();
  delete kernel;
  return 0;
}
