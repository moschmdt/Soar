/////////////////////////////////////////////////////////////////
// explain command file.
//
// Author: Mazin Assanie
// Date  : 2015
//
/////////////////////////////////////////////////////////////////

#include "portability.h"

#include "cli_CommandLineInterface.h"
#include "cli_Commands.h"

#include "sml_AgentSML.h"
#include "sml_KernelSML.h"
#include "sml_Names.h"
#include "sml_Utils.h"

#include "agent.h"
#include "condition.h"
#include "datamap_text.h"
#include "explain_question.h"
#include "explanation_memory.h"
#include "misc.h"
#include "operator_explanation.h"
#include "output_manager.h"

#include <fstream>
#include <sstream>
#include <string>

using namespace cli;
using namespace sml;

bool is_explain_id(const std::string *pStringParameter) { return false; }

namespace {

/* Reads a VisualSoar project file and checks that it holds a datamap */
bool read_datamap(const std::string &path, std::string &contents, size_t &items,
                  std::string &error) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    error = "Cannot read the datamap file '" + path + "'.";
    return false;
  }
  std::ostringstream s;
  s << in.rdbuf();
  soar::explain::Datamap datamap;
  if (!datamap.parse(s.str(), soar::explain::Options().max_depth, error)) {
    error = "'" + path + "' is not a VisualSoar datamap: " + error;
    return false;
  }
  contents = s.str();
  items = datamap.items.size();
  return true;
}

} // namespace

bool CommandLineInterface::DoLoadDatamap(const std::string &path) {
  std::string contents, error;
  size_t items = 0;
  if (!read_datamap(path, contents, items, error)) {
    return SetError(error);
  }
  m_pAgentSML->SetDatamapJSON(contents);
  agent *thisAgent = m_pAgentSML->GetSoarAgent();
  thisAgent->outputManager->printa_sf(
      thisAgent, "Datamap loaded: %u attribute paths from %s\n",
      static_cast<uint64_t>(items), path.c_str());
  return true;
}

bool CommandLineInterface::DoExplainDatamap(bool json) {
  const std::string &datamap = m_pAgentSML->GetDatamapJSON();
  if (datamap.empty()) {
    return SetError("No datamap is stored for this agent. Load its .vsa.json "
                    "with 'load datamap <file>' or the SML command "
                    "set_datamap.");
  }
  std::string text = soar::explain::datamap_text(datamap);
  if (text.empty()) {
    return SetError("The datamap stored for this agent is not a VisualSoar "
                    "datamap.");
  }
  std::string output =
      json ? soar::explain::datamap_entries(datamap).dump(
                 -1, ' ', false, nlohmann::json::error_handler_t::replace)
           : text;
  agent *thisAgent = m_pAgentSML->GetSoarAgent();
  thisAgent->outputManager->printa_sf(thisAgent, "%s", output.c_str());
  return true;
}

bool CommandLineInterface::DoExplainQuestion(const std::string &question,
                                             const std::string &datamapFile,
                                             double threshold, int topK,
                                             bool allStates, bool wmOnly,
                                             const std::string &modelDir,
                                             bool json) {
  agent *thisAgent = m_pAgentSML->GetSoarAgent();

  /* A datamap file given here replaces the stored one for later questions */
  if (!datamapFile.empty()) {
    std::string contents, error;
    size_t items = 0;
    if (!read_datamap(datamapFile, contents, items, error)) {
      return SetError(error);
    }
    m_pAgentSML->SetDatamapJSON(contents);
  }
  const std::string &datamap = m_pAgentSML->GetDatamapJSON();
  if (datamap.empty()) {
    return SetError("No datamap is stored for this agent. Load its .vsa.json "
                    "with 'load datamap <file>' or the SML command "
                    "set_datamap, or pass --datamap <file>.");
  }

  soar::explain::Options options;
  options.threshold = threshold;
  options.top_k = topK;
  options.all_states = allStates;
  options.wm_only = wmOnly;
  options.model_dir = modelDir;
  nlohmann::json result =
      soar::explain::retrieve(thisAgent, question, datamap, options);
  if (result.contains("error")) {
    return SetError(result["error"].get<std::string>());
  }

  std::string output =
      json ? result.dump() : soar::explain::format_retrieval(result);
  thisAgent->outputManager->printa_sf(thisAgent, "%s", output.c_str());
  return true;
}

bool CommandLineInterface::DoExplainOperator(const std::string &name, bool json,
                                             int64_t last, int64_t start,
                                             int64_t stop) {
  agent *thisAgent = m_pAgentSML->GetSoarAgent();
  OperatorDecisionWindow window;
  if (last >= 0) { /* a given --last counts decisions only, of any size */
    window.last = last;
    window.max_chars = 0;
  }
  window.start = start;
  window.stop = stop;
  if (json) {
    thisAgent->operatorExplainer->print_decisions_json(thisAgent, name, window);
  } else {
    thisAgent->operatorExplainer->print_decisions(thisAgent, name, window);
  }
  return true;
}

