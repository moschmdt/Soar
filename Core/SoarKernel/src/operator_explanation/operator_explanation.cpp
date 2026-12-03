/*************************************************************************
 * PLEASE SEE THE FILE "license.txt" (INCLUDED WITH THIS SOFTWARE PACKAGE)
 * FOR LICENSE AND COPYRIGHT INFORMATION.
 *************************************************************************/

#include "operator_explanation.h"

#include "agent.h"
#include "condition.h"
#include "instantiation.h"
#include "output_manager.h"
#include "preference.h"
#include "slot.h"
#include "symbol.h"
#include "test.h"
#include "working_memory.h"

#include <cassert>
#include <cstdarg>
#include <cstdio>
#include <functional>
#include <nlohmann/json.hpp>

using json = nlohmann::json;

/* -----------------------------------------------------------------------
   Schema DDL
   ----------------------------------------------------------------------- */

static const char *SCHEMA_DECISIONS =
    "CREATE TABLE IF NOT EXISTS decisions ("
    "  id             INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  cycle          INTEGER NOT NULL,"
    "  goal_level     INTEGER NOT NULL,"
    "  state_id       TEXT    NOT NULL,"
    "  winner_name    TEXT," /* NULL if impasse */
    "  winner_op_id   TEXT,"
    "  winner_rule    TEXT,"
    "  impasse_type   TEXT    NOT NULL"
    ");";

static const char *SCHEMA_CANDIDATES =
    "CREATE TABLE IF NOT EXISTS candidates ("
    "  id             INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  decision_id    INTEGER NOT NULL,"
    "  op_id          TEXT    NOT NULL,"
    "  op_name        TEXT,"
    "  proposal_rule  TEXT,"
    "  is_winner      INTEGER NOT NULL DEFAULT 0,"
    "  elimination    TEXT" /* NULL for winner */
    ");";

static const char *SCHEMA_CONDITIONS =
    "CREATE TABLE IF NOT EXISTS proposal_conditions ("
    "  id             INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  candidate_id   INTEGER NOT NULL,"
    "  is_negated     INTEGER NOT NULL DEFAULT 0,"
    "  wme_id         TEXT    NOT NULL,"
    "  wme_attr       TEXT    NOT NULL,"
    "  wme_value      TEXT    NOT NULL"
    ");";

static const char *SCHEMA_PREFERENCES =
    "CREATE TABLE IF NOT EXISTS decision_preferences ("
    "  id             INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  decision_id    INTEGER NOT NULL,"
    "  pref_type      TEXT    NOT NULL,"
    "  value_id       TEXT    NOT NULL,"
    "  value_name     TEXT,"
    "  referent_id    TEXT," /* NULL for unary and numeric prefs */
    "  referent_name  TEXT,"
    "  producing_rule TEXT,"
    "  numeric_value  REAL," /* numeric-indifferent prefs only */
    "  osk            INTEGER NOT NULL DEFAULT 0" /* in the slot's OSK prefs */
    ");";

/* -----------------------------------------------------------------------
   OpExpl_Statement_Container
   ----------------------------------------------------------------------- */

OpExpl_Statement_Container::OpExpl_Statement_Container(
    soar_module::sqlite_database *db)
    : soar_module::sqlite_statement_container(db) {
  add_structure(SCHEMA_DECISIONS);
  add_structure(SCHEMA_CANDIDATES);
  add_structure(SCHEMA_CONDITIONS);
  add_structure(SCHEMA_PREFERENCES);

  decision_insert = new soar_module::sqlite_statement(
      db, "INSERT INTO decisions (cycle, goal_level, state_id, winner_name, "
          "winner_op_id, winner_rule, impasse_type) "
          "VALUES (?, ?, ?, ?, ?, ?, ?)");

  candidate_insert = new soar_module::sqlite_statement(
      db, "INSERT INTO candidates (decision_id, op_id, op_name, proposal_rule, "
          "is_winner, elimination) "
          "VALUES (?, ?, ?, ?, ?, ?)");

  condition_insert = new soar_module::sqlite_statement(
      db, "INSERT INTO proposal_conditions (candidate_id, is_negated, wme_id, "
          "wme_attr, wme_value) "
          "VALUES (?, ?, ?, ?, ?)");

  preference_insert = new soar_module::sqlite_statement(
      db, "INSERT INTO decision_preferences (decision_id, pref_type, value_id, "
          "value_name, referent_id, referent_name, producing_rule, "
          "numeric_value, osk) "
          "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)");

  decision_get_by_name = new soar_module::sqlite_statement(
      db, "SELECT id, cycle, goal_level, state_id, winner_name, winner_op_id, "
          "winner_rule, impasse_type "
          "FROM decisions WHERE winner_name = ? OR "
          "id IN (SELECT decision_id FROM candidates WHERE op_name = ?) "
          "ORDER BY id");

  candidate_get_by_decision = new soar_module::sqlite_statement(
      db, "SELECT id, op_id, op_name, proposal_rule, is_winner, elimination "
          "FROM candidates WHERE decision_id = ? ORDER BY is_winner DESC, id");

  condition_get_by_candidate = new soar_module::sqlite_statement(
      db, "SELECT is_negated, wme_id, wme_attr, wme_value "
          "FROM proposal_conditions WHERE candidate_id = ? ORDER BY id");

  preference_get_by_decision = new soar_module::sqlite_statement(
      db, "SELECT pref_type, value_id, value_name, referent_id, referent_name, "
          "producing_rule, numeric_value, osk "
          "FROM decision_preferences WHERE decision_id = ? ORDER BY id");

  add(decision_insert);
  add(candidate_insert);
  add(condition_insert);
  add(preference_insert);
  add(decision_get_by_name);
  add(candidate_get_by_decision);
  add(condition_get_by_candidate);
  add(preference_get_by_decision);
}

/* -----------------------------------------------------------------------
   OperatorExplanationManager
   ----------------------------------------------------------------------- */

OperatorExplanationManager::OperatorExplanationManager(agent *new_agent)
    : my_agent(new_agent), db(nullptr), stmts(nullptr),
      track_all_operators(false) {
  db = new soar_module::sqlite_database();
}

