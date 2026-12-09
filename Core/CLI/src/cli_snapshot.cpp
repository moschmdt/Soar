#include "portability.h"

#include "cli_CommandLineInterface.h"
#include "cli_Commands.h"
#include "cli_snapshot.h"

#include "sml_AgentSML.h"

#include "agent.h"
#include "production.h"
#include "rete.h"
#include "snapshot.h"
#include "soarversion.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>

using namespace cli;
using namespace sml;

void do_print_for_production(agent* thisAgent, production* prod, bool intern, bool print_filename, bool full_prod);

namespace
{
bool read_manifest(const std::filesystem::path& dir, nlohmann::json& manifest, std::string& err)
{
    std::ifstream in(dir / soar::snapshot::MANIFEST_FILE);
    if (!in)
    {
        err = "'" + dir.string() + "' is not a snapshot directory (no " + soar::snapshot::MANIFEST_FILE + ").";
        return false;
    }
    try
    {
        in >> manifest;
    }
    catch (const std::exception& e)
    {
        err = std::string("Could not parse snapshot manifest: ") + e.what();
        return false;
    }
    if (manifest.value("format", "") != soar::snapshot::FORMAT_NAME)
    {
        err = "The directory does not contain a Soar snapshot.";
        return false;
    }
    if (manifest.value("version", 0) != soar::snapshot::FORMAT_VERSION)
    {
        err = "Unsupported snapshot format version " + std::to_string(manifest.value("version", 0)) + ".";
        return false;
    }
    return true;
}
}  // namespace

