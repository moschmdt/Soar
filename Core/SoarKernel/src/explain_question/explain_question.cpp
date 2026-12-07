/*************************************************************************
 * PLEASE SEE THE FILE "license.txt" (INCLUDED WITH THIS SOFTWARE PACKAGE)
 * FOR LICENSE AND COPYRIGHT INFORMATION.
 *************************************************************************/

#include "explain_question.h"

#include "embedding_linker.h"

#include "agent.h"
#include "episodic_memory.h"
#include "instantiation.h"
#include "operator_explanation.h"
#include "preference.h"
#include "production.h"
#include "rhs.h"
#include "rhs_functions.h"
#include "semantic_memory.h"
#include "slot.h"
#include "symbol.h"
#include "working_memory.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <functional>
#include <iterator>
#include <set>
#include <sstream>
#include <tuple>

namespace soar {
namespace explain {

namespace {

using json = nlohmann::json;

double round4(double x) { return std::round(x * 10000.0) / 10000.0; }

/* Identifier a WME value points to; acceptable preferences print as "O2 +" */
std::string target(const std::string &value) {
  std::string v = value;
  if (v.size() > 2 && v.compare(v.size() - 2, 2, " +") == 0) {
    v.resize(v.size() - 2);
  }
  if (v.size() < 2 || v[0] < 'A' || v[0] > 'Z') {
    return "";
  }
  for (size_t i = 1; i < v.size(); i++) {
    if (v[i] < '0' || v[i] > '9') {
      return "";
    }
  }
  return v;
}

json path_json(const Path &path) { return json(path); }

std::string path_string(const Path &path) {
  std::string s;
  for (const auto &a : path) {
    s += (s.empty() ? "" : ".") + a;
  }
  return s;
}

} // namespace

/* ---------- Datamap ---------- */

bool Datamap::parse(const std::string &json_text, int max_depth,
                    std::string &error) {
  json project = json::parse(json_text, nullptr, false);
  if (project.is_discarded() || !project.contains("datamap")) {
    error = "The datamap is not a VisualSoar project (.vsa.json).";
    return false;
  }
  const json &dm = project["datamap"];
  if (!dm.contains("rootId") || !dm.contains("vertices")) {
    error = "The datamap has no rootId or vertices.";
    return false;
  }
  std::map<std::string, const json *> vertices;
  for (const auto &v : dm["vertices"]) {
    vertices[v.value("id", "")] = &v;
  }

  struct Entry {
    std::set<std::string> choices;
    std::set<std::string> comments;
  };
  std::map<Path, Entry> merged;

  /* All attribute paths from the root up to max_depth, merged per path */
  std::function<void(const std::string &, const Path &,
                     const std::set<std::string> &)>
      walk = [&](const std::string &vid, const Path &path,
                 const std::set<std::string> &on_path) {
        auto vit = vertices.find(vid);
        if (vit == vertices.end() || !vit->second->contains("outEdges")) {
          return;
        }
        for (const auto &edge : (*vit->second)["outEdges"]) {
          std::string to = edge.value("toId", "");
          auto tit = vertices.find(to);
          if (tit == vertices.end()) {
            continue;
          }
          const json &t = *tit->second;
          Path p = path;
          p.push_back(edge.value("name", ""));
          Entry &entry = merged[p];
          if (t.contains("choices")) {
            for (const auto &c : t["choices"]) {
              entry.choices.insert(c.get<std::string>());
            }
          }
          std::string comment = edge.value("comment", "");
          if (!comment.empty()) {
            entry.comments.insert(comment);
          }
          if (t.value("type", "") == "SOAR_ID" && !on_path.count(to) &&
              static_cast<int>(p.size()) < max_depth) {
            std::set<std::string> next = on_path;
            next.insert(to);
            walk(to, p, next);
          }
        }
      };
  std::string root = dm["rootId"].get<std::string>();
  walk(root, Path(), std::set<std::string>{root});

  items.clear();
  for (const auto &kv : merged) {
    items.push_back({kv.first,
                     std::vector<std::string>(kv.second.choices.begin(),
                                              kv.second.choices.end()),
                     std::vector<std::string>(kv.second.comments.begin(),
                                              kv.second.comments.end())});
  }
  return true;
}

/* ---------- Matching and query ---------- */

std::vector<QueryPath> build_query(const std::vector<Mapping> &mappings) {
  using Key = std::tuple<Path, bool, std::string>;
  std::map<Key, double> best;
  for (const auto &m : mappings) {
    for (const auto &t : m.targets) {
      Key key{t.path, t.has_value, t.value};
      auto it = best.find(key);
      if (it == best.end() || it->second < m.score) {
        best[key] = m.score;
      }
    }
  }
  std::vector<QueryPath> query;
  for (const auto &kv : best) {
    query.push_back({std::get<0>(kv.first), std::get<1>(kv.first),
                     std::get<2>(kv.first), kv.second});
  }
  std::sort(query.begin(), query.end(),
            [](const QueryPath &a, const QueryPath &b) {
              return std::make_tuple(-a.score, a.path, a.value) <
                     std::make_tuple(-b.score, b.path, b.value);
            });
  return query;
}

/* ---------- Working memory ---------- */

WorkingMemoryIndex::WorkingMemoryIndex(agent *thisAgent) {
  std::vector<WmeRef> all;
  for (wme *w = thisAgent->all_wmes_in_rete; w; w = w->rete_next) {
    std::string id = w->id->to_string(true);
    std::string attr = w->attr->to_string(true);
    std::string value = w->value->to_string(true);
    if (w->acceptable) {
      value += " +";
    }
    all.push_back({id, attr, value, w->timetag, w});
  }
  std::sort(all.begin(), all.end(), [](const WmeRef &a, const WmeRef &b) {
    return a.timetag < b.timetag;
  });
  std::set<std::string> with_superstate;
  std::set<std::string> typed_state;
  for (const auto &r : all) {
    Key k{r.id, r.attr, r.value};
    refs[k] = r;
    out[r.id].push_back(k);
    if (r.attr == "superstate") {
      with_superstate.insert(r.id);
      if (r.value == "nil") {
        top = r.id;
      }
    } else if (r.attr == "type" && r.value == "state") {
      typed_state.insert(r.id);
    }
  }
  /* evaluate-operator operators have a ^superstate too */
  std::set_intersection(with_superstate.begin(), with_superstate.end(),
                        typed_state.begin(), typed_state.end(),
                        std::back_inserter(states));
  if (top.empty()) {
    top = "S1";
  }
}

std::vector<WmeRef> WorkingMemoryIndex::wmes_of(const std::string &id) const {
  std::vector<WmeRef> result;
  auto it = out.find(id);
  if (it != out.end()) {
    for (const auto &k : it->second) {
      result.push_back(refs.at(k));
    }
  }
  return result;
}

std::string WorkingMemoryIndex::name_of(const std::string &id) const {
  auto it = out.find(id);
  if (it != out.end()) {
    for (const auto &k : it->second) {
      if (k[1] == "name") {
        return k[2];
      }
    }
  }
  return "";
}

std::vector<WmeRef> WorkingMemoryIndex::follow(const Path &path,
                                               const std::string *value,
                                               bool all_states) const {
  struct Chain {
    std::string end; /* identifier reached, or empty */
    std::vector<Key> wmes;
  };
  static const std::vector<Key> none;
  auto entries = [&](const std::string &id) -> const std::vector<Key> & {
    auto it = out.find(id);
    return it == out.end() ? none : it->second;
  };

  std::vector<Chain> chains;
  for (const auto &s : all_states ? states : std::vector<std::string>{top}) {
    chains.push_back({s, {}});
  }
  for (const auto &attr : path) {
    std::vector<Chain> next;
    for (const auto &c : chains) {
      if (c.end.empty()) {
        continue;
      }
      for (const auto &e : entries(c.end)) {
        if (e[1] == attr) {
          Chain n{target(e[2]), c.wmes};
          n.wmes.push_back(e);
          next.push_back(n);
        }
      }
    }
    chains.swap(next);
  }
  if (value) {
    std::vector<Chain> kept;
    for (const auto &c : chains) {
      if (!c.wmes.empty() && c.wmes.back()[2] == *value) {
        kept.push_back(c);
      }
    }
    chains.swap(kept);
  }

  std::set<Key> found;
  for (const auto &c : chains) {
    found.insert(c.wmes.begin(), c.wmes.end());
  }
  /* constant attributes of the objects reached */
  for (const auto &c : chains) {
    if (c.end.empty()) {
      continue;
    }
    for (const auto &e : entries(c.end)) {
      if (target(e[2]).empty()) {
        found.insert(e);
      }
    }
  }
  /* identifiers stay resolvable: the ^name of every object involved */
  std::set<Key> named = found;
  for (const auto &k : found) {
    for (const auto &obj : {k[0], target(k[2])}) {
      if (obj.empty()) {
        continue;
      }
      for (const auto &e : entries(obj)) {
        if (e[1] == "name") {
          named.insert(e);
        }
      }
    }
  }

  std::vector<WmeRef> result;
  for (const auto &k : named) {
    result.push_back(refs.at(k));
  }
  std::sort(result.begin(), result.end(), [](const WmeRef &a, const WmeRef &b) {
    return a.timetag < b.timetag;
  });
  return result;
}

/* ---------- Evidence beyond working memory ---------- */

namespace {

const char *preference_name(int type) {
  static const char *const names[] = {"acceptable",      "require",
                                      "reject",          "prohibit",
                                      "reconsider",      "unary-indifferent",
                                      "unary-parallel",  "best",
                                      "worst",           "binary-indifferent",
                                      "binary-parallel", "better",
                                      "worse",           "numeric-indifferent"};
  return type >= 0 && type < 14 ? names[type] : "unknown";
}

std::string rule_name(const production *p) { return p->name->to_string(); }

/* The identity of a gold-trace element: its type and selector fields */
std::string element_key(const json &e) {
  static const std::map<std::string, std::vector<const char *>> selectors = {
      {"wme", {"id", "attr", "value"}},
      {"decision", {"cycle", "state"}},
      {"candidate", {"cycle", "state", "op"}},
      {"condition", {"cycle", "state", "op", "id", "attr", "value"}},
      {"decision-preference", {"row"}},
      {"preference", {"id", "attr", "pref", "value", "referent", "rule"}},
      {"rule", {"name"}},
      {"firing-count", {"rule"}},
      {"stat", {"name"}},
      {"aggregate", {"table", "agg", "field", "where"}},
      {"episode-wme", {"episode", "id", "attr", "value"}},
      {"smem-wme", {"lti", "attr", "value"}}};
  std::string type = e["type"].get<std::string>();
  json key = json::array({type});
  for (const char *field : selectors.at(type)) {
    key.push_back(e.value(field, json()));
  }
  return key.dump();
}

/* The evidence of one question, in the order found, each element once */
class Evidence {
public:
  bool add(json element, const char *via, const json &p) {
    if (!seen.insert(element_key(element)).second) {
      return false;
    }
    element["via"] = via;
    element["p"] = p;
    items.push_back(std::move(element));
    return true;
  }
  json items = json::array();

private:
  std::set<std::string> seen;
};

json wme_element(const WmeRef &r) {
  return {{"type", "wme"},
          {"id", r.id},
          {"attr", r.attr},
          {"value", r.value},
          {"timetag", r.timetag}};
}

json preference_element(preference *p) {
  json e = {{"type", "preference"},
            {"id", p->id->to_string(true)},
            {"attr", p->attr->to_string(true)},
            {"pref", preference_name(static_cast<int>(p->type))},
            {"value", p->value->to_string(true)},
            {"support", p->o_supported ? "O" : "I"}};
  bool binary = p->type == BINARY_INDIFFERENT_PREFERENCE_TYPE ||
                p->type == BINARY_PARALLEL_PREFERENCE_TYPE ||
                p->type == BETTER_PREFERENCE_TYPE ||
                p->type == WORSE_PREFERENCE_TYPE;
  double number = 0.0;
  if (binary && p->referent) {
    e["referent"] = p->referent->to_string(true);
  } else if (p->type == NUMERIC_INDIFFERENT_PREFERENCE_TYPE && p->referent &&
             get_symbol_value(p->referent, number)) {
    e["number"] = number;
  }
  e["rule"] =
      p->inst && p->inst->prod_name ? p->inst->prod_name->to_string() : "";
  return e;
}

json rule_element(const production *p) {
  return {{"type", "rule"},
          {"name", rule_name(p)},
          {"chunk", p->type == CHUNK_PRODUCTION_TYPE}};
}

json firing_count_element(const production *p) {
  return {{"type", "firing-count"},
          {"rule", rule_name(p)},
          {"count", p->firing_count}};
}

/* Rules as the explanation sees them: all but justifications */
std::vector<production *> all_rules(agent *thisAgent) {
  std::vector<production *> rules;
  for (int t : {USER_PRODUCTION_TYPE, DEFAULT_PRODUCTION_TYPE,
                CHUNK_PRODUCTION_TYPE, TEMPLATE_PRODUCTION_TYPE}) {
    for (production *p = thisAgent->all_productions_of_type[t]; p;
         p = p->next) {
      rules.push_back(p);
    }
  }
  return rules;
}

/* Access to the recorded operator decisions */
class DecisionLog {
public:
  explicit DecisionLog(agent *thisAgent)
      : opx(thisAgent->operatorExplainer), present(opx && opx->has_database()) {
  }