OperatorExplanationManager::~OperatorExplanationManager() {
  if (stmts) {
    delete stmts;
    stmts = nullptr;
  }
  if (db) {
    if (db->get_status() == soar_module::connected) {
      db->disconnect();
    }
    delete db;
    db = nullptr;
  }
}

void OperatorExplanationManager::init_db() {
  if (db->get_status() != soar_module::disconnected) {
    return;
  }

  db->connect(":memory:");
  assert(db->get_status() == soar_module::connected);
  upgrade_schema();

  stmts = new OpExpl_Statement_Container(db);
  stmts->structure();
  stmts->prepare();
}

/* A database restored from a snapshot of an older build has a
   decision_preferences table without numeric_value and osk. Those builds
   recorded only OSK preferences, so all existing rows get osk = 1. */
void OperatorExplanationManager::upgrade_schema() {
  int64_t has_table = 0;
  int64_t has_osk = 0;
  db->sql_simple_get_int("SELECT COUNT(*) FROM sqlite_master WHERE "
                         "type = 'table' AND name = 'decision_preferences'",
                         has_table);
  db->sql_simple_get_int("SELECT COUNT(*) FROM "
                         "pragma_table_info('decision_preferences') "
                         "WHERE name = 'osk'",
                         has_osk);
  if (!has_table || has_osk) {
    return;
  }
  db->sql_execute(
      "ALTER TABLE decision_preferences ADD COLUMN numeric_value REAL");
  db->sql_execute("ALTER TABLE decision_preferences ADD COLUMN osk INTEGER "
                  "NOT NULL DEFAULT 1");
}

bool OperatorExplanationManager::has_database() const {
  return db->get_status() == soar_module::connected;
}

bool OperatorExplanationManager::backup_db(const char *file_name,
                                           std::string *err) {
  return db->backup(file_name, err);
}

bool OperatorExplanationManager::restore_db(const char *file_name) {
  if (db->get_status() != soar_module::disconnected) {
    return false;
  }
  db->set_pending_restore(file_name);
  init_db();
  return db->get_status() == soar_module::connected && db->was_restored();
}

void OperatorExplanationManager::get_tracking(
    bool &track_all, std::vector<std::string> &tracked,
    std::vector<std::string> &excluded) const {
  track_all = track_all_operators;
  tracked.assign(tracked_names.begin(), tracked_names.end());
  excluded.assign(excluded_names.begin(), excluded_names.end());
}

void OperatorExplanationManager::set_tracking(
    bool track_all, const std::vector<std::string> &tracked,
    const std::vector<std::string> &excluded) {
  track_all_operators = track_all;
  tracked_names.clear();
  tracked_names.insert(tracked.begin(), tracked.end());
  excluded_names.clear();
  excluded_names.insert(excluded.begin(), excluded.end());
}

/* -----------------------------------------------------------------------
   Tracking
   ----------------------------------------------------------------------- */

void OperatorExplanationManager::track_operator(const std::string &name) {
  if (db->get_status() == soar_module::disconnected) {
    init_db();
  }

  if (name == "all" || name == "*") {
    track_all_operators = true;
    tracked_names.clear();
    excluded_names.clear();
    my_agent->outputManager->printa_sf(
        my_agent,
        "Now tracking all operator explanations. "
        "Use 'explain untrack-operator <name>' to exclude operators.\n");
    return;
  }

  if (track_all_operators) {
    excluded_names.erase(name);
  }

  tracked_names.insert(name);
  my_agent->outputManager->printa_sf(
      my_agent, "Now tracking operator explanations for: %s\n", name.c_str());
}

void OperatorExplanationManager::untrack_operator(const std::string &name) {
  if (name == "all" || name == "*") {
    track_all_operators = false;
    excluded_names.clear();
    my_agent->outputManager->printa_sf(
        my_agent, "Track-all mode disabled for operator explanations.\n");
    return;
  }

  if (track_all_operators) {
    excluded_names.insert(name);
    tracked_names.erase(name);
    my_agent->outputManager->printa_sf(
        my_agent, "Excluded operator from tracking: %s\n", name.c_str());
    return;
  }

  auto it = tracked_names.find(name);
  if (it != tracked_names.end()) {
    tracked_names.erase(it);
    my_agent->outputManager->printa_sf(
        my_agent, "No longer tracking operator explanations for: %s\n",
        name.c_str());
  } else {
    my_agent->outputManager->printa_sf(
        my_agent, "Operator '%s' was not being tracked.\n", name.c_str());
  }
}

bool OperatorExplanationManager::is_tracked(const std::string &name) const {
  if (track_all_operators) {
    return excluded_names.find(name) == excluded_names.end();
  }
  return tracked_names.find(name) != tracked_names.end();
}

void OperatorExplanationManager::list_tracked(agent *thisAgent) const {
  if (track_all_operators) {
    if (excluded_names.empty()) {
      thisAgent->outputManager->printa_sf(thisAgent,
                                          "Currently tracking explanations for "
                                          "all operators (no exclusions).\n");
      return;
    }

    thisAgent->outputManager->printa_sf(
        thisAgent, "Currently tracking all operators except:\n");
    for (const auto &n : excluded_names) {
      thisAgent->outputManager->printa_sf(thisAgent, "  %s\n", n.c_str());
    }
    return;
  }

  if (tracked_names.empty()) {
    thisAgent->outputManager->printa_sf(
        thisAgent, "No operators are currently being tracked.\n");
    return;
  }
  thisAgent->outputManager->printa_sf(thisAgent,
                                      "Currently tracking explanations for:\n");
  for (const auto &n : tracked_names) {
    thisAgent->outputManager->printa_sf(thisAgent, "  %s\n", n.c_str());
  }
}

/* -----------------------------------------------------------------------
   Helpers
   ----------------------------------------------------------------------- */

const char *OperatorExplanationManager::preference_type_name(byte pref_type) {
  switch (pref_type) {
  case 0:
    return "acceptable";
  case 1:
    return "require";
  case 2:
    return "reject";
  case 3:
    return "prohibit";
  case 4:
    return "reconsider";
  case 5:
    return "unary-indifferent";
  case 6:
    return "unary-parallel";
  case 7:
    return "best";
  case 8:
    return "worst";
  case 9:
    return "binary-indifferent";
  case 10:
    return "binary-parallel";
  case 11:
    return "better";
  case 12:
    return "worse";
  case 13:
    return "numeric-indifferent";
  default:
    return "unknown";
  }
}

