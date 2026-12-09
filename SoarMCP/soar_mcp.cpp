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
    "                [--datamap <file.vsa.json>] [--model <dir>]\n"
    "                [--threshold x] [--top-k n] [--scope top|all]\n"
    "       soar-mcp --render-datamap <file.vsa.json>\n"
    "       soar-mcp --datamap-entries <file.vsa.json>\n"
    "\n"
    "  --connect     use the agent of a running kernel (soar -l, soar_ros)\n"
    "  --snapshot    start a kernel and load this Soar snapshot, with the "
    "datamap\n"
    "                it saved (needs --datamap if it has none)\n"
    "  --datamap     store this .vsa.json in the agent (SML set_datamap), in "
    "place of\n"
    "                the snapshot's\n"
    "  --model       directory with the bge-m3 model.onnx and tokenizer.json;\n"
    "                without it, the kernel's SOAR_EMBEDDING_MODEL. The kernel "
    "needs a build\n"
    "                with ONNX Runtime\n"
    "  --render-datamap  print the datamap as a connecting client gets it in\n"
    "                the instructions, and exit; needs no kernel\n"
    "  --datamap-entries  print each line of that text as a JSON entry\n"
    "                (state, path, type), and exit; needs no kernel\n";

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
  std::string connect, agent_name, snapshot, datamap_file, render_file,
      entries_file;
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
    } else if (a == "--render-datamap") {
      ok = value(render_file);
    } else if (a == "--datamap-entries") {
      ok = value(entries_file);
    } else if (a == "--threshold" && value(v)) {
      config.threshold = std::stod(v);
    } else if (a == "--top-k" && value(v)) {
      config.top_k = std::stoi(v);
    } else if (a == "--model" && value(v)) {
      config.model_dir = v;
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
  if (!entries_file.empty()) {
    std::string contents;
    if (!read_file(entries_file, contents)) {
      return fail("cannot read " + entries_file);
    }
    std::string entries = soar::mcp::datamap_entries(contents);
    if (entries.empty()) {
      return fail(entries_file + " holds no datamap");
    }
    std::cout << entries << "\n";
    return 0;
  }
  if (!render_file.empty()) {
    std::string contents;
    if (!read_file(render_file, contents)) {
      return fail("cannot read " + render_file);
    }
    std::string text = soar::mcp::datamap_context(contents);
    if (text.empty()) {
      return fail(render_file + " holds no datamap");
    }
    std::cout << text;
    return 0;
  }
  if (connect.empty() == snapshot.empty()) {
    std::cerr << USAGE;
    return fail("give either --connect or --snapshot");
  }

  std::string datamap;
  if (!datamap_file.empty() && !read_file(datamap_file, datamap)) {
    return fail("cannot read " + datamap_file);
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
  if (!snapshot.empty() && agent->GetDatamap().empty()) {
    return fail("the snapshot has no datamap: give one with --datamap");
  }

  std::cerr << "soar-mcp: serving agent '" << agent->GetAgentName()
            << "' on stdio\n";
  soar::mcp::Server server(agent, config, std::cin, std::cout);
  server.run();

  kernel->Shutdown();
  delete kernel;
  return 0;
}