  json select(const std::string &sql, const json &args = json::array()) const {
    return present ? opx->select(sql, args) : json::array();
  }

  json aggregate(const std::string &agg, const std::string &field,
                 const json &where) const {
    std::string sql = "SELECT " + agg + "(" + (field.empty() ? "*" : field) +
                      ") AS v FROM decisions";
    json args = json::array();
    for (size_t i = 0; i < where.size(); i++) {
      sql += (i ? " AND " : " WHERE ") + where[i][0].get<std::string>() + " " +
             where[i][1].get<std::string>() + " ?";
      args.push_back(where[i][2]);
    }
    json rows = select(sql, args);
    json e = {{"type", "aggregate"},
              {"table", "decisions"},
              {"agg", agg},
              {"where", where},
              {"value", rows.empty() ? json() : rows[0]["v"]}};
    if (!field.empty()) {
      e["field"] = field;
    }
    return e;
  }

  /* A decision with its candidates, the matched conditions of the winner
     and of the candidates named focus, and the recorded preferences */
  void add_decision(Evidence &ev, const json &d, const char *via, const json &p,
                    const std::string &focus,
                    std::set<std::string> *proposal_rules = nullptr) const {
    json cycle = d["cycle"];
    json state = d["state_id"];
    ev.add({{"type", "decision"},
            {"cycle", cycle},
            {"state", state},
            {"decision", d["id"]},
            {"winner", d["winner_op_id"]},
            {"winner_name", d["winner_name"]},
            {"winner_rule", d["winner_rule"]},
            {"impasse", d["impasse_type"]}},
           via, p);
    for (const auto &c :
         select("SELECT * FROM candidates WHERE decision_id = ? ORDER BY id",
                json::array({d["id"]}))) {
      bool winner = c["is_winner"].get<int64_t>() != 0;
      ev.add({{"type", "candidate"},
              {"cycle", cycle},
              {"state", state},
              {"op", c["op_id"]},
              {"candidate", c["id"]},
              {"decision", c["decision_id"]},
              {"op_name", c["op_name"]},
              {"proposal_rule", c["proposal_rule"]},
              {"winner", winner},
              {"elimination", c["elimination"]}},
             via, p);
      bool focused = !focus.empty() && c["op_name"] == focus;
      if (proposal_rules && focused && c["proposal_rule"].is_string()) {
        proposal_rules->insert(c["proposal_rule"].get<std::string>());
      }
      if (!winner && !focused) {
        continue;
      }
      for (const auto &k : select("SELECT * FROM proposal_conditions WHERE "
                                  "candidate_id = ? ORDER BY id",
                                  json::array({c["id"]}))) {
        ev.add({{"type", "condition"},
                {"cycle", cycle},
                {"state", state},
                {"op", c["op_id"]},
                {"id", k["wme_id"]},
                {"attr", k["wme_attr"]},
                {"value", k["wme_value"]},
                {"condition", k["id"]},
                {"candidate", k["candidate_id"]},
                {"negated", k["is_negated"].get<int64_t>() != 0}},
               via, p);
      }
    }
    for (const auto &r : select("SELECT * FROM decision_preferences WHERE "
                                "decision_id = ? ORDER BY id",
                                json::array({d["id"]}))) {
      ev.add({{"type", "decision-preference"},
              {"cycle", cycle},
              {"state", state},
              {"pref", r["pref_type"]},
              {"value", r["value_id"]},
              {"row", r["id"]},
              {"decision", r["decision_id"]},
              {"value_name", r["value_name"]},
              {"referent", r["referent_id"]},
              {"rule", r["producing_rule"]},
              {"numeric_value", r["numeric_value"]},
              {"osk", r["osk"].get<int64_t>() != 0}},
             via, p);
    }
  }