const char *OperatorExplanationManager::impasse_type_name(byte impasse_type) {
  /* Values from constants.h:
     NONE_IMPASSE_TYPE=0, CONSTRAINT_FAILURE_IMPASSE_TYPE=1,
     CONFLICT_IMPASSE_TYPE=2, TIE_IMPASSE_TYPE=3, NO_CHANGE_IMPASSE_TYPE=4 */
  switch (impasse_type) {
  case 0:
    return "none";
  case 1:
    return "constraint-failure";
  case 2:
    return "conflict";
  case 3:
    return "tie";
  case 4:
    return "no-change";
  default:
    return "unknown";
  }
}

std::string
OperatorExplanationManager::get_operator_name(Symbol *op_sym) const {
  if (!op_sym) {
    return "";
  }
  Symbol *name_sym = find_name_of_object(my_agent, op_sym);
  if (name_sym) {
    return std::string(name_sym->to_string());
  }
  return std::string(op_sym->to_string());
}

std::string OperatorExplanationManager::get_rule_name(preference *pref) const {
  if (pref && pref->inst && pref->inst->prod_name) {
    return std::string(pref->inst->prod_name->to_string());
  }
  return "";
}

void OperatorExplanationManager::record_conditions(int64_t candidate_id,
                                                   preference *prop_pref) {
  if (!prop_pref || !prop_pref->inst) {
    return;
  }

  /* The symbol a field of an instantiated condition matched, from its equality
     test. The condition holds a reference to it. */
  auto matched = [](test t) {
    return (t && t->eq_test)
               ? std::string(t->eq_test->data.referent->to_string())
               : std::string();
  };

  /* Only positive conditions: a negation succeeded because no WME matched.
     The WME itself (cond->bt.wme_) must not be read here: instantiations at
     the top level hold no reference to it, so it can be freed or reused while
     their preference is still in the slot. */
  for (condition *cond = prop_pref->inst->top_of_instantiated_conditions; cond;
       cond = cond->next) {
    if (cond->type != POSITIVE_CONDITION) {
      continue;
    }
    std::string wid = matched(cond->data.tests.id_test);
    std::string wattr = matched(cond->data.tests.attr_test);
    std::string wval = matched(cond->data.tests.value_test);

    stmts->condition_insert->bind_int(1, candidate_id);
    stmts->condition_insert->bind_int(2, 0);
    stmts->condition_insert->bind_text_transient(3, wid.c_str());
    stmts->condition_insert->bind_text_transient(4, wattr.c_str());
    stmts->condition_insert->bind_text_transient(5, wval.c_str());
    stmts->condition_insert->execute(soar_module::op_reinit);
  }
}

std::string OperatorExplanationManager::get_elimination_reason(
    preference *loser_pref, preference *winner_pref, slot *s) const {
  if (!loser_pref) {
    return "";
  }

  Symbol *loser_val = loser_pref->value;
  Symbol *winner_val = winner_pref ? winner_pref->value : nullptr;

  /* Check reject */
  for (preference *p = s->preferences[2]; p; p = p->next) {
    if (p->value == loser_val) {
      return std::string("reject [") + get_rule_name(p) + "]";
    }
  }
  /* Check prohibit */
  for (preference *p = s->preferences[3]; p; p = p->next) {
    if (p->value == loser_val) {
      return std::string("prohibit [") + get_rule_name(p) + "]";
    }
  }
  /* Check better (binary): if there is a better(winner > loser) */
  for (preference *p = s->preferences[11]; p; p = p->next) {
    if (p->value == winner_val && p->referent == loser_val) {
      return std::string("dominated: better(") + get_operator_name(winner_val) +
             " > " + get_operator_name(loser_val) + ") [" + get_rule_name(p) +
             "]";
    }
  }
  /* Check worse (binary): if there is a worse(loser < winner) */
  for (preference *p = s->preferences[12]; p; p = p->next) {
    if (p->value == loser_val && p->referent == winner_val) {
      return std::string("dominated: worse(") + get_operator_name(loser_val) +
             " < " + get_operator_name(winner_val) + ") [" + get_rule_name(p) +
             "]";
    }
  }
  /* Check best: loser was not given best, but winner was */
  if (winner_val) {
    bool winner_has_best = false;
    bool loser_has_best = false;
    for (preference *p = s->preferences[7]; p; p = p->next) {
      if (p->value == winner_val)
        winner_has_best = true;
      if (p->value == loser_val)
        loser_has_best = true;
    }
    if (winner_has_best && !loser_has_best) {
      return std::string("not-best: winner has best preference");
    }
  }

  if (winner_val) {
    return std::string("selection (indifferent or tie-breaking)");
  }
  return "impasse";
}

/* -----------------------------------------------------------------------
   record_decision  — main hook called from decide_context_slot()
   ----------------------------------------------------------------------- */