bool CommandLineInterface::DoSnapshot(const std::string& op, const std::string& directory, const std::string& smemPath, const std::string& epmemPath, bool dropChunkerState)
{
    agent* thisAgent = m_pAgentSML->GetSoarAgent();
    std::filesystem::path dir(directory);
    std::error_code ec;
    std::string err;

    if (op == "info")
    {
        nlohmann::json manifest;
        if (!read_manifest(dir, manifest, err))
        {
            return SetError(err);
        }
        PrintCLIMessage(manifest.dump(2).c_str());
        return true;
    }

    if (op == "save")
    {
        if (m_pAgentSML->GetRunState() == sml_RUNSTATE_RUNNING)
        {
            return SetError("Cannot save a snapshot while the agent is running.");
        }
        if (std::filesystem::exists(dir / soar::snapshot::MANIFEST_FILE, ec))
        {
            return SetError("'" + directory + "' already contains a snapshot. Remove it first.");
        }

        nlohmann::json manifest;
        manifest["format"] = soar::snapshot::FORMAT_NAME;
        manifest["version"] = soar::snapshot::FORMAT_VERSION;
        manifest["soar_version"] = VERSION_STRING();
        manifest["agent"] = thisAgent->name;
        manifest["decision_cycles"] = thisAgent->d_cycle_count;
        manifest["elaboration_cycles"] = thisAgent->e_cycle_count;
        manifest["settings"] = soar::snapshot::module_settings(thisAgent);

        /* Working memory first. It reads the agent without changing it and refuses agents that are in a
         * state a snapshot cannot represent, so nothing has been written yet when it does. */
        if (!soar::snapshot::save_working_memory(thisAgent, manifest["working_memory"], err, dropChunkerState))
        {
            return SetError("Cannot save working memory: " + err);
        }

        const bool directory_existed = std::filesystem::exists(dir, ec);
        std::filesystem::create_directories(dir, ec);
        if (ec)
        {
            return SetError("Could not create '" + directory + "': " + ec.message());
        }

        /* A failed save must not leave a half written snapshot behind */
        auto fail = [&](const std::string& message)
        {
            if (directory_existed)
            {
                for (const char* file : {soar::snapshot::SETTINGS_FILE, soar::snapshot::RULES_FILE, soar::snapshot::RULES_TEXT_FILE,
                                         soar::snapshot::SMEM_FILE, soar::snapshot::EPMEM_FILE, soar::snapshot::OPERATOR_EXPLANATION_FILE,
                                         soar::snapshot::DATAMAP_FILE})
                {
                    std::filesystem::remove(dir / file, ec);
                }
            }
            else
            {
                std::filesystem::remove_all(dir, ec);
            }
            return SetError(message);
        };

        /* Settings */
        {
            std::ofstream out(dir / soar::snapshot::SETTINGS_FILE);
            out << soar::snapshot::settings_script(thisAgent);
            if (!out)
            {
                return fail("Could not write settings file.");
            }
        }

        /* Procedural memory: every rule except justifications, in the order the rules were defined. */
        {
            std::vector<production*> rules;
            for (int type : {DEFAULT_PRODUCTION_TYPE, USER_PRODUCTION_TYPE, TEMPLATE_PRODUCTION_TYPE, CHUNK_PRODUCTION_TYPE})
            {
                for (production* prod = thisAgent->all_productions_of_type[type]; prod; prod = prod->next)
                {
                    rules.push_back(prod);
                }
            }
            std::sort(rules.begin(), rules.end(), [](production* x, production* y) { return x->p_id < y->p_id; });

            std::string oldResult(m_Result.str());
            m_Result.str("");
            SaveOutputSettings();
            for (production* prod : rules)
            {
                do_print_for_production(thisAgent, prod, false, false, true);
            }
            RestoreOutputSettings();
            std::string text = m_Result.str();
            m_Result.str("");
            m_Result << oldResult;

            std::ofstream rules_out(dir / soar::snapshot::RULES_TEXT_FILE);
            rules_out << text;
            if (!rules_out)
            {
                return fail("Could not write rules file.");
            }
            manifest["productions"] = rules.size();

            /* The rete network is what a snapshot loads. Re-parsing the rule text can reorder conditions,
             * which changes the order matches are found in. */
            FILE* rete_file = fopen((dir / soar::snapshot::RULES_FILE).string().c_str(), "wb");
            if (!rete_file)
            {
                return fail("Could not open the rules file for writing.");
            }
            const bool rete_saved = save_rete_net(thisAgent, rete_file, true);
            fclose(rete_file);
            if (!rete_saved)
            {
                return fail("Could not save the rete network.");
            }
        }

        /* Long-term memories */
        if (!soar::snapshot::save_databases(thisAgent, directory, manifest, err))
        {
            return fail(err);
        }

        /* The datamap a client stored in the agent (set_datamap, load datamap), as it was given, so that the
         * loaded agent describes its memory to clients as the original did */
        const std::string& datamap = m_pAgentSML->GetDatamapJSON();
        if (!datamap.empty())
        {
            std::ofstream datamap_out(dir / soar::snapshot::DATAMAP_FILE, std::ios::binary);
            datamap_out << datamap;
            if (!datamap_out)
            {
                return fail("Could not write the datamap.");
            }
            manifest["datamap"] = soar::snapshot::DATAMAP_FILE;
        }

        /* The manifest goes last, a directory without it is not a snapshot */
        std::ofstream out(dir / soar::snapshot::MANIFEST_FILE);
        out << manifest.dump(2) << "\n";
        if (!out)
        {
            return fail("Could not write snapshot manifest.");
        }
        PrintCLIMessage(("Snapshot written to " + directory).c_str());
        return true;
    }

    /* load */
    nlohmann::json manifest;
    if (!read_manifest(dir, manifest, err))
    {
        return SetError(err);
    }
    if (manifest.value("soar_version", "") != VERSION_STRING())
    {
        return SetError("The snapshot was written by Soar " + manifest.value("soar_version", "?") + " but this is Soar " + VERSION_STRING() + ".");
    }
    if (!soar::snapshot::agent_is_pristine(thisAgent, err))
    {
        return SetError("A snapshot can only be loaded into a new agent, but " + err + ".");
    }
    soar::snapshot::LoadOptions options;
    options.smem_path = smemPath;
    options.epmem_path = epmemPath;
    if (!soar::snapshot::check_databases(directory, manifest, options, err))
    {
        return SetError(err);
    }

    /* Rules first: loading a rete network re-initializes the agent, which would undo any setting made before. */
    {
        FILE* rete_file = fopen((dir / soar::snapshot::RULES_FILE).string().c_str(), "rb");
        if (!rete_file)
        {
            return SetError("The snapshot has no " + std::string(soar::snapshot::RULES_FILE) + ".");
        }
        const bool rete_loaded = load_rete_net(thisAgent, rete_file);
        fclose(rete_file);
        if (!rete_loaded)
        {
            return SetError("Could not load the rete network of the snapshot.");
        }
    }

    /* Settings. Sourcing echoes every setting, keep that out of the result. */
    {
        std::string oldResult(m_Result.str());
        m_Result.str("");
        std::string skipped;
        if (manifest.contains("settings"))
        {
            soar::snapshot::apply_module_settings(thisAgent, manifest["settings"], skipped);
        }
        bool ok = DoSource((dir / soar::snapshot::SETTINGS_FILE).string());
        m_Result.str("");
        m_Result << oldResult;
        if (!ok)
        {
            return false;
        }
        if (!skipped.empty())
        {
            PrintCLIMessage(("Settings not applied (invalid value):\n" + skipped).c_str());
        }
    }

    /* A snapshot saved with --without-chunker-state has substates without the chunker's identity information */
    if (manifest.contains("working_memory") && manifest["working_memory"].value("chunking_dropped", false))
    {
        std::vector<std::string> never = {"chunk", "never"};
        std::string oldResult(m_Result.str());
        const bool ok = m_Parser.handle_command(never);
        m_Result.str("");
        m_Result << oldResult;
        if (!ok)
        {
            return SetError("Could not turn chunking off.");
        }
    }

    /* Long-term memories */
    if (!soar::snapshot::load_databases(thisAgent, directory, manifest, options, err))
    {
        return SetError(err);
    }

    /* The datamap, if the snapshot has one; without, the agent keeps the one it has */
    if (manifest.contains("datamap"))
    {
        std::ifstream datamap_in(dir / soar::snapshot::DATAMAP_FILE, std::ios::binary);
        if (!datamap_in.is_open())
        {
            return SetError("The snapshot has a datamap, but " + std::string(soar::snapshot::DATAMAP_FILE) + " cannot be read.");
        }
        std::stringstream datamap;
        datamap << datamap_in.rdbuf();
        m_pAgentSML->SetDatamapJSON(datamap.str());
    }

    /* Working memory */
    if (manifest.contains("working_memory"))
    {
        if (!soar::snapshot::load_working_memory(thisAgent, manifest["working_memory"], err))
        {
            return SetError("Cannot restore working memory: " + err);
        }
        /* Clients that call SynchronizeInputLink() afterwards must be able to modify the restored input wmes */
        m_pAgentSML->RegisterRestoredInputWmes();
        if (thisAgent->system_halted)
        {
            m_pAgentSML->MarkRestoredAsHalted();
        }
    }

    if (manifest.contains("working_memory") && manifest["working_memory"].value("chunking_dropped", false))
    {
        PrintCLIMessage(("Snapshot loaded from " + directory +
                         ".\nNote: chunking was on when it was saved. The states that were open then have no chunker information, so chunking is now off ('chunk never'); turn it on again once they are gone.").c_str());
        return true;
    }
    PrintCLIMessage(("Snapshot loaded from " + directory).c_str());
    return true;
}
