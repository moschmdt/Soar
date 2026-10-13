#include "snapshot.h"

#include "agent.h"
#include "decider.h"
#include "decider_settings.h"
#include "ebc.h"
#include "ebc_settings.h"
#include "exploration.h"
#include "operator_explanation.h"
#include "episodic_memory.h"
#include "reinforcement_learning.h"
#include "semantic_memory.h"
#include "smem_settings.h"
#include "soar_module.h"
#include "working_memory.h"
#include "working_memory_activation.h"

#include <filesystem>
#include <sstream>
#include <vector>

namespace soar
{
namespace snapshot
{

namespace
{

/* Collects the (name, value) pairs of a param_container */
class param_collector : public soar_module::accumulator<soar_module::param*>
{
  public:
    param_collector(std::vector<std::pair<std::string, std::string>>& result, const std::vector<std::string>& skip)
        : result(result), skip(skip) {}

    void operator()(soar_module::param* p) override
    {
        std::string name = p->get_name();
        for (const std::string& s : skip)
        {
            if (s == name)
            {
                return;
            }
        }
        result.emplace_back(name, p->get_string());
    }

  private:
    std::vector<std::pair<std::string, std::string>>& result;
    const std::vector<std::string>& skip;
};

std::string quote_if_needed(const std::string& value)
{
    if (value.empty() || value.find_first_of(" \t\"{}|") != std::string::npos)
    {
        std::string quoted = "\"";
        for (char c : value)
        {
            if (c == '"' || c == '\\')
            {
                quoted += '\\';
            }
            quoted += c;
        }
        quoted += '"';
        return quoted;
    }
    return value;
}

nlohmann::json container_to_json(soar_module::param_container& container, const std::vector<std::string>& skip)
{
    std::vector<std::pair<std::string, std::string>> settings;
    param_collector collector(settings, skip);
    container.for_each(collector);
    nlohmann::json j = nlohmann::json::object();
    for (const auto& s : settings)
    {
        j[s.first] = s.second;
    }
    return j;
}

void apply_container(soar_module::param_container& container, const nlohmann::json& settings, const char* module, std::string& skipped)
{
    for (auto it = settings.begin(); it != settings.end(); ++it)
    {
        soar_module::param* p = container.get(it.key().c_str());
        std::string value = it.value().get<std::string>();
        if (p && p->get_string() == value)
        {
            continue;  // already in place, nothing to validate
        }
        if (!p || !p->validate_string(value.c_str()) || !p->set_string(value.c_str()))
        {
            skipped += std::string(module) + " " + it.key() + " " + value + "\n";
        }
    }
}

void emit_whitelisted(std::ostringstream& out, const std::string& prefix, soar_module::param_container& container, const std::vector<std::string>& names)
{
    for (const std::string& name : names)
    {
        soar_module::param* p = container.get(name.c_str());
        if (p)
        {
            out << prefix << " " << name << " " << quote_if_needed(p->get_string()) << "\n";
        }
    }
}

bool file_is_nonempty(const std::string& path)
{
    std::error_code ec;
    return std::filesystem::exists(path, ec) && (std::filesystem::is_directory(path, ec) || std::filesystem::file_size(path, ec) > 0);
}

}  // namespace

std::string settings_script(agent* thisAgent)
{
    std::ostringstream out;
    out << "# Settings written by 'snapshot save'\n";

    /* Chunking */
    {
        ebc_param_container* ebc = thisAgent->explanationBasedChunker->ebc_params;
        switch (ebc->chunk_in_states->get_value())
        {
            case ebc_always: out << "chunk always\n"; break;
            case ebc_only: out << "chunk only\n"; break;
            case ebc_except: out << "chunk except\n"; break;
            default: out << "chunk never\n"; break;
        }
        emit_whitelisted(out, "chunk", *ebc,
                         {"bottom-only", "naming-style", "max-chunks", "max-dupes", "interrupt", "explain-interrupt",
                          "warning-interrupt", "automatically-create-singletons", "add-ltm-links", "add-osk",
                          "allow-local-negations", "allow-opaque"});
    }

    /* Decider */
    emit_whitelisted(out, "soar", *thisAgent->Decider->params,
                     {"keep-all-top-oprefs", "max-elaborations", "max-goal-depth", "max-nil-output-cycles",
                      "max-dc-time", "max-memory-usage", "max-gp", "stop-phase", "wait-snc", "timers"});

    return out.str();
}

nlohmann::json module_settings(agent* thisAgent)
{
    nlohmann::json j;
    j["rl"] = container_to_json(*thisAgent->RL->rl_params, {});
    j["wma"] = container_to_json(*thisAgent->WM->wma_params, {});
    j["smem"] = container_to_json(*thisAgent->SMem->get_settings(), {"learning", "database", "path", "append"});
    j["epmem"] = container_to_json(*thisAgent->EpMem->epmem_params, {"learning", "database", "path", "append", "exclusions"});

    /* How operators are chosen among indifferent candidates */
    json decide;
    decide["numeric_indifferent_mode"] = static_cast<int>(thisAgent->numeric_indifferent_mode);
    decide["policy"] = exploration_get_policy(thisAgent);
    json parameters = json::array();
    for (int i = 0; i < EXPLORATION_PARAMS; i++)
    {
        const exploration_parameter* p = thisAgent->RL->exploration_params[i];
        json jp;
        jp["value"] = p->value;
        jp["reduction_policy"] = p->reduction_policy;
        jp["rates"] = std::vector<double>(p->rates, p->rates + EXPLORATION_REDUCTIONS);
        parameters.push_back(jp);
    }
    decide["parameters"] = parameters;
    j["decide"] = decide;
    return j;
}

void apply_module_settings(agent* thisAgent, const nlohmann::json& settings, std::string& skipped)
{
    if (settings.contains("rl"))
    {
        apply_container(*thisAgent->RL->rl_params, settings["rl"], "rl", skipped);
    }
    if (settings.contains("wma"))
    {
        apply_container(*thisAgent->WM->wma_params, settings["wma"], "wm activation", skipped);
    }
    if (settings.contains("smem"))
    {
        apply_container(*thisAgent->SMem->get_settings(), settings["smem"], "smem", skipped);
    }
    if (settings.contains("epmem"))
    {
        apply_container(*thisAgent->EpMem->epmem_params, settings["epmem"], "epmem", skipped);
    }
    if (settings.contains("decide"))
    {
        const nlohmann::json& decide = settings["decide"];
        thisAgent->numeric_indifferent_mode = static_cast<ni_mode>(decide.at("numeric_indifferent_mode").get<int>());
        exploration_set_policy(thisAgent, decide.at("policy").get<int>());
        const nlohmann::json& parameters = decide.at("parameters");
        for (int i = 0; i < EXPLORATION_PARAMS && i < static_cast<int>(parameters.size()); i++)
        {
            exploration_parameter* p = thisAgent->RL->exploration_params[i];
            p->value = parameters[i].at("value").get<double>();
            p->reduction_policy = parameters[i].at("reduction_policy").get<int>();
            const std::vector<double> rates = parameters[i].at("rates").get<std::vector<double>>();
            for (size_t r = 0; r < rates.size() && r < EXPLORATION_REDUCTIONS; r++)
            {
                p->rates[r] = rates[r];
            }
        }
    }
}

bool agent_is_pristine(agent* thisAgent, std::string& reason)
{
    uint64_t productions = 0;
    for (int i = 0; i < NUM_PRODUCTION_TYPES; i++)
    {
        productions += thisAgent->num_productions_of_type[i];
    }
    if (productions > 0)
    {
        reason = "the agent already contains productions";
    }
    else if (thisAgent->decide_phases_count > 0 || thisAgent->e_cycle_count > 0 || thisAgent->d_cycle_count > 1)
    {
        reason = "the agent has already run (" + std::to_string(thisAgent->decide_phases_count) + " decision phases, " + std::to_string(thisAgent->e_cycle_count) + " elaboration cycles)";
    }
    else if (thisAgent->bottom_goal != thisAgent->top_goal)
    {
        reason = "the agent has substates";
    }
    else if (thisAgent->SMem->connected())
    {
        reason = "semantic memory is already initialized";
    }
    else if (thisAgent->EpMem->epmem_db->get_status() != soar_module::disconnected)
    {
        reason = "episodic memory is already initialized";
    }
    else
    {
        return true;
    }
    return false;
}

bool save_databases(agent* thisAgent, const std::string& dir, nlohmann::json& manifest, std::string& err)
{
    std::filesystem::path base(dir);

    /* Semantic memory */
    {
        smem_param_container* settings = thisAgent->SMem->get_settings();
        if (thisAgent->SMem->enabled())
        {
            thisAgent->SMem->attach();
        }
        nlohmann::json j;
        j["present"] = false;
        if (thisAgent->SMem->connected())
        {
            std::string backup_err;
            if (!thisAgent->SMem->backup_db((base / SMEM_FILE).string().c_str(), &backup_err))
            {
                err = "Could not save semantic memory: " + backup_err;
                return false;
            }
            j["present"] = true;
            smem_stat_container* st = thisAgent->SMem->get_statistics();
            j["stats"] = {{"retrievals", st->retrievals->get_value()}, {"queries", st->queries->get_value()}, {"stores", st->stores->get_value()},
                          {"act_updates", st->act_updates->get_value()}, {"trajectories_total", st->trajectories_total->get_value()}};
            j["database"] = settings->database->get_string();
            j["path"] = settings->path->get_string();
            j["append"] = settings->append_db->get_string();
        }
        manifest["smem"] = j;
    }

    /* Episodic memory */
    {
        epmem_param_container* params = thisAgent->EpMem->epmem_params;
        if (epmem_enabled(thisAgent))
        {
            epmem_attach(thisAgent);
        }
        nlohmann::json j;
        j["present"] = false;
        if (thisAgent->EpMem->epmem_db->get_status() == soar_module::connected)
        {
            std::string backup_err;
            if (!epmem_backup_db(thisAgent, (base / EPMEM_FILE).string().c_str(), &backup_err))
            {
                err = "Could not save episodic memory: " + backup_err;
                return false;
            }
            j["present"] = true;
            epmem_stat_container* st = thisAgent->EpMem->epmem_stats;
            j["stats"] = {{"ncbr", st->ncbr->get_value()}, {"cbr", st->cbr->get_value()}, {"nexts", st->nexts->get_value()},
                          {"prevs", st->prevs->get_value()}, {"ncb_wmes", st->ncb_wmes->get_value()}, {"qry_pos", st->qry_pos->get_value()},
                          {"qry_neg", st->qry_neg->get_value()}, {"qry_ret", static_cast<int64_t>(st->qry_ret->get_value())},
                          {"qry_card", st->qry_card->get_value()}, {"qry_lits", st->qry_lits->get_value()}};
            j["database"] = params->database->get_string();
            j["path"] = params->path->get_string();
            j["append"] = params->append_db->get_string();
        }
        manifest["epmem"] = j;
    }

    /* Operator explanation: what is tracked and the recorded decisions */
    {
        nlohmann::json j;
        bool track_all = false;
        std::vector<std::string> tracked, excluded;
        thisAgent->operatorExplainer->get_tracking(track_all, tracked, excluded);
        j["track_all"] = track_all;
        j["tracked"] = tracked;
        j["excluded"] = excluded;
        j["present"] = false;
        if (thisAgent->operatorExplainer->has_database())
        {
            std::string backup_err;
            if (!thisAgent->operatorExplainer->backup_db((base / OPERATOR_EXPLANATION_FILE).string().c_str(), &backup_err))
            {
                err = "Could not save the operator explanation database: " + backup_err;
                return false;
            }
            j["present"] = true;
        }
        manifest["operator_explanation"] = j;
    }
    return true;
}

bool check_databases(const std::string& dir, const nlohmann::json& manifest, const LoadOptions& options, std::string& err)
{
    std::filesystem::path base(dir);
    struct Item
    {
        const char* key;
        const char* file;
        const std::string& path_override;
    };
    const Item items[] = {{"smem", SMEM_FILE, options.smem_path}, {"epmem", EPMEM_FILE, options.epmem_path}};

    for (const Item& item : items)
    {
        if (!manifest.contains(item.key) || !manifest[item.key].value("present", false))
        {
            continue;
        }
        const nlohmann::json& j = manifest[item.key];
        if (!std::filesystem::exists(base / item.file))
        {
            err = std::string("Snapshot is incomplete, missing ") + item.file;
            return false;
        }
        if (j.value("database", "memory") == "file")
        {
            std::string target = item.path_override.empty() ? j.value("path", "") : item.path_override;
            if (target.empty())
            {
                err = std::string("The ") + item.key + " database of the snapshot was stored in a file but no path is known. Use --" + item.key + "-path.";
                return false;
            }
            if (file_is_nonempty(target))
            {
                err = std::string("Refusing to overwrite the existing ") + item.key + " database '" + target + "'. Use --" + item.key + "-path to restore to another file.";
                return false;
            }
        }
    }
    return true;
}

bool load_databases(agent* thisAgent, const std::string& dir, const nlohmann::json& manifest, const LoadOptions& options, std::string& err)
{
    std::filesystem::path base(dir);

    /* Semantic memory */
    if (manifest.contains("smem") && manifest["smem"].value("present", false))
    {
        const nlohmann::json& j = manifest["smem"];
        smem_param_container* settings = thisAgent->SMem->get_settings();

        settings->database->set_string(j.value("database", "memory").c_str());
        if (j.value("database", "memory") == "file")
        {
            std::string target = options.smem_path.empty() ? j.value("path", "") : options.smem_path;
            settings->path->set_string(target.c_str());
        }
        settings->append_db->set_string(j.value("append", "on").c_str());
        settings->learning->set_string("on");

        thisAgent->SMem->set_pending_restore((base / SMEM_FILE).string().c_str());
        thisAgent->SMem->attach();
        if (!thisAgent->SMem->connected())
        {
            err = "Could not restore semantic memory database.";
            return false;
        }
        if (j.contains("stats"))
        {
            smem_stat_container* st = thisAgent->SMem->get_statistics();
            const nlohmann::json& v = j["stats"];
            st->retrievals->set_value(v.at("retrievals").get<int64_t>());
            st->queries->set_value(v.at("queries").get<int64_t>());
            st->stores->set_value(v.at("stores").get<int64_t>());
            st->act_updates->set_value(v.at("act_updates").get<int64_t>());
            st->trajectories_total->set_value(v.at("trajectories_total").get<int64_t>());
        }
    }

    /* Episodic memory */
    if (manifest.contains("epmem") && manifest["epmem"].value("present", false))
    {
        const nlohmann::json& j = manifest["epmem"];
        epmem_param_container* params = thisAgent->EpMem->epmem_params;

        params->database->set_string(j.value("database", "memory").c_str());
        if (j.value("database", "memory") == "file")
        {
            std::string target = options.epmem_path.empty() ? j.value("path", "") : options.epmem_path;
            params->path->set_string(target.c_str());
        }
        params->learning->set_string("on");

        /* With append off, attaching erases the tables that were just restored */
        params->append_db->set_string("on");
        thisAgent->EpMem->epmem_db->set_pending_restore((base / EPMEM_FILE).string().c_str());
        epmem_attach(thisAgent);
        params->append_db->set_string(j.value("append", "off").c_str());

        if (thisAgent->EpMem->epmem_db->get_status() != soar_module::connected)
        {
            err = "Could not restore episodic memory database.";
            return false;
        }
        if (j.contains("stats"))
        {
            epmem_stat_container* st = thisAgent->EpMem->epmem_stats;
            const nlohmann::json& v = j["stats"];
            st->ncbr->set_value(v.at("ncbr").get<int64_t>());
            st->cbr->set_value(v.at("cbr").get<int64_t>());
            st->nexts->set_value(v.at("nexts").get<int64_t>());
            st->prevs->set_value(v.at("prevs").get<int64_t>());
            st->ncb_wmes->set_value(v.at("ncb_wmes").get<int64_t>());
            st->qry_pos->set_value(v.at("qry_pos").get<int64_t>());
            st->qry_neg->set_value(v.at("qry_neg").get<int64_t>());
            st->qry_ret->set_value(v.at("qry_ret").get<int64_t>());
            st->qry_card->set_value(v.at("qry_card").get<int64_t>());
            st->qry_lits->set_value(v.at("qry_lits").get<int64_t>());
        }
    }
    /* Operator explanation */
    if (manifest.contains("operator_explanation"))
    {
        const nlohmann::json& j = manifest["operator_explanation"];
        thisAgent->operatorExplainer->set_tracking(j.value("track_all", false), j.value("tracked", std::vector<std::string>()), j.value("excluded", std::vector<std::string>()));
        if (j.value("present", false) && !thisAgent->operatorExplainer->restore_db((base / OPERATOR_EXPLANATION_FILE).string().c_str()))
        {
            err = "Could not restore the operator explanation database.";
            return false;
        }
    }
    return true;
}

}  // namespace snapshot
}  // namespace soar