void OperatorExplanationManager::record_decision(agent *thisAgent, slot *s,
                                                 Symbol *goal,
                                                 preference *winner,
                                                 byte impasse_type) {
  if (!stmts || (!track_all_operators && tracked_names.empty())) {
    return;
  }

  /* Skip trivial decisions: exactly one proposed candidate, cleanly
   * selected with no impasse. There is nothing to explain when nothing
   * was actually competing, so recording these has no explanatory value
   * -- but unconditionally recording them is not just wasted effort, it's
   * a real hazard: an idle/no-op operator (e.g. a "wait" operator with a
   * single acceptable preference, re-proposed every decision cycle while
   * the agent has nothing to do) can drive thousands of decision cycles
   * per second. With track-all enabled, that floods the (in-memory,
   * synchronous) SQLite explanation DB with inserts faster than they can
   * be written, starving the kernel's command-processing thread --
   * observed in practice as multi-second-to-indefinite hangs on any SML
   * command (including subsequent 'explain' calls) and unbounded RSS
   * growth while the agent is otherwise idle. impasse_type 0 is
   * NONE_IMPASSE_TYPE (constants.h) -- a real impasse (tie, conflict,
   * etc.) with only one *remaining* candidate is still recorded, since
   * that IS explanatory (why did the others get eliminated).
   */
  if (winner && impasse_type == 0 && s->preferences[0] &&
      !s->preferences[0]->next) {
    return;
  }

  /* Determine if any candidate (or winner) has a tracked name */
  bool relevant = false;
  if (winner && is_tracked(get_operator_name(winner->value))) {
    relevant = true;
  }
  if (!relevant) {
    for (preference *p = s->preferences[0]; p; p = p->next) {
      if (is_tracked(get_operator_name(p->value))) {
        relevant = true;
        break;
      }
    }
  }
  if (!relevant) {
    return;
  }

  /* ----- Insert decisions row ----- */
  std::string state_str = goal ? std::string(goal->to_string()) : "";
  std::string winner_name = winner ? get_operator_name(winner->value) : "";
  std::string winner_opid =
      winner ? std::string(winner->value->to_string()) : "";
  std::string winner_rule = get_rule_name(winner);
  const char *imp_str = impasse_type_name(impasse_type);

  int64_t goal_level = goal ? static_cast<int64_t>(goal->id->level) : -1;

  stmts->decision_insert->bind_int(
      1, static_cast<int64_t>(thisAgent->d_cycle_count));
  stmts->decision_insert->bind_int(2, goal_level);
  stmts->decision_insert->bind_text_transient(3, state_str.c_str());
  if (winner) {
    stmts->decision_insert->bind_text_transient(4, winner_name.c_str());
    stmts->decision_insert->bind_text_transient(5, winner_opid.c_str());
    stmts->decision_insert->bind_text_transient(6, winner_rule.c_str());
  } else {
    stmts->decision_insert->bind_null(4);
    stmts->decision_insert->bind_null(5);
    stmts->decision_insert->bind_null(6);
  }
  stmts->decision_insert->bind_text_transient(7, imp_str);
  stmts->decision_insert->execute(soar_module::op_reinit);

  int64_t decision_id = db->last_insert_rowid();

  /* ----- Insert candidate rows ----- */
  for (preference *p = s->preferences[0]; p; p = p->next) {
    bool is_win = (winner && p->value == winner->value);
    std::string op_id_str = std::string(p->value->to_string());
    std::string op_nm = get_operator_name(p->value);
    std::string rule_nm = get_rule_name(p);
    std::string elim_str = is_win ? "" : get_elimination_reason(p, winner, s);

    stmts->candidate_insert->bind_int(1, decision_id);
    stmts->candidate_insert->bind_text_transient(2, op_id_str.c_str());
    stmts->candidate_insert->bind_text_transient(
        3, op_nm.empty() ? nullptr : op_nm.c_str());
    stmts->candidate_insert->bind_text_transient(
        4, rule_nm.empty() ? nullptr : rule_nm.c_str());
    stmts->candidate_insert->bind_int(5, is_win ? 1 : 0);
    stmts->candidate_insert->bind_text_transient(
        6, elim_str.empty() ? nullptr : elim_str.c_str());
    stmts->candidate_insert->execute(soar_module::op_reinit);

    int64_t candidate_id = db->last_insert_rowid();
    record_conditions(candidate_id, p);
  }

  /* ----- Insert selection preference rows -----
     Every preference in the slot except acceptables, which are the
     candidates above. The ones chunking uses (OSK) are flagged. */
  for (preference *p = s->all_preferences; p; p = p->all_of_slot_next) {
    if (!p->value || p->type == ACCEPTABLE_PREFERENCE_TYPE) {
      continue;
    }
    bool in_osk = false;
    for (cons *c = s->OSK_prefs; c; c = c->rest) {
      if (c->first == p) {
        in_osk = true;
        break;
      }
    }

    /* A numeric-indifferent preference keeps its value in the referent */
    bool is_numeric = (p->type == NUMERIC_INDIFFERENT_PREFERENCE_TYPE);
    double numeric = 0.0;
    bool has_numeric =
        is_numeric && p->referent && get_symbol_value(p->referent, numeric);

    const char *ptype = preference_type_name(static_cast<byte>(p->type));
    std::string val_id = std::string(p->value->to_string());
    std::string val_nm = get_operator_name(p->value);
    std::string ref_id = (p->referent && !is_numeric)
                             ? std::string(p->referent->to_string())
                             : "";
    std::string ref_nm =
        (p->referent && !is_numeric) ? get_operator_name(p->referent) : "";
    std::string rule_nm = get_rule_name(p);

    stmts->preference_insert->bind_int(1, decision_id);
    stmts->preference_insert->bind_text_transient(2, ptype);
    stmts->preference_insert->bind_text_transient(3, val_id.c_str());
    stmts->preference_insert->bind_text_transient(
        4, val_nm.empty() ? nullptr : val_nm.c_str());
    stmts->preference_insert->bind_text_transient(
        5, ref_id.empty() ? nullptr : ref_id.c_str());
    stmts->preference_insert->bind_text_transient(
        6, ref_nm.empty() ? nullptr : ref_nm.c_str());
    stmts->preference_insert->bind_text_transient(
        7, rule_nm.empty() ? nullptr : rule_nm.c_str());
    if (has_numeric) {
      stmts->preference_insert->bind_double(8, numeric);
    } else {
      stmts->preference_insert->bind_null(8);
    }
    stmts->preference_insert->bind_int(9, in_osk ? 1 : 0);
    stmts->preference_insert->execute(soar_module::op_reinit);
  }
}

/* -----------------------------------------------------------------------
   The window of 'explain operator': which recorded decisions it shows, and
   what lies outside it. The output of a long run can be very large, so it
   shows the most recent ones and says where the others are.
   ----------------------------------------------------------------------- */

namespace {

/* One recorded decision in which an operator was a candidate or the winner */
struct DecisionRow {
  int64_t id = 0;
  int64_t cycle = 0;
  int64_t level = 0;
  std::string state_id;
  bool has_winner = false;
  std::string winner_name; /* empty with no winner: an impasse */
  std::string winner_op_id;
  std::string winner_rule;
  std::string impasse;
};

/* A part of the recorded decisions: how many, and in how many the operator
   was selected */
struct DecisionCount {
  int64_t decisions = 0;
  int64_t selected = 0;
  int64_t first_cycle = -1;
  int64_t last_cycle = -1;
  int64_t last_selected_cycle = -1;