  void add_decision_row(Evidence &ev, const json &d, const char *via,
                        const json &p) const {
    ev.add({{"type", "decision"},
            {"cycle", d["cycle"]},
            {"state", d["state_id"]},
            {"decision", d["id"]},
            {"winner", d["winner_op_id"]},
            {"winner_name", d["winner_name"]},
            {"winner_rule", d["winner_rule"]},
            {"impasse", d["impasse_type"]}},
           via, p);
  }

  bool exists() const { return present; }

private:
  OperatorExplanationManager *opx;
  bool present;
};

std::vector<Symbol *> goal_stack(agent *thisAgent) {
  std::vector<Symbol *> goals;
  for (Symbol *g = thisAgent->top_goal; g; g = g->id->lower_goal) {
    goals.push_back(g);
  }
  return goals;
}

/* Operators whose name a mapping matched: (name, best score) */
std::vector<std::pair<std::string, double>>
matched_operators(const std::vector<Mapping> &mappings) {
  std::vector<std::pair<std::string, double>> ops;
  for (const auto &m : mappings) {
    for (const auto &t : m.targets) {
      size_t n = t.path.size();
      if (!t.has_value || n < 2 || t.path[n - 2] != "operator" ||
          t.path[n - 1] != "name") {
        continue;
      }
      auto it = std::find_if(ops.begin(), ops.end(),
                             [&](const std::pair<std::string, double> &o) {
                               return o.first == t.value;
                             });
      if (it == ops.end()) {
        ops.push_back({t.value, m.score});
      } else {
        it->second = std::max(it->second, m.score);
      }
    }
  }
  return ops;
}

void add_rule(Evidence &ev, const production *p, const char *via,
              const json &score) {
  ev.add(rule_element(p), via, score);
  ev.add(firing_count_element(p), via, score);
}

/* Decisions, preferences, rules and counts of operators named in the
   question */
void operator_evidence(agent *thisAgent, const WorkingMemoryIndex &wm,
                       const DecisionLog &log,
                       const std::vector<Mapping> &mappings, Evidence &ev) {
  std::vector<production *> rules = all_rules(thisAgent);
  for (const auto &op : matched_operators(mappings)) {
    const std::string &name = op.first;
    json score = op.second;
    std::set<std::string> rule_names;

    /* the latest decision it won and the latest it took part in */
    json won = log.select("SELECT * FROM decisions WHERE winner_name = ? "
                          "ORDER BY id DESC LIMIT 1",
                          json::array({name}));
    json took_part =
        log.select("SELECT * FROM decisions WHERE id IN (SELECT decision_id "
                   "FROM candidates WHERE op_name = ?) ORDER BY id DESC "
                   "LIMIT 1",
                   json::array({name}));
    for (const json *rows : {&won, &took_part}) {
      for (const auto &d : *rows) {
        log.add_decision(ev, d, "operator", score, name, &rule_names);
      }
    }
    if (log.exists()) {
      json where = json::array({json::array({"winner_name", "=", name})});
      ev.add(log.aggregate("count", "", where), "operator", score);
      ev.add(log.aggregate("min", "cycle", where), "operator", score);
      ev.add(log.aggregate("max", "cycle", where), "operator", score);
    }

    /* its current preferences in every state */
    for (Symbol *g : goal_stack(thisAgent)) {
      slot *s = g->id->operator_slot;
      for (preference *p = s ? s->all_preferences : nullptr; p;
           p = p->all_of_slot_next) {
        bool about = wm.name_of(p->value->to_string(true)) == name ||
                     (p->referent && p->referent->is_sti() &&
                      wm.name_of(p->referent->to_string(true)) == name);
        if (about && ev.add(preference_element(p), "operator", score) &&
            p->inst && p->inst->prod_name) {
          rule_names.insert(p->inst->prod_name->to_string());
        }
      }
    }

    /* the rules about it: named after it, proposing it, preferring it */
    for (const production *p : rules) {
      std::string rn = rule_name(p);
      std::set<std::string> parts_of_name;
      size_t start = 0;
      for (size_t pos = 0; pos <= rn.size(); pos++) {
        if (pos == rn.size() || rn[pos] == '*') {
          parts_of_name.insert(rn.substr(start, pos - start));
          start = pos + 1;
        }
      }
      if (parts_of_name.count(name) || rule_names.count(rn)) {
        add_rule(ev, p, "operator", score);
      }
    }
  }
}

/* ---------- Embedding linker ---------- */

std::string spaced(std::string s) {
  std::replace(s.begin(), s.end(), '-', ' ');
  return s;
}

/* The documents the question is compared with, each with the datamap targets
   it stands for: an item's path, its comments, and its enumeration values
   named after the attribute */
struct Document {
  std::string kind; /* "attribute", "comment" or "value" */
  std::set<std::tuple<Path, bool, std::string>> targets;
};

std::map<std::string, Document> datamap_documents(const Datamap &datamap) {
  std::map<std::string, Document> docs;
  auto add = [&](const std::string &text, const char *kind, const Path &path,
                 bool has_value, const std::string &value) {
    Document &d = docs[text];
    if (d.kind.empty()) {
      d.kind = kind;
    }
    d.targets.insert({path, has_value, value});
  };
  for (const auto &item : datamap.items) {
    std::string base, last = spaced(item.path.back());
    for (const auto &a : item.path) {
      base += (base.empty() ? "" : " ") + spaced(a);
    }
    add(base, "attribute", item.path, false, "");
    for (const auto &c : item.comments) {
      add(last + ": " + c, "comment", item.path, false, "");
    }
    for (const auto &c : item.choices) {
      add(last + " " + spaced(c), "value", item.path, true, c);
    }
  }
  return docs;
}

/* The top_k datamap targets whose documents the whole question resembles
   most. The score is the cosine of the question and the best document of the
   target. Targets with the same rounded score are ordered by path. */
std::vector<Mapping> match_embedding(SentenceEmbedder &embedder,
                                     const std::string &question,
                                     const Datamap &datamap, double threshold,
                                     int top_k, std::string &error) {
  std::vector<Mapping> mappings;
  std::map<std::string, Document> docs = datamap_documents(datamap);
  std::vector<std::string> texts{question};
  for (const auto &kv : docs) {
    texts.push_back(kv.first);
  }
  auto vectors = embedder.embed(texts, error);
  if (vectors.size() != texts.size()) {
    return mappings;
  }
  struct Candidate {
    double score = -2.0;
    std::string doc, kind;
  };
  std::map<std::tuple<Path, bool, std::string>, Candidate> candidates;
  size_t d = 1;
  for (const auto &kv : docs) {
    double s = round4(dot(vectors[0], vectors[d]));
    for (const auto &tg : kv.second.targets) {
      Candidate &c = candidates[tg];
      if (s > c.score) {
        c = {s, kv.first, kv.second.kind};
      }
    }
    d++;
  }
  std::vector<std::pair<std::tuple<Path, bool, std::string>, Candidate>> ranked(
      candidates.begin(), candidates.end());
  std::stable_sort(ranked.begin(), ranked.end(), [](const auto &a, const auto &b) {
    return a.second.score > b.second.score;
  });
  for (size_t i = 0; i < ranked.size() && static_cast<int>(i) < top_k; i++) {
    const auto &tg = ranked[i].first;
    const Candidate &c = ranked[i].second;
    if (c.score < threshold) {
      break;
    }
    mappings.push_back({c.doc,
                        c.score,
                        c.kind,
                        {{std::get<0>(tg), std::get<1>(tg), std::get<2>(tg)}}});
  }
  return mappings;
}

/* A rule name as a document: its words without the numbers that tell
   generated rules apart (blocks-world*RL*select*four-blocks*193) */
std::string rule_document(const std::string &name) {
  std::string doc, word;
  auto flush = [&]() {
    bool digits = !word.empty();
    for (char c : word) {
      digits = digits && c >= '0' && c <= '9';
    }
    if (!word.empty() && !digits) {
      doc += (doc.empty() ? "" : " ") + word;
    }
    word.clear();
  };
  for (char c : name) {
    if (c == '*' || c == '-' || c == ' ') {
      flush();
    } else {
      word += c;
    }
  }
  flush();
  return doc;
}

/* The rule_top_k rule documents that the whole question resembles most, and
   the rules behind them. A document that more than max_rules_per_term rules
   share says nothing specific and is skipped. */
json rule_evidence(agent *thisAgent, SentenceEmbedder &embedder,
                   const std::string &question, const Options &options,
                   Evidence &ev, std::string &error) {
  json mappings = json::array();
  std::map<std::string, std::vector<const production *>> by_document;
  for (const production *p : all_rules(thisAgent)) {
    by_document[rule_document(rule_name(p))].push_back(p);
  }
  std::vector<std::string> docs, texts{question};
  for (const auto &kv : by_document) {
    if (!kv.first.empty() &&
        static_cast<int>(kv.second.size()) <= options.max_rules_per_term) {
      docs.push_back(kv.first);
      texts.push_back(kv.first);
    }
  }
  if (docs.empty()) {
    return mappings;
  }
  auto vectors = embedder.embed(texts, error);
  if (vectors.size() != texts.size()) {
    return mappings;
  }
  struct Scored {
    double score;
    size_t doc;
  };
  std::vector<Scored> scored;
  for (size_t d = 0; d < docs.size(); d++) {
    scored.push_back({round4(dot(vectors[0], vectors[1 + d])), d});
  }
  std::stable_sort(scored.begin(), scored.end(),
                   [&](const Scored &a, const Scored &b) {
                     return a.score != b.score ? a.score > b.score
                                               : docs[a.doc] < docs[b.doc];
                   });
  for (size_t i = 0;
       i < scored.size() && static_cast<int>(i) < options.rule_top_k; i++) {
    if (scored[i].score < options.threshold) {
      break;
    }
    json names = json::array();
    for (const production *p : by_document[docs[scored[i].doc]]) {
      names.push_back(rule_name(p));
      add_rule(ev, p, "rule", scored[i].score);
    }
    mappings.push_back({{"rule_term", docs[scored[i].doc]},
                        {"score", scored[i].score},
                        {"rules", names}});
  }
  return mappings;
}

std::map<std::string, const production *> rules_by_name(agent *thisAgent) {
  std::map<std::string, const production *> rules;
  for (const production *p : all_rules(thisAgent)) {
    rules[rule_name(p)] = p;
  }
  return rules;
}

/* A rule with an action (<s> ^operator <o> +): what the agent can do */
bool proposes_operator(const production *p) {
  for (action *a = p->action_list; a; a = a->next) {
    if (a->type == MAKE_ACTION &&
        a->preference_type == ACCEPTABLE_PREFERENCE_TYPE && a->attr &&
        rhs_value_is_symbol(a->attr) && rhs_value_to_symbol(a->attr) &&
        std::string(rhs_value_to_symbol(a->attr)->to_string()) == "operator") {
      return true;
    }
  }
  return false;
}

/* A rule that calls (halt): when the agent stops */
bool halts(const production *p) {
  for (action *a = p->action_list; a; a = a->next) {
    if (a->type != FUNCALL_ACTION || !a->value ||
        !rhs_value_is_funcall(a->value)) {
      continue;
    }
    cons *call = rhs_value_to_funcall_list(a->value);
    rhs_function *f = call ? static_cast<rhs_function *>(call->first) : nullptr;
    if (f && f->name && std::string(f->name->to_string()) == "halt") {
      return true;
    }
  }
  return false;
}

/* A rule that creates one of these attributes, e.g. ^reward on the RL
   reward link or ^success, ^failure and ^numeric-value, the evaluations of
   the selection space */
bool creates_attribute(const production *p,
                       const std::set<std::string> &attrs) {
  for (action *a = p->action_list; a; a = a->next) {
    if (a->type == MAKE_ACTION && a->attr && rhs_value_is_symbol(a->attr) &&
        rhs_value_to_symbol(a->attr) &&
        attrs.count(rhs_value_to_symbol(a->attr)->to_string())) {
      return true;
    }
  }
  return false;
}

/* The acceptable preferences that support a WME, and the rules that made
   them */
void add_provenance(const WmeRef &ref,
                    const std::map<std::string, const production *> &rules,
                    Evidence &ev, const char *via, const json &p,
                    const json &path) {
  if (ref.w->acceptable) {
    return;
  }
  slot *s = find_slot(ref.w->id, ref.w->attr);
  for (preference *pr = s ? s->all_preferences : nullptr; pr;
       pr = pr->all_of_slot_next) {
    if (pr->type != ACCEPTABLE_PREFERENCE_TYPE || pr->value != ref.w->value) {
      continue;
    }
    json e = preference_element(pr);
    if (!path.is_null()) {
      e["path"] = path;
    }
    ev.add(e, via, p);
    auto it = rules.find(e["rule"].get<std::string>());
    if (it != rules.end()) {
      add_rule(ev, it->second, via, p);
    }
  }
}

/* Where path WMEs on states come from */
void provenance_evidence(agent *thisAgent, const WorkingMemoryIndex &wm,
                         const json &results, Evidence &ev) {
  std::map<std::string, const production *> rules = rules_by_name(thisAgent);
  std::set<std::string> states(wm.state_ids().begin(), wm.state_ids().end());
  for (const auto &r : results) {
    if (r["via"] != "path" || !states.count(r["id"].get<std::string>())) {
      continue;
    }
    for (const auto &ref : wm.wmes_of(r["id"].get<std::string>())) {
      if (ref.attr == r["attr"].get<std::string>() &&
          ref.value == r["value"].get<std::string>()) {
        add_provenance(ref, rules, ev, "provenance", r["p"], r["path"]);
      }
    }
  }
}

/* ---------- Episodic memory ---------- */

/* A WME of an episode, in the notation of working memory: an identifier without
   its brackets (id3, @4), an acceptable as (id ^attr value +). The bracketed
   nodes are EpMem's own, not working-memory identifiers. */
struct EpisodeWme {
  std::string id, attr, value;
  std::string to; /* the identifier it leads to, or empty */
};
using EpisodeKey = std::tuple<std::string, std::string, std::string>;
using Episode = std::map<std::string, std::vector<EpisodeWme>>;

std::string episode_node(const std::string &printed) {
  return printed.size() > 2 && printed[0] == '<' ? printed.substr(1, printed.size() - 2)
                                                 : printed;
}

Episode read_episode(agent *thisAgent, epmem_time_id id) {
  Episode episode;
  epmem_episode_wmes wmes;
  if (!epmem_read_episode(thisAgent, id, wmes)) {
    return episode;
  }
  for (const auto &node : wmes) {
    std::vector<EpisodeWme> &out = episode[episode_node(node.first)];
    for (const auto &slot : node.second) {
      bool acceptable = !slot.first.empty() && slot.first.back() == '*';
      std::string attr =
          acceptable ? slot.first.substr(0, slot.first.size() - 1) : slot.first;
      for (const auto &value : slot.second) {
        bool identifier = value[0] == '@' || value.compare(0, 3, "<id") == 0;
        std::string name = identifier ? episode_node(value) : value;
        out.push_back({episode_node(node.first), attr,
                       acceptable ? name + " +" : name,
                       identifier ? name : std::string()});
      }
    }
  }
  return episode;
}

/* What a datamap path reaches in an episode, as WorkingMemoryIndex::follow does
   in working memory: an episode is the top state of an earlier cycle */
std::set<EpisodeKey> follow_episode(const Episode &episode, const Path &path,
                                    const std::string *value) {
  struct Chain {
    std::string end;
    std::vector<EpisodeKey> wmes;
    std::string last;
  };
  std::vector<Chain> chains{{"id0", {}, ""}};
  for (const auto &attr : path) {
    std::vector<Chain> next;
    for (const auto &c : chains) {
      auto it = c.end.empty() ? episode.end() : episode.find(c.end);
      if (it == episode.end()) {
        continue;
      }
      for (const auto &w : it->second) {
        if (w.attr == attr) {
          Chain n{w.to, c.wmes, w.value};
          n.wmes.emplace_back(w.id, w.attr, w.value);
          next.push_back(std::move(n));
        }
      }
    }
    chains.swap(next);
  }
  std::set<EpisodeKey> found;
  for (const auto &c : chains) {
    if (value && c.last != *value) {
      continue;
    }
    found.insert(c.wmes.begin(), c.wmes.end());
    auto it = c.end.empty() ? episode.end() : episode.find(c.end);
    if (it != episode.end()) {
      for (const auto &w : it->second) {
        if (w.to.empty()) {
          found.emplace(w.id, w.attr, w.value);
        }
      }
    }
  }
  return found;
}

void add_episode_change(const Episode &episode, epmem_time_id id,
                        const std::set<EpisodeKey> &changed, const QueryPath &q,
                        Evidence &ev) {
  auto add = [&](const std::string &wme_id, const std::string &attr,
                 const std::string &value) {
    ev.add({{"type", "episode-wme"},
            {"episode", id},
            {"id", wme_id},
            {"attr", attr},
            {"value", value},
            {"path", path_json(q.path)}},
           "epmem", q.score);
  };
  /* the objects involved stay identifiable: their constant-valued WMEs */
  auto constants = [&](const std::string &object) {
    auto it = object == "id0" ? episode.end() : episode.find(object);
    if (it != episode.end()) {
      for (const auto &w : it->second) {
        if (w.to.empty()) {
          add(w.id, w.attr, w.value);
        }
      }
    }
  };
  for (const auto &k : changed) {
    add(std::get<0>(k), std::get<1>(k), std::get<2>(k));
    constants(std::get<0>(k));
    const std::string &value = std::get<2>(k);
    constants(value.substr(0, value.find(" +")));
  }
}

/* When what the question's datamap targets reach last changed, going back from
   the latest episode: the WMEs before and after each change. It only reads. */
void episode_evidence(agent *thisAgent, const std::vector<QueryPath> &query,
                      const Options &options, Evidence &ev) {
  if (options.memory_top_k <= 0 || query.empty() || !epmem_enabled(thisAgent)) {
    return;
  }
  struct Target {
    const QueryPath *q;
    std::set<EpisodeKey> after;
    bool started;
    int changes;
  };
  std::vector<Target> targets;
  for (const auto &q : query) {
    targets.push_back({&q, {}, false, 0});
  }
  epmem_time_id id = thisAgent->EpMem->epmem_stats->time->get_value() - 1;
  epmem_time_id later_id = 0;
  Episode later;
  for (int scanned = 0; id >= 1 && scanned < options.episodes_scanned;
       id--, scanned++) {
    Episode now = read_episode(thisAgent, id);
    if (now.empty()) {
      continue;
    }
    bool open = false;
    for (auto &t : targets) {
      if (t.changes >= options.memory_top_k) {
        continue;
      }
      std::set<EpisodeKey> reached = follow_episode(
          now, t.q->path, t.q->has_value ? &t.q->value : nullptr);
      if (t.started && reached != t.after) {
        std::set<EpisodeKey> gone, came;
        std::set_difference(t.after.begin(), t.after.end(), reached.begin(),
                            reached.end(), std::inserter(gone, gone.end()));
        std::set_difference(reached.begin(), reached.end(), t.after.begin(),
                            t.after.end(), std::inserter(came, came.end()));
        add_episode_change(later, later_id, gone, *t.q, ev);
        add_episode_change(now, id, came, *t.q, ev);
        t.changes++;
      }
      t.after = std::move(reached);
      t.started = true;
      open = open || t.changes < options.memory_top_k;
    }
    if (!open) {
      break;
    }
    later = std::move(now);
    later_id = id;
  }
}

/* ---------- Semantic memory ---------- */

/* The long-term identifiers the question resembles most, with what they hold.
   The datamap does not describe them, so each is a document of its own: its
   attributes and constant values. It only reads. */
json semantic_evidence(agent *thisAgent, SentenceEmbedder &embedder,
                       const std::string &question, const Options &options,
                       Evidence &ev, std::string &error) {
  json mappings = json::array();
  if (options.memory_top_k <= 0 || !thisAgent->SMem->enabled()) {
    return mappings;
  }
  thisAgent->SMem->attach();
  struct Lti {
    std::string name, document;
    std::vector<std::pair<std::string, std::string>> augmentations;
    double score;
  };
  std::vector<uint64_t> ids;
  thisAgent->SMem->read_lti_ids(ids);
  std::vector<Lti> ltis;
  for (uint64_t id : ids) {
    Lti l;
    l.name = "@" + std::to_string(id);
    l.score = -2.0;
    thisAgent->SMem->read_lti(id, l.augmentations);
    for (const auto &a : l.augmentations) {
      l.document += (l.document.empty() ? "" : " ") + spaced(a.first);
      if (a.second.empty() || a.second[0] != '@') {
        l.document += " " + spaced(a.second);
      }
    }
    if (!l.document.empty()) {
      ltis.push_back(std::move(l));
    }
  }
  if (ltis.empty()) {
    return mappings;
  }
  std::vector<std::string> texts{question};
  for (const auto &l : ltis) {
    texts.push_back(l.document);
  }
  auto vectors = embedder.embed(texts, error);
  if (vectors.size() != texts.size()) {
    return mappings;
  }
  for (size_t d = 0; d < ltis.size(); d++) {
    ltis[d].score = dot(vectors[0], vectors[1 + d]);
  }
  std::stable_sort(ltis.begin(), ltis.end(), [](const Lti &a, const Lti &b) {
    return round4(a.score) > round4(b.score);
  });
  for (size_t i = 0;
       i < ltis.size() && static_cast<int>(i) < options.memory_top_k; i++) {
    const Lti &l = ltis[i];
    double score = round4(l.score);
    if (score < options.threshold) {
      break;
    }
    for (const auto &a : l.augmentations) {
      ev.add({{"type", "smem-wme"},
              {"lti", l.name},
              {"attr", a.first},
              {"value", a.second}},
             "smem", score);
    }
    mappings.push_back(
        {{"lti", l.name}, {"document", l.document}, {"score", score}});
  }
  return mappings;
}

/* The ^name and constant-valued WMEs of an object */
void add_object(const WorkingMemoryIndex &wm, const std::string &id,
                Evidence &ev) {
  for (const auto &r : wm.wmes_of(id)) {
    if (target(r.value).empty()) {
      ev.add(wme_element(r), "context", nullptr);
    }
  }
}

/* The current deliberation: included for every question */
void context_evidence(agent *thisAgent, const WorkingMemoryIndex &wm,
                      const DecisionLog &log, Evidence &ev) {
  static const std::set<std::string> stack_attrs = {
      "superstate", "impasse",  "attribute",          "choices",
      "item",       "operator", "look-ahead-operator"};
  std::map<std::string, const production *> rules = rules_by_name(thisAgent);
  std::set<std::string> states(wm.state_ids().begin(), wm.state_ids().end());
  const std::string &top = wm.top_state();

  /* the top state and where its WMEs come from */
  for (const auto &r : wm.wmes_of(top)) {
    ev.add(wme_element(r), "context", nullptr);
    add_provenance(r, rules, ev, "context", nullptr, nullptr);
  }

  /* the goal: the top state's ^desired structure, three levels deep */
  std::deque<std::pair<std::string, int>> frontier;
  std::set<std::string> visited;
  for (const auto &r : wm.wmes_of(top)) {
    if (r.attr == "desired" && !target(r.value).empty()) {
      frontier.push_back({target(r.value), 1});
    }
  }
  while (!frontier.empty()) {
    std::pair<std::string, int> next = frontier.front();
    frontier.pop_front();
    if (!visited.insert(next.first).second) {
      continue;
    }
    for (const auto &r : wm.wmes_of(next.first)) {
      ev.add(wme_element(r), "context", nullptr);
      std::string t = target(r.value);
      if (t.empty() || states.count(t)) {
        continue;
      }
      if (next.second < 3) {
        frontier.push_back({t, next.second + 1});
      } else {
        add_object(wm, t, ev);
      }
    }
  }

  /* the goal stack with its operators and what they work on */
  for (Symbol *g : goal_stack(thisAgent)) {
    std::string state = g->to_string(true);
    std::set<std::string> operators;
    for (const auto &r : wm.wmes_of(state)) {
      if (stack_attrs.count(r.attr)) {
        ev.add(wme_element(r), "context", nullptr);
        if ((r.attr == "operator" || r.attr == "item") &&
            !target(r.value).empty()) {
          operators.insert(target(r.value));
        }
      }
    }
    for (const auto &op : operators) {
      for (const auto &r : wm.wmes_of(op)) {
        ev.add(wme_element(r), "context", nullptr);
        std::string t = target(r.value);
        if (!t.empty() && !states.count(t)) {
          add_object(wm, t, ev);
        }
      }
    }
    slot *s = g->id->operator_slot;
    for (preference *p = s ? s->all_preferences : nullptr; p;
         p = p->all_of_slot_next) {
      ev.add(preference_element(p), "context", nullptr);
    }
    for (const auto &d :
         log.select("SELECT * FROM decisions WHERE state_id = ? ORDER BY id "
                    "DESC LIMIT 1",
                    json::array({state}))) {
      log.add_decision(ev, d, "context", nullptr, "");
      if (d["winner_rule"].is_string()) {
        auto it = rules.find(d["winner_rule"].get<std::string>());
        if (it != rules.end()) {
          add_rule(ev, it->second, "context", nullptr);
        }
      }
    }
  }
  for (const auto &d : log.select("SELECT * FROM decisions WHERE state_id = ? "
                                  "AND impasse_type != 'none' ORDER BY id",
                                  json::array({top}))) {
    log.add_decision_row(ev, d, "context", nullptr);
  }

  /* what the agent can do, when it stops, what rewards it and how it
     evaluates a look-ahead */
  static const std::set<std::string> outcome_attrs = {
      "reward", "success", "failure", "numeric-value"};
  for (const production *p : all_rules(thisAgent)) {
    if (proposes_operator(p) || halts(p) ||
        creates_attribute(p, outcome_attrs)) {
      add_rule(ev, p, "context", nullptr);
    }
  }

  ev.add({{"type", "stat"},
          {"name", "decision-cycles"},
          {"value", thisAgent->d_cycle_count}},
         "context", nullptr);
  ev.add({{"type", "stat"},
          {"name", "chunks"},
          {"value", thisAgent->num_productions_of_type[CHUNK_PRODUCTION_TYPE]}},
         "context", nullptr);
  if (log.exists()) {
    json all = json::array();
    ev.add(log.aggregate("count", "", all), "context", nullptr);
    ev.add(log.aggregate("min", "cycle", all), "context", nullptr);
    ev.add(log.aggregate("max", "cycle", all), "context", nullptr);
    ev.add(log.aggregate(
               "count", "",
               json::array({json::array({"impasse_type", "!=", "none"})})),
           "context", nullptr);
    ev.add(log.aggregate("count", "",
                         json::array({json::array({"state_id", "=", top})})),
           "context", nullptr);
  }
}

/* One line per element, for the text output */
std::string describe(const json &e) {
  std::ostringstream s;
  std::string type = e["type"].get<std::string>();
  auto str = [&](const char *f) {
    return e.contains(f) && e[f].is_string() ? e[f].get<std::string>()
                                             : std::string();
  };
  if (type == "wme") {
    s << "(" << e["timetag"].get<uint64_t>() << ": " << str("id") << " ^"
      << str("attr") << " " << str("value") << ")";
  } else if (type == "decision") {
    s << "decision c" << e["cycle"].dump() << " " << str("state") << ": ";
    if (e["winner"].is_null()) {
      s << "impasse " << str("impasse");
    } else {
      s << str("winner_name") << " (" << str("winner") << ") ["
        << str("winner_rule") << "]";
    }
  } else if (type == "candidate") {
    s << "  candidate " << str("op_name") << " (" << str("op") << ") ["
      << str("proposal_rule") << "] "
      << (e["winner"].get<bool>() ? "won" : "lost: " + str("elimination"));
  } else if (type == "condition") {
    s << "    " << str("op") << " matched (" << str("id") << " ^" << str("attr")
      << " " << str("value") << ")";
  } else if (type == "decision-preference") {
    s << "  recorded " << str("pref") << " " << str("value_name") << " ("
      << str("value") << ") [" << str("rule") << "]";
  } else if (type == "preference") {
    s << str("pref") << " (" << str("id") << " ^" << str("attr") << " "
      << str("value");
    if (e.contains("referent")) {
      s << " > " << str("referent");
    }
    if (e.contains("number")) {
      s << " = " << e["number"].get<double>();
    }
    s << ") :" << str("support") << " [" << str("rule") << "]";
  } else if (type == "rule") {
    s << "rule " << str("name");
  } else if (type == "firing-count") {
    s << str("rule") << " fired " << e["count"].dump() << " times";
  } else if (type == "stat") {
    s << str("name") << " = " << e["value"].dump();
  } else if (type == "aggregate") {
    s << str("agg") << "(" << (e.contains("field") ? str("field") : "*")
      << ") of decisions";
    for (const auto &w : e["where"]) {
      s << " " << w[0].get<std::string>() << " " << w[1].get<std::string>()
        << " " << w[2].dump();
    }
    s << " = " << e["value"].dump();
  } else if (type == "episode-wme") {
    s << "episode " << e["episode"].dump() << ": (" << str("id") << " ^"
      << str("attr") << " " << str("value") << ")";
  } else if (type == "smem-wme") {
    s << "(" << str("lti") << " ^" << str("attr") << " " << str("value") << ")";
  }
  return s.str();
}

} // namespace

/* ---------- The whole retrieval ---------- */

json retrieve(agent *thisAgent, const std::string &question,
              const std::string &datamap_json, const Options &requested) {
  Options options = requested;
  if (options.threshold < 0) {
    options.threshold = DEFAULT_THRESHOLD;
  }
  if (options.top_k <= 0) {
    options.top_k = DEFAULT_TOP_K;
  }
  Datamap datamap;
  std::string error;
  if (!datamap.parse(datamap_json, options.max_depth, error)) {
    return json{{"error", error}};
  }

  std::string dir = options.model_dir;
  if (dir.empty() && std::getenv("SOAR_EMBEDDING_MODEL")) {
    dir = std::getenv("SOAR_EMBEDDING_MODEL");
  }
  if (dir.empty()) {
    return json{{"error", "explain question needs the embedding model: "
                          "--model <dir> or SOAR_EMBEDDING_MODEL."}};
  }
  error.clear();
  SentenceEmbedder *embedder = SentenceEmbedder::open(dir, error);
  if (!embedder) {
    return json{{"error", error}};
  }
  std::vector<Mapping> mappings = match_embedding(
      *embedder, question, datamap, options.threshold, options.top_k, error);
  if (!error.empty()) {
    return json{{"error", error}};
  }
  std::vector<QueryPath> query = build_query(mappings);

  /* one read of working memory, so all paths see the same cycle */
  WorkingMemoryIndex wm(thisAgent);
  struct Found {
    WmeRef wme;
    double p;
    Path path;
  };
  std::map<std::vector<std::string>, Found> found;
  for (const auto &q : query) {
    for (const auto &w : wm.follow(q.path, q.has_value ? &q.value : nullptr,
                                   options.all_states)) {
      std::vector<std::string> key{w.id, w.attr, w.value};
      auto it = found.find(key);
      if (it == found.end() || it->second.p < q.score) {
        found[key] = {w, q.score, q.path};
      }
    }
  }
  std::vector<Found> path_results;
  for (const auto &kv : found) {
    path_results.push_back(kv.second);
  }
  std::sort(path_results.begin(), path_results.end(),
            [](const Found &a, const Found &b) {
              return std::make_tuple(-a.p, a.wme.timetag) <
                     std::make_tuple(-b.p, b.wme.timetag);
            });

  Evidence ev;
  for (const auto &r : path_results) {
    json e = wme_element(r.wme);
    e["path"] = path_json(r.path);
    ev.add(e, "path", r.p);
  }
  json rule_mappings = json::array();
  json smem_mappings = json::array();
  DecisionLog log(thisAgent);
  if (!options.wm_only) {
    json path_items = ev.items;
    provenance_evidence(thisAgent, wm, path_items, ev);
    operator_evidence(thisAgent, wm, log, mappings, ev);
    rule_mappings =
        rule_evidence(thisAgent, *embedder, question, options, ev, error);
    if (!error.empty()) {
      return json{{"error", error}};
    }
    episode_evidence(thisAgent, query, options, ev);
    smem_mappings =
        semantic_evidence(thisAgent, *embedder, question, options, ev, error);
    if (!error.empty()) {
      return json{{"error", error}};
    }
    context_evidence(thisAgent, wm, log, ev);
  }

  json out;
  out["question"] = question;
  out["mappings"] = json::array();
  for (const auto &m : mappings) {
    json targets = json::array();
    for (const auto &t : m.targets) {
      targets.push_back(
          {path_json(t.path), t.has_value ? json(t.value) : json(nullptr)});
    }
    out["mappings"].push_back({{"datamap_term", m.datamap_term},
                               {"score", m.score},
                               {"kind", m.kind},
                               {"targets", targets}});
  }
  out["rule_mappings"] = rule_mappings;
  out["smem_mappings"] = smem_mappings;
  out["query"] = json::array();
  for (const auto &q : query) {
    out["query"].push_back(
        {{"path", path_json(q.path)},
         {"value", q.has_value ? json(q.value) : json(nullptr)},
         {"score", q.score}});
  }
  out["decision_log"] = log.exists();
  out["results"] = ev.items;
  return out;
}

std::string format_retrieval(const json &result) {
  std::ostringstream s;
  s << "Question: " << result.value("question", "") << "\n";
  if (result["mappings"].empty() && result["rule_mappings"].empty()) {
    s << "No datamap item or rule name reaches the threshold.\n";
  }
  if (!result["mappings"].empty()) {
    s << "Mappings:\n";
    for (const auto &m : result["mappings"]) {
      s << "  " << m["datamap_term"].get<std::string>() << " ("
        << m["kind"].get<std::string>() << ", " << m["score"].get<double>()
        << "):";
      for (const auto &t : m["targets"]) {
        s << " " << path_string(t[0].get<Path>());
        if (!t[1].is_null()) {
          s << "=" << t[1].get<std::string>();
        }
      }
      s << "\n";
    }
  }
  if (!result["rule_mappings"].empty()) {
    s << "Rule names:\n";
    for (const auto &m : result["rule_mappings"]) {
      s << "  " << m["rule_term"].get<std::string>() << " ("
        << m["score"].get<double>() << "): " << m["rules"].size() << " rules\n";
    }
  }
  static const char *const sections[][2] = {
      {"path", "Working memory"},
      {"provenance", "Where those WMEs come from"},
      {"operator", "Operators named in the question"},
      {"rule", "Rules named in the question"},
      {"epmem", "Episodic memory: when it changed"},
      {"smem", "Semantic memory"},
      {"context", "Current deliberation"}};
  for (const auto &sec : sections) {
    std::vector<const json *> items;
    for (const auto &r : result["results"]) {
      if (r["via"] == sec[0]) {
        items.push_back(&r);
      }
    }
    if (items.empty()) {
      continue;
    }
    s << sec[1] << " (" << items.size() << "):\n";
    for (const json *r : items) {
      s << "  " << describe(*r);
      if (!(*r)["p"].is_null()) {
        s << "  p=" << (*r)["p"].get<double>();
      }
      s << "\n";
    }
  }
  return s.str();
}

} // namespace explain
} // namespace soar
