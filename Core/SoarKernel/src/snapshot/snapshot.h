/*************************************************************************
 *
 *  file:  snapshot.h
 *
 * =======================================================================
 *  Kernel side of the 'snapshot' command: serializes an agent to a
 *  directory and restores it into a pristine agent.
 *
 *  A snapshot directory contains
 *      manifest.json   format version, counts, long-term memory layout
 *      settings.soar   CLI commands that re-apply architecture settings
 *      rules.rete      the rete network with all productions
 *      rules.soar      readable copy of the productions (not used when loading)
 *      smem.db         copy of the semantic memory database (optional)
 *      epmem.db        copy of the episodic memory database (optional)
 *      operator_explanation.db  recorded operator decisions (optional)
 * =======================================================================
 */

#ifndef SOAR_SNAPSHOT_H
#define SOAR_SNAPSHOT_H

#include "kernel.h"

#include <nlohmann/json.hpp>

#include <string>

namespace soar
{
namespace snapshot
{

constexpr int FORMAT_VERSION = 1;
constexpr const char* FORMAT_NAME = "soar-snapshot";

constexpr const char* MANIFEST_FILE = "manifest.json";
constexpr const char* SETTINGS_FILE = "settings.soar";
constexpr const char* RULES_FILE = "rules.rete";         /* the rete network, loaded by snapshot load */
constexpr const char* RULES_TEXT_FILE = "rules.soar";    /* readable copy of the rules, for inspection only */
constexpr const char* SMEM_FILE = "smem.db";
constexpr const char* EPMEM_FILE = "epmem.db";
constexpr const char* OPERATOR_EXPLANATION_FILE = "operator_explanation.db";
constexpr const char* DATAMAP_FILE = "datamap.vsa.json";   /* the datamap stored in the agent (set_datamap), if any */

struct LoadOptions
{
    /* Target database files used when the snapshot was taken with 'database file'.
     * Empty means: reuse the path stored in the snapshot. */
    std::string smem_path;
    std::string epmem_path;
};

/* CLI commands (one per line) that re-apply the chunk and soar settings, which
 * have side effects that are implemented in the CLI layer. */
std::string settings_script(agent* thisAgent);

/* Values of the rl, wm activation, smem and epmem settings, grouped by module.
 * Database on/off and location settings are not included, they are handled by
 * load_databases(). */
nlohmann::json module_settings(agent* thisAgent);

/* Applies module_settings(). Settings that do not validate (some defaults do not
 * pass their own validator) are skipped and returned in 'skipped'. */
void apply_module_settings(agent* thisAgent, const nlohmann::json& settings, std::string& skipped);

/* A snapshot can only be loaded into an agent that has not done anything yet. */
bool agent_is_pristine(agent* thisAgent, std::string& reason);

/* Fills manifest and copies the connected long-term memory databases into dir. */
bool save_databases(agent* thisAgent, const std::string& dir, nlohmann::json& manifest, std::string& err);

/* Checks that the databases described by the manifest can be restored with the
 * given options (e.g. a file target must not already exist). */
bool check_databases(const std::string& dir, const nlohmann::json& manifest, const LoadOptions& options, std::string& err);

/* Restores and attaches the long-term memory databases. Must run after the
 * settings have been applied. */
bool load_databases(agent* thisAgent, const std::string& dir, const nlohmann::json& manifest, const LoadOptions& options, std::string& err);

/* Working memory, preferences, instantiations and the counters that generate identifiers
 * and timetags. Saving requires an agent that is stopped between phases with only a top
 * state. Loading requires a pristine agent whose rules are already loaded. */
bool save_working_memory(agent* thisAgent, nlohmann::json& out, std::string& err, bool drop_chunker_state = false);
bool load_working_memory(agent* thisAgent, const nlohmann::json& in, std::string& err);

}  // namespace snapshot
}  // namespace soar

#endif