  void add(const DecisionRow &d, const std::string &name) {
    if (decisions++ == 0) {
      first_cycle = d.cycle;
    }
    last_cycle = d.cycle;
    if (d.has_winner && d.winner_name == name) {
      selected++;
      last_selected_cycle = d.cycle;
    }
  }

  json to_json() const {
    json j = {{"decisions", decisions},
              {"selected", selected},
              {"first_cycle", first_cycle},
              {"last_cycle", last_cycle}};
    j["last_selected_cycle"] =
        last_selected_cycle >= 0 ? json(last_selected_cycle) : json(nullptr);
    return j;
  }
};

struct DecisionSelection {
  std::vector<DecisionRow> shown; /* in the order they were recorded */
  DecisionCount all;              /* every recorded decision */
  DecisionCount before_start;     /* before --start */
  DecisionCount earlier;          /* within --start/--stop, before the shown */
  DecisionCount later;            /* after --stop */
  DecisionCount prior;      /* the kPriorCycles cycles before the shown ones */
  bool cut_by_size = false; /* the size limit showed fewer than --last */
};

std::vector<DecisionRow> recorded_decisions(OpExpl_Statement_Container *stmts,
                                            const std::string &name) {
  std::vector<DecisionRow> rows;
  soar_module::sqlite_statement *q = stmts->decision_get_by_name;
  q->bind_text_transient(1, name.c_str());
  q->bind_text_transient(2, name.c_str());
  while (q->execute() == soar_module::row) {
    DecisionRow d;
    d.id = q->column_int(0);
    d.cycle = q->column_int(1);
    d.level = q->column_int(2);
    const char *text = q->column_text(3);
    d.state_id = text ? text : "";
    text = q->column_text(4);
    d.has_winner = text != nullptr;
    d.winner_name = text ? text : "";
    text = q->column_text(5);
    d.winner_op_id = text ? text : "";
    text = q->column_text(6);
    d.winner_rule = text ? text : "";
    text = q->column_text(7);
    d.impasse = text ? text : "";
    rows.push_back(std::move(d));
  }
  q->reinitialize();
  return rows;
}

/* The first of the decisions range[first..] that fit into max_chars, counted
   back from the most recent one in whole cycles. The most recent cycle always
   fits. */
size_t
first_that_fits(const std::vector<const DecisionRow *> &range, size_t first,
                int64_t max_chars,
                const std::function<size_t(const DecisionRow &)> &size_of) {
  size_t used = 0;
  size_t shown_from = range.size();
  while (shown_from > first) {
    size_t from = shown_from - 1;
    size_t cycle_chars = size_of(*range[from]);
    while (from > first && range[from - 1]->cycle == range[from]->cycle) {
      cycle_chars += size_of(*range[--from]);
    }
    if (used > 0 && used + cycle_chars > static_cast<size_t>(max_chars)) {
      break;
    }
    used += cycle_chars;
    shown_from = from;
  }
  return shown_from;
}

DecisionSelection
select_decisions(const std::vector<DecisionRow> &rows, const std::string &name,
                 const OperatorDecisionWindow &w,
                 const std::function<size_t(const DecisionRow &)> &size_of) {
  DecisionSelection sel;
  std::vector<const DecisionRow *> range;
  for (const DecisionRow &d : rows) {
    sel.all.add(d, name);
    if (w.start >= 0 && d.cycle < w.start) {
      sel.before_start.add(d, name);
    } else if (w.stop >= 0 && d.cycle > w.stop) {
      sel.later.add(d, name);
    } else {
      range.push_back(&d);
    }
  }

  size_t first = 0;
  if (w.last > 0 && range.size() > static_cast<size_t>(w.last)) {
    first = range.size() - static_cast<size_t>(w.last);
    /* never split a cycle, so that paging back with --stop loses nothing */
    while (first > 0 && range[first - 1]->cycle == range[first]->cycle) {
      first--;
    }
  }
  if (w.max_chars > 0) {
    size_t fits = first_that_fits(range, first, w.max_chars, size_of);
    sel.cut_by_size = fits > first;
    first = fits;
  }
  for (size_t i = 0; i < range.size(); i++) {
    if (i < first) {
      sel.earlier.add(*range[i], name);
    } else {
      sel.shown.push_back(*range[i]);
    }
  }

  if (!sel.shown.empty()) {
    int64_t from = sel.shown.front().cycle;
    for (const DecisionRow &d : rows) {
      if (d.cycle < from &&
          d.cycle >= from - OperatorDecisionWindow::kPriorCycles) {
        sel.prior.add(d, name);
      }
    }
  }
  return sel;
}

/* The command that shows another part of the recorded decisions */
std::string page_command(const std::string &name, int64_t start, int64_t stop,
                         const OperatorDecisionWindow &w, bool as_json) {
  std::string cmd = "explain operator " + name;
  if (start >= 0) {
    cmd += " --start " + std::to_string(start);
  }
  if (stop >= 0) {
    cmd += " --stop " + std::to_string(stop);
  }
  /* a window without a size limit comes from a given --last */
  if (w.max_chars == 0) {
    cmd += " --last " + std::to_string(w.last);
  }
  if (as_json) {
    cmd += " --json";
  }
  return cmd;
}

std::string cycles(const DecisionCount &c) {
  return c.first_cycle == c.last_cycle
             ? "cycle " + std::to_string(c.first_cycle)
             : "cycles " + std::to_string(c.first_cycle) + "-" +
                   std::to_string(c.last_cycle);
}

/* What an earlier, a skipped or a later part holds, in one sentence */
std::string part_summary(const DecisionCount &c) {
  std::string s = std::to_string(c.decisions) + " decision" +
                  (c.decisions == 1 ? "" : "s") + " in " + cycles(c) +
                  ", selected in " + std::to_string(c.selected);
  if (c.last_selected_cycle >= 0) {
    s += ", last selected at cycle " + std::to_string(c.last_selected_cycle);
  }
  return s;
}

/* An operator in a preference line, as in the candidate lines: "pour (O4)",
   or the identifier alone when it has no name. Several candidates can share a
   name, so the name alone does not say which one the preference is about. */
std::string operator_label(const char *id, const char *name) {
  std::string id_str = id ? id : "?";
  if (!name || id_str == name) {
    return id_str;
  }
  return std::string(name) + " (" + id_str + ")";
}

/* The summary that comes before the decisions: all recorded decisions, the
   ones shown, and the commands for the others */
std::string summary_text(const DecisionSelection &sel, const std::string &name,
                         const OperatorDecisionWindow &w) {
  std::string out = "Operator '" + name + "': " + part_summary(sel.all) + ".\n";
  std::string range;
  if (w.start >= 0 || w.stop >= 0) {
    range = "In cycles " +
            (w.start >= 0 ? std::to_string(w.start) : std::string("0")) + "-" +
            (w.stop >= 0 ? std::to_string(w.stop) : std::string("now")) + ": ";
  }
  if (sel.shown.empty()) {
    out += range.empty() ? "No decisions to show.\n"
                         : range + "no decisions with this operator.\n";
  } else {
    DecisionCount shown;
    for (const DecisionRow &d : sel.shown) {
      shown.add(d, name);
    }
    std::string which = sel.earlier.decisions > 0
                            ? "the last " + std::to_string(shown.decisions)
                            : "all " + std::to_string(shown.decisions);
    out += (range.empty() ? "Showing " : range + "showing ") + which + " (" +
           cycles(shown) + ")";
    if (sel.cut_by_size) {
      out += ", as many as fit in " + std::to_string(w.max_chars) +
             " characters (--last <n> sets the number)";
    }
    out += ".\n";
  }
  if (sel.earlier.decisions > 0) {
    int64_t from = sel.shown.front().cycle;
    out += "Earlier: " + part_summary(sel.earlier) + ". In the " +
           std::to_string(OperatorDecisionWindow::kPriorCycles) +
           " cycles before cycle " + std::to_string(from) + ": " +
           std::to_string(sel.prior.decisions) + " decision" +
           (sel.prior.decisions == 1 ? "" : "s") + ", selected in " +
           std::to_string(sel.prior.selected) +
           ". Next: " + page_command(name, w.start, from - 1, w, false) +
           " (--last 0 shows all)\n";
  }
  if (sel.before_start.decisions > 0) {
    out += "Before cycle " + std::to_string(w.start) + ": " +
           part_summary(sel.before_start) +
           ". Show them: " + page_command(name, -1, w.start - 1, w, false) +
           "\n";
  }
  if (sel.later.decisions > 0) {
    out += "After cycle " + std::to_string(w.stop) + ": " +
           part_summary(sel.later) +
           ". Show them: " + page_command(name, w.stop + 1, -1, w, false) +
           "\n";
  }
  return out;
}

/* Appends printf-formatted text */
__attribute__((format(printf, 2, 3))) void appendf(std::string &out,
                                                   const char *format, ...) {
  va_list args;
  va_start(args, format);
  va_list measure;
  va_copy(measure, args);
  int length = std::vsnprintf(nullptr, 0, format, measure);
  va_end(measure);
  if (length > 0) {
    size_t end = out.size();
    out.resize(end + length + 1);
    std::vsnprintf(&out[end], length + 1, format, args);
    out.resize(end + length);
  }
  va_end(args);
}

/* One decision in the text form of 'explain operator' */
std::string decision_text(OpExpl_Statement_Container *stmts,
                          const DecisionRow &d) {
  std::string out;
  appendf(out, "\n=== Decision at cycle %lld  [level %lld, state %s] ===\n",
          static_cast<long long>(d.cycle), static_cast<long long>(d.level),
          d.state_id.empty() ? "?" : d.state_id.c_str());

  if (d.has_winner) {
    appendf(out, "  WINNER: %s (%s)  [%s]\n", d.winner_name.c_str(),
            d.winner_op_id.empty() ? "?" : d.winner_op_id.c_str(),
            d.winner_rule.empty() ? "unknown rule" : d.winner_rule.c_str());
  } else {
    appendf(out, "  IMPASSE: %s\n",
            d.impasse.empty() ? "?" : d.impasse.c_str());
  }

  /* Candidates */
  stmts->candidate_get_by_decision->bind_int(1, d.id);
  while (stmts->candidate_get_by_decision->execute() == soar_module::row) {
    int64_t cand_id = stmts->candidate_get_by_decision->column_int(0);
    const char *op_id = stmts->candidate_get_by_decision->column_text(1);
    const char *op_nm = stmts->candidate_get_by_decision->column_text(2);
    const char *rule_nm = stmts->candidate_get_by_decision->column_text(3);
    int64_t is_win = stmts->candidate_get_by_decision->column_int(4);
    const char *elim = stmts->candidate_get_by_decision->column_text(5);

    if (is_win) {
      appendf(out, "\n  [WINNER]  %s (%s)  proposed by: %s\n",
              op_nm ? op_nm : op_id, op_id, rule_nm ? rule_nm : "?");
    } else {
      appendf(out, "\n  [LOSER]   %s (%s)  proposed by: %s\n",
              op_nm ? op_nm : op_id, op_id, rule_nm ? rule_nm : "?");
      if (elim) {
        appendf(out, "            eliminated: %s\n", elim);
      }
    }

    /* LHS conditions */
    stmts->condition_get_by_candidate->bind_int(1, cand_id);
    bool first_cond = true;
    while (stmts->condition_get_by_candidate->execute() == soar_module::row) {
      int64_t is_neg = stmts->condition_get_by_candidate->column_int(0);
      const char *w_id = stmts->condition_get_by_candidate->column_text(1);
      const char *w_attr = stmts->condition_get_by_candidate->column_text(2);
      const char *w_val = stmts->condition_get_by_candidate->column_text(3);

      if (first_cond) {
        appendf(out, "            LHS matched:\n");
        first_cond = false;
      }
      if (is_neg) {
        appendf(out, "              -(%s ^%s %s)\n", w_id ? w_id : "?",
                w_attr ? w_attr : "?", w_val ? w_val : "?");
      } else {
        appendf(out, "              (%s ^%s %s)\n", w_id ? w_id : "?",
                w_attr ? w_attr : "?", w_val ? w_val : "?");
      }
    }
    stmts->condition_get_by_candidate->reinitialize();
  }
  stmts->candidate_get_by_decision->reinitialize();

  /* Selection preferences */
  stmts->preference_get_by_decision->bind_int(1, d.id);
  bool first_pref = true;
  while (stmts->preference_get_by_decision->execute() == soar_module::row) {
    const char *ptype = stmts->preference_get_by_decision->column_text(0);
    const char *val_id = stmts->preference_get_by_decision->column_text(1);
    const char *val_nm = stmts->preference_get_by_decision->column_text(2);
    const char *ref_id = stmts->preference_get_by_decision->column_text(3);
    const char *ref_nm = stmts->preference_get_by_decision->column_text(4);
    const char *rule_nm = stmts->preference_get_by_decision->column_text(5);
    bool has_numeric = stmts->preference_get_by_decision->column_type(6) !=
                       soar_module::null_t;
    double numeric = stmts->preference_get_by_decision->column_double(6);
    const char *osk_mark =
        stmts->preference_get_by_decision->column_int(7) ? "  (OSK)" : "";

    if (first_pref) {
      appendf(out, "\n  Selection preferences:\n");
      first_pref = false;
    }

    std::string value = operator_label(val_id, val_nm);
    if (ref_id) {
      std::string referent = operator_label(ref_id, ref_nm);
      appendf(out, "    %s(%s, %s)  [%s]%s\n", ptype ? ptype : "?",
              value.c_str(), referent.c_str(), rule_nm ? rule_nm : "?",
              osk_mark);
    } else if (has_numeric) {
      appendf(out, "    %s(%s, %f)  [%s]%s\n", ptype ? ptype : "?",
              value.c_str(), numeric, rule_nm ? rule_nm : "?", osk_mark);
    } else {
      appendf(out, "    %s(%s)  [%s]%s\n", ptype ? ptype : "?", value.c_str(),
              rule_nm ? rule_nm : "?", osk_mark);
    }
  }
  stmts->preference_get_by_decision->reinitialize();
  return out;
}

/* One decision in the JSON form of 'explain operator' */
json decision_json(OpExpl_Statement_Container *stmts, const DecisionRow &d) {
  json decision;
  decision["cycle"] = d.cycle;
  decision["level"] = d.level;
  decision["state_id"] = d.state_id;

  if (d.has_winner) {
    decision["winner"] = {{"name", d.winner_name},
                          {"op_id", d.winner_op_id},
                          {"rule", d.winner_rule}};
  } else {
    decision["impasse"] = d.impasse;
  }

  /* Candidates */
  json candidates = json::array();
  stmts->candidate_get_by_decision->bind_int(1, d.id);
  while (stmts->candidate_get_by_decision->execute() == soar_module::row) {
    int64_t cand_id = stmts->candidate_get_by_decision->column_int(0);
    const char *op_id = stmts->candidate_get_by_decision->column_text(1);
    const char *op_nm = stmts->candidate_get_by_decision->column_text(2);
    const char *rule_nm = stmts->candidate_get_by_decision->column_text(3);
    int64_t is_win = stmts->candidate_get_by_decision->column_int(4);
    const char *elim = stmts->candidate_get_by_decision->column_text(5);

    json cand;
    cand["name"] = op_nm ? op_nm : (op_id ? op_id : "");
    cand["op_id"] = op_id ? op_id : "";
    cand["proposal_rule"] = rule_nm ? rule_nm : "";
    cand["is_winner"] = (is_win != 0);
    if (!is_win && elim) {
      cand["elimination"] = elim;
    }

    /* LHS conditions */
    json conditions = json::array();
    stmts->condition_get_by_candidate->bind_int(1, cand_id);
    while (stmts->condition_get_by_candidate->execute() == soar_module::row) {
      int64_t is_neg = stmts->condition_get_by_candidate->column_int(0);
      const char *w_id = stmts->condition_get_by_candidate->column_text(1);
      const char *w_attr = stmts->condition_get_by_candidate->column_text(2);
      const char *w_val = stmts->condition_get_by_candidate->column_text(3);

      conditions.push_back({{"negated", is_neg != 0},
                            {"id", w_id ? w_id : ""},
                            {"attr", w_attr ? w_attr : ""},
                            {"value", w_val ? w_val : ""}});
    }
    stmts->condition_get_by_candidate->reinitialize();
    cand["conditions"] = std::move(conditions);

    candidates.push_back(std::move(cand));
  }
  stmts->candidate_get_by_decision->reinitialize();
  decision["candidates"] = std::move(candidates);

  /* Selection preferences */
  json preferences = json::array();
  stmts->preference_get_by_decision->bind_int(1, d.id);
  while (stmts->preference_get_by_decision->execute() == soar_module::row) {
    const char *ptype = stmts->preference_get_by_decision->column_text(0);
    const char *val_id = stmts->preference_get_by_decision->column_text(1);
    const char *val_nm = stmts->preference_get_by_decision->column_text(2);
    const char *ref_id = stmts->preference_get_by_decision->column_text(3);
    const char *ref_nm = stmts->preference_get_by_decision->column_text(4);
    const char *rule_nm = stmts->preference_get_by_decision->column_text(5);

    json pref;
    pref["type"] = ptype ? ptype : "";
    pref["value_id"] = val_id ? val_id : "";
    pref["value_name"] = val_nm ? val_nm : "";
    if (ref_id && ref_id[0] != '\0') {
      pref["referent_id"] = ref_id;
      pref["referent_name"] = ref_nm ? ref_nm : "";
    }
    if (stmts->preference_get_by_decision->column_type(6) !=
        soar_module::null_t) {
      pref["numeric_value"] =
          stmts->preference_get_by_decision->column_double(6);
    }
    pref["rule"] = rule_nm ? rule_nm : "";
    pref["osk"] = stmts->preference_get_by_decision->column_int(7) != 0;

    preferences.push_back(std::move(pref));
  }
  stmts->preference_get_by_decision->reinitialize();
  decision["preferences"] = std::move(preferences);
  return decision;
}

} // namespace