bool CommandLineInterface::DoExplain(const std::string *pArg1,
                                     const std::string *pArg2, bool json) {

  agent *thisAgent = m_pAgentSML->GetSoarAgent();
  std::ostringstream tempStringStream;

  if (!pArg1) {
    thisAgent->explanationMemory->print_explain_summary();
    return true;
  } else {
    /* Operator explanation sub-commands */
    if (*pArg1 == "track-operator") {
      if (!pArg2) {
        thisAgent->operatorExplainer->list_tracked(thisAgent);
      } else {
        thisAgent->operatorExplainer->track_operator(*pArg2);
      }
      return true;
    } else if (*pArg1 == "untrack-operator") {
      if (!pArg2) {
        return SetError("Please specify the operator name to untrack.");
      }
      thisAgent->operatorExplainer->untrack_operator(*pArg2);
      return true;
    } else if (*pArg1 == "operator") {
      if (!pArg2) {
        return SetError("Please specify the operator name to explain. Usage: "
                        "explain operator <name> [-j|--json] [--last <n>] "
                        "[--start <cycle>] [--stop <cycle>]");
      }
      return DoExplainOperator(*pArg2, json, -1, -1, -1);
    }

    /* Single command argument */
    soar_module::param *my_param =
        thisAgent->explanationMemory->settings->get(pArg1->c_str());
    if (!my_param) {
      if (!thisAgent->explanationMemory->explain_chunk(pArg1)) {
        return SetError("Invalid explain sub-command.  Use 'explain ?' to see "
                        "a list of valid sub-commands and settings.");
      }
    } else if (my_param == thisAgent->explanationMemory->settings->all) {
      if (!pArg2) {
        thisAgent->outputManager->printa_sf(
            thisAgent,
            "The explainer is%scurrently recording all rules formed.\n",
            thisAgent->explanationMemory->is_all_enabled() ? " " : " not ");

      } else {
        if (!my_param->validate_string(pArg2->c_str()) ||
            (!my_param->set_string(pArg2->c_str()))) {
          return SetError(
              "Invalid argument for explain command. Use 'explain ?' to see a "
              "list of valid sub-commands and settings.");
        }
        if (thisAgent->explanationMemory->settings->all->get_value()) {
          thisAgent->explanationMemory->set_all_enabled(true);
          thisAgent->outputManager->printa_sf(
              thisAgent, "Will monitor all chunks created.\n");
        } else {
          thisAgent->explanationMemory->set_all_enabled(false);
          thisAgent->outputManager->printa_sf(
              thisAgent, "Will only monitor specific chunks.\n");
        }
      }
      return true;
    } else if (my_param ==
               thisAgent->explanationMemory->settings->include_justifications) {
      if (!pArg2) {
        thisAgent->outputManager->printa_sf(
            thisAgent,
            "The explainer is%scurrently recording justifications created.\n",
            thisAgent->explanationMemory->isRecordingJustifications()
                ? " "
                : " not ");

      } else {
        if (!my_param->validate_string(pArg2->c_str()) ||
            (!my_param->set_string(pArg2->c_str()))) {
          return SetError(
              "Invalid argument for explain command. Use 'explain ?' to see a "
              "list of valid sub-commands and settings.");
        }
        if (thisAgent->explanationMemory->settings->include_justifications
                ->get_value()) {
          thisAgent->explanationMemory->set_justifications_enabled(true);
          thisAgent->outputManager->printa_sf(
              thisAgent, "Will record justifications created.\n");
        } else {
          thisAgent->explanationMemory->set_justifications_enabled(false);
          thisAgent->outputManager->printa_sf(
              thisAgent, "Will not record justifications created.\n");
        }
      }
      return true;
    } else if (my_param == thisAgent->explanationMemory->settings
                               ->only_print_chunk_identities) {
      if (!pArg2) {
        thisAgent->outputManager->printa_sf(
            thisAgent,
            "The explainer is currently showing identity analysis %s.\n",
            thisAgent->explanationMemory->settings->only_print_chunk_identities
                    ->get_value()
                ? "only for identities that appear in the chunk"
                : "for all identities involved in problem-solving");

      } else {
        if (!my_param->validate_string(pArg2->c_str()) ||
            (!my_param->set_string(pArg2->c_str()))) {
          return SetError(
              "Invalid argument for explain command. Use 'explain ?' to see a "
              "list of valid sub-commands and settings.");
        }
        if (thisAgent->explanationMemory->settings->only_print_chunk_identities
                ->get_value()) {
          thisAgent->explanationMemory->set_justifications_enabled(true);
          thisAgent->outputManager->printa_sf(
              thisAgent,
              "Will only print identities that appear in the chunk.\n");
        } else {
          thisAgent->explanationMemory->set_justifications_enabled(false);
          thisAgent->outputManager->printa_sf(
              thisAgent,
              "Will print all identities involved in problem-solving.\n");
        }
      }
      return true;
    } else if (my_param ==
               thisAgent->explanationMemory->settings->list_chunks) {
      thisAgent->explanationMemory->list_rules_of_type(true);
      return true;
    } else if (my_param ==
               thisAgent->explanationMemory->settings->list_justifications) {
      thisAgent->explanationMemory->list_rules_of_type(false);
      return true;
    } else if (my_param ==
               thisAgent->explanationMemory->settings->record_chunk) {
      if (!pArg2) {
        thisAgent->explanationMemory->list_watched_rules();
        return true;
      } else {
        return thisAgent->explanationMemory->watch_rule(pArg2);
      }
    } else if (my_param ==
               thisAgent->explanationMemory->settings->explain_chunk) {
      if (!pArg2) {
        return SetError("Please specify the chunk using either the chunk's "
                        "name or its ID.");
      } else {
        return thisAgent->explanationMemory->explain_chunk(pArg2);
      }
    } else if (my_param ==
               thisAgent->explanationMemory->settings->explain_instantiation) {
      if (!thisAgent->explanationMemory->current_discussed_chunk_exists()) {
        return SetError(
            "Please first specify the chunk you want to discuss with the "
            "command 'explain chunk [chunk-name | chunk ID]'.");
      }
      if (!pArg2) {
        return SetError(
            "Please specify the instantiation id that you'd like explained.");
      } else {
        return thisAgent->explanationMemory->explain_instantiation(pArg2);
      }
    } else if (my_param ==
               thisAgent->explanationMemory->settings->explain_contributors) {
      if (!thisAgent->explanationMemory->current_discussed_chunk_exists()) {
        return SetError(
            "Please first specify the chunk you want to discuss with the "
            "command 'explain chunk [chunk-name | chunk ID]'.");
      }
    } else if (my_param ==
               thisAgent->explanationMemory->settings->explanation_trace) {
      if (!thisAgent->explanationMemory->current_discussed_chunk_exists()) {
        return SetError(
            "Please first specify the chunk you want to discuss with the "
            "command 'explain chunk [chunk-name | chunk ID]'.");
      }
      thisAgent->explanationMemory->switch_to_explanation_trace(true);
      return true;
    } else if (my_param == thisAgent->explanationMemory->settings->wm_trace) {
      if (!thisAgent->explanationMemory->current_discussed_chunk_exists()) {
        return SetError(
            "Please first specify the chunk you want to discuss with the "
            "command 'explain chunk [chunk-name | chunk ID]'.");
      }
      thisAgent->explanationMemory->switch_to_explanation_trace(false);
      return true;
    } else if (my_param == thisAgent->explanationMemory->settings->formation) {
      if (!thisAgent->explanationMemory->current_discussed_chunk_exists()) {
        return SetError(
            "Please first specify the chunk you want to discuss with the "
            "command 'explain chunk [chunk-name | chunk ID]'.");
      }
      thisAgent->explanationMemory->print_formation_explanation();
      return true;
    } else if (my_param ==
               thisAgent->explanationMemory->settings->constraint_analysis) {
      if (!thisAgent->explanationMemory->current_discussed_chunk_exists()) {
        return SetError(
            "Please first specify the chunk you want to discuss with the "
            "command 'explain chunk [chunk-name | chunk ID]'.");
      }
      thisAgent->explanationMemory->print_constraints_enforced();
      return true;
    } else if (my_param ==
               thisAgent->explanationMemory->settings->identity_analysis) {
      if (!thisAgent->explanationMemory->current_discussed_chunk_exists()) {
        return SetError(
            "Please first specify the chunk you want to discuss with the "
            "command 'explain chunk [chunk-name | chunk ID]'.");
      }
      thisAgent->explanationMemory->print_identity_set_explanation();
      return true;

    } else if (my_param == thisAgent->explanationMemory->settings->stats) {
      if (!thisAgent->explanationMemory->current_discussed_chunk_exists()) {
        return SetError(
            "Please first specify the chunk you want to discuss with the "
            "command 'explain chunk [chunk-name | chunk ID]'.");
      }
      thisAgent->explanationMemory->print_chunk_stats(
          thisAgent->explanationMemory->get_current_discussed_chunk());
      return true;

    } else if ((my_param == thisAgent->explanationMemory->settings->help_cmd) ||
               (my_param ==
                thisAgent->explanationMemory->settings->qhelp_cmd)) {
      thisAgent->explanationMemory->settings->print_explanation_settings(
          thisAgent);
      return true;
    } else {
      /* Done with dummy command parameters.  Remaining parameters are all
       * settings*/
      if (!pArg2) {
        tempStringStream << my_param->get_name() << " is";
        PrintCLIMessage_Item(tempStringStream.str().c_str(), my_param, 0);
        return true;
      } else {
        if (!my_param->validate_string(pArg2->c_str())) {
          return SetError(
              "Invalid argument for explain command. Use 'explain ?' to see a "
              "list of valid sub-commands and settings.");
        }

        bool result = my_param->set_string(pArg2->c_str());

        if (!result) {
          return SetError("The explain parameter could not be changed.");
        } else {
          tempStringStream << my_param->get_name() << " is now "
                           << pArg2->c_str();
          PrintCLIMessage(&tempStringStream);
        }
        return result;
      }
    }
  }
  return false;
}
