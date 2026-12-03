/*************************************************************************
 * PLEASE SEE THE FILE "license.txt" (INCLUDED WITH THIS SOFTWARE PACKAGE)
 * FOR LICENSE AND COPYRIGHT INFORMATION.
 *************************************************************************/

/*************************************************************************
 *
 *  file:  operator_explanation.h
 *
 * =======================================================================
 *  OperatorExplanationManager: records why an operator was selected.
 *
 *  For every tracked operator name, captures on each decision cycle:
 *    - all proposed candidates (acceptable preferences)
 *    - the LHS conditions (ground-truth WME values) of each proposal rule
 *    - every other preference in the operator slot (best, reject, better,
 *      indifferent, numeric values, ...), flagged when chunking uses it (OSK)
 *    - the winner and, for each loser, an elimination reason
 *
 *  Data is stored in an SQLite database (in-memory by default) and
 *  queried via the 'explain' CLI command:
 *    explain track-operator   <name>
 *    explain untrack-operator <name>
 *    explain operator         <name> [--json] [--last <n>]
 *                             [--start <cycle>] [--stop <cycle>]
 *
 *  Without --last, the decisions shown are also limited in size.
 * =======================================================================
 */

#ifndef OPERATOR_EXPLANATION_H
#define OPERATOR_EXPLANATION_H

#include "kernel.h"
#include "soar_db.h"

#include <nlohmann/json.hpp>

#include <string>
#include <unordered_set>
#include <vector>

/* Forward declarations using the actual struct names from the codebase */
typedef struct agent_struct agent;
typedef struct slot_struct slot;
typedef struct symbol_struct Symbol;
typedef struct preference_struct preference;
typedef unsigned char byte;

/* -----------------------------------------------------------------------
   Statement container for operator explanation DB
   ----------------------------------------------------------------------- */
class OpExpl_Statement_Container
    : public soar_module::sqlite_statement_container {
public:
  /* decisions table */
  soar_module::sqlite_statement *decision_insert;
  /* candidates table */
  soar_module::sqlite_statement *candidate_insert;
  /* proposal_conditions table */
  soar_module::sqlite_statement *condition_insert;
  /* decision_preferences table */
  soar_module::sqlite_statement *preference_insert;
  /* query: select decisions for a given operator name */
  soar_module::sqlite_statement *decision_get_by_name;
  /* query: select candidates for a given decision id */
  soar_module::sqlite_statement *candidate_get_by_decision;
  /* query: select conditions for a given candidate id */
  soar_module::sqlite_statement *condition_get_by_candidate;
  /* query: select preferences for a given decision id */
  soar_module::sqlite_statement *preference_get_by_decision;

  OpExpl_Statement_Container(soar_module::sqlite_database *db);
};

/* -----------------------------------------------------------------------
   Which recorded decisions of an operator 'explain operator' shows. The
   output of a long run can be very large, so by default it shows only the
   most recent ones, as many as fit a size limit, and says how to page back.
   ----------------------------------------------------------------------- */
struct OperatorDecisionWindow {
  static constexpr int64_t kDefaultLast = 50;
  /* the default size of the shown decisions, in characters of the output */
  static constexpr int64_t kDefaultMaxChars = 40000;
  /* the cycles before the window that the summary counts uses in */
  static constexpr int64_t kPriorCycles = 500;

  /* the most recent decisions to show, 0 for all; a window never splits a
     cycle, so it can hold a few more when one cycle has several decisions */
  int64_t last = kDefaultLast;
  /* the shown decisions take at most this many characters in the requested
     format, 0 for no limit; the most recent cycle is shown even if it alone
     is larger. A window with a given --last has no limit. */
  int64_t max_chars = kDefaultMaxChars;
  /* only decisions in these cycles, both inclusive; -1 for no bound */
  int64_t start = -1;
  int64_t stop = -1;
};

/* -----------------------------------------------------------------------
   OperatorExplanationManager
   ----------------------------------------------------------------------- */
class OperatorExplanationManager {
public:
  OperatorExplanationManager(agent *new_agent);
  ~OperatorExplanationManager();

  /* Lifecycle */
  void init_db();

  /* Tracking control */
  void track_operator(const std::string &name);
  void untrack_operator(const std::string &name);
  bool is_tracked(const std::string &name) const;
  void list_tracked(agent *thisAgent) const;

  /* Called from decide_context_slot() after run_preference_semantics() */
  void record_decision(agent *thisAgent, slot *s, Symbol *goal,
                       preference *winner, /* NIL if impasse */
                       byte impasse_type);

  /* Snapshot support: the tracking configuration and the recorded decisions */
  void get_tracking(bool &track_all, std::vector<std::string> &tracked,
                    std::vector<std::string> &excluded) const;
  void set_tracking(bool track_all, const std::vector<std::string> &tracked,
                    const std::vector<std::string> &excluded);
  bool has_database() const;
  bool backup_db(const char *file_name, std::string *err);
  /* Opens the database and fills it from the given file, only valid while it is
   * not open yet */
  bool restore_db(const char *file_name);

  /* Query / print: the decisions of one operator in the window, after a
     summary of all its recorded decisions and how to see the others */
  void print_decisions(
      agent *thisAgent, const std::string &name,
      const OperatorDecisionWindow &window = OperatorDecisionWindow()) const;

  /* Query / JSON output: the same, the summary as fields beside "decisions" */
  void print_decisions_json(
      agent *thisAgent, const std::string &name,
      const OperatorDecisionWindow &window = OperatorDecisionWindow()) const;

  /* Read-only query of the recorded decisions: one JSON object per row,
     column name -> value. args are bound to the ?s in order. Empty when no
     operator is tracked. */
  nlohmann::json select(const std::string &sql,
                        const nlohmann::json &args) const;

private:
  agent *my_agent;
  soar_module::sqlite_database *db;
  OpExpl_Statement_Container *stmts;
  bool track_all_operators;
  std::unordered_set<std::string> tracked_names;
  std::unordered_set<std::string> excluded_names;

  /* Adds columns that databases restored from older snapshots lack */
  void upgrade_schema();

  /* Helpers */
  static const char *preference_type_name(byte pref_type);
  static const char *impasse_type_name(byte impasse_type);

  /* Returns the ^name value of an operator identifier as a string,
     falling back to the identifier print string (e.g. "O3"). */
  std::string get_operator_name(Symbol *op_sym) const;

  /* Returns the production name that generated a preference. */
  std::string get_rule_name(preference *pref) const;

  /* Records all LHS ground-truth conditions for a proposal instantiation */
  void record_conditions(int64_t candidate_id, preference *prop_pref);

  /* Returns the elimination reason for a losing candidate, given the
     winning preference and the full slot. */
  std::string get_elimination_reason(preference *loser_pref,
                                     preference *winner_pref, slot *s) const;
};

#endif /* OPERATOR_EXPLANATION_H */