/* -----------------------------------------------------------------------
   print_decisions  — output for 'explain operator <name>'
   ----------------------------------------------------------------------- */

void OperatorExplanationManager::print_decisions(
    agent *thisAgent, const std::string &name,
    const OperatorDecisionWindow &window) const {
  if (!stmts) {
    thisAgent->outputManager->printa_sf(
        thisAgent,
        "No explanation data recorded yet.  Use 'explain track-operator %s' "
        "first.\n",
        name.c_str());
    return;
  }

  std::vector<DecisionRow> rows = recorded_decisions(stmts, name);
  if (rows.empty()) {
    thisAgent->outputManager->printa_sf(
        thisAgent,
        "No decisions recorded for operator '%s'.\n"
        "  Make sure 'explain track-operator %s' was called before running.\n",
        name.c_str(), name.c_str());
    return;
  }
  DecisionSelection sel =
      select_decisions(rows, name, window, [this](const DecisionRow &d) {
        return decision_text(stmts, d).size();
      });
  std::string summary = summary_text(sel, name, window);
  thisAgent->outputManager->printa_sf(thisAgent, "%s", summary.c_str());

  for (const DecisionRow &d : sel.shown) {
    std::string decision = decision_text(stmts, d);
    thisAgent->outputManager->printa_sf(thisAgent, "%s", decision.c_str());
  }
}

/* -----------------------------------------------------------------------
   select  — read-only access for other explanation commands
   ----------------------------------------------------------------------- */

json OperatorExplanationManager::select(const std::string &sql,
                                        const json &args) const {
  json rows = json::array();
  if (!stmts || db->get_status() != soar_module::connected) {
    return rows;
  }
  sqlite3_stmt *st = nullptr;
  if (sqlite3_prepare_v2(db->get_db(), sql.c_str(), -1, &st, nullptr) !=
      SQLITE_OK) {
    sqlite3_finalize(st);
    return rows;
  }
  int param = 1;
  for (const auto &a : args) {
    if (a.is_number_integer()) {
      sqlite3_bind_int64(st, param, a.get<int64_t>());
    } else if (a.is_number()) {
      sqlite3_bind_double(st, param, a.get<double>());
    } else if (a.is_string()) {
      sqlite3_bind_text(st, param, a.get<std::string>().c_str(), -1,
                        SQLITE_TRANSIENT);
    } else {
      sqlite3_bind_null(st, param);
    }
    param++;
  }
  while (sqlite3_step(st) == SQLITE_ROW) {
    json row = json::object();
    for (int c = 0; c < sqlite3_column_count(st); c++) {
      const char *name = sqlite3_column_name(st, c);
      switch (sqlite3_column_type(st, c)) {
      case SQLITE_INTEGER:
        row[name] = static_cast<int64_t>(sqlite3_column_int64(st, c));
        break;
      case SQLITE_FLOAT:
        row[name] = sqlite3_column_double(st, c);
        break;
      case SQLITE_NULL:
        row[name] = nullptr;
        break;
      default:
        row[name] = std::string(
            reinterpret_cast<const char *>(sqlite3_column_text(st, c)));
      }
    }
    rows.push_back(std::move(row));
  }
  sqlite3_finalize(st);
  return rows;
}

/* -----------------------------------------------------------------------
   print_decisions_json  — JSON output for 'explain operator <name> --json'
   ----------------------------------------------------------------------- */

void OperatorExplanationManager::print_decisions_json(
    agent *thisAgent, const std::string &name,
    const OperatorDecisionWindow &window) const {
  if (!stmts) {
    thisAgent->outputManager->printa_sf(
        thisAgent,
        "{\"decisions\":[],\"error\":\"No explanation data recorded yet.\"}");
    return;
  }

  json root;
  root["operator"] = name;
  root["decisions"] = json::array();

  std::vector<DecisionRow> rows = recorded_decisions(stmts, name);
  DecisionSelection sel =
      select_decisions(rows, name, window, [this](const DecisionRow &d) {
        return decision_json(stmts, d).dump().size();
      });
  if (!rows.empty()) {
    root["recorded"] = sel.all.to_json();
    json win = {{"last", window.last}, {"shown", sel.shown.size()}};
    win["max_chars"] =
        window.max_chars > 0 ? json(window.max_chars) : json(nullptr);
    win["cut_by_size"] = sel.cut_by_size;
    win["start"] = window.start >= 0 ? json(window.start) : json(nullptr);
    win["stop"] = window.stop >= 0 ? json(window.stop) : json(nullptr);
    win["first_cycle"] =
        sel.shown.empty() ? json(nullptr) : json(sel.shown.front().cycle);
    win["last_cycle"] =
        sel.shown.empty() ? json(nullptr) : json(sel.shown.back().cycle);
    root["window"] = std::move(win);
    if (sel.earlier.decisions > 0) {
      int64_t from = sel.shown.front().cycle;
      json earlier = sel.earlier.to_json();
      earlier["prior_cycles"] = OperatorDecisionWindow::kPriorCycles;
      earlier["prior_decisions"] = sel.prior.decisions;
      earlier["prior_selected"] = sel.prior.selected;
      earlier["next"] =
          page_command(name, window.start, from - 1, window, true);
      root["earlier"] = std::move(earlier);
    }
    if (sel.before_start.decisions > 0) {
      json before = sel.before_start.to_json();
      before["next"] = page_command(name, -1, window.start - 1, window, true);
      root["before_start"] = std::move(before);
    }
    if (sel.later.decisions > 0) {
      json later = sel.later.to_json();
      later["next"] = page_command(name, window.stop + 1, -1, window, true);
      root["later"] = std::move(later);
    }
  }

  for (const DecisionRow &d : sel.shown) {
    root["decisions"].push_back(decision_json(stmts, d));
  }

  if (rows.empty()) {
    root["error"] =
        std::string("No decisions recorded for operator '") + name + "'";
  }

  std::string output = root.dump();
  thisAgent->outputManager->printa_sf(thisAgent, "%s", output.c_str());
}
