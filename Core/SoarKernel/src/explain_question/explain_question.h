/*************************************************************************
 * PLEASE SEE THE FILE "license.txt" (INCLUDED WITH THIS SOFTWARE PACKAGE)
 * FOR LICENSE AND COPYRIGHT INFORMATION.
 *************************************************************************/

/*************************************************************************
 *
 *  file:  explain_question.h
 *
 * =======================================================================
 *  Answers a natural-language question with working memory elements.
 *
 *  The sentence embedding of the whole question (BAAI/bge-m3, see
 *  embedding_linker.h) is compared with documents about the items of the
 *  agent's VisualSoar datamap: each path, its comments and its enumeration
 *  values. The paths of the best documents are then followed in working
 *  memory, and every WME on the way is returned with the score of the
 *  link that led to it. The question may be in any language the model
 *  knows; it is never translated.
 *
 *    explain question [--json] [--datamap <file>] [--threshold <x>]
 *                     [--top-k <n>] [--scope <top|all>] [--wm-only]
 *                     [--model <dir>] <question ...>
 *
 *  The datamap is the .vsa.json stored with the SML command set_datamap,
 *  or the file given with --datamap. It needs a build with ONNX Runtime
 *  (CMake option ONNXRUNTIME) and the model. Everything here is
 *  deterministic.
 * =======================================================================
 */

#ifndef EXPLAIN_QUESTION_H
#define EXPLAIN_QUESTION_H

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

typedef struct agent_struct agent;

namespace soar {
namespace explain {

using Path = std::vector<std::string>;

/* ---------- Datamap ---------- */

struct DatamapItem {
  Path path;                         /* attribute path from the state */
  std::vector<std::string> choices;  /* enumeration values at its end */
  std::vector<std::string> comments; /* comments on its last edge */
};

class Datamap {
public:
  /* Parses a .vsa.json project; returns false and sets error on failure */
  bool parse(const std::string &json_text, int max_depth, std::string &error);

  std::vector<DatamapItem> items; /* sorted by path */
};

/* ---------- Matching and query ---------- */

struct Target {
  Path path;
  bool has_value;
  std::string value;
};

/* A link from the question to a datamap document and the targets it stands
   for */
struct Mapping {
  std::string datamap_term; /* the document */
  double score;
  std::string kind; /* "attribute", "comment" or "value" */
  std::vector<Target> targets;
};

struct QueryPath {
  Path path;
  bool has_value;
  std::string value;
  double score;
};

/* One query path per datamap path a mapping points to; the best score wins */
std::vector<QueryPath> build_query(const std::vector<Mapping> &mappings);

/* ---------- Working memory ---------- */

typedef struct wme_struct wme;

struct WmeRef {
  std::string id;
  std::string attr;
  std::string value; /* as 'print' shows it; acceptable preferences end
                        in " +" */
  uint64_t timetag;
  wme *w;
};

class WorkingMemoryIndex {
public:
  explicit WorkingMemoryIndex(agent *thisAgent);

  /* The WMEs along every WM path that matches the attribute path, plus the
     ^name and constant-valued WMEs of the objects reached, sorted by
     timetag. value, if given, must equal the value of the path's last
     WME. */
  std::vector<WmeRef> follow(const Path &path, const std::string *value,
                             bool all_states) const;

  /* The WMEs of one identifier, by timetag */
  std::vector<WmeRef> wmes_of(const std::string &id) const;
  /* The ^name of an identifier, or "" */
  std::string name_of(const std::string &id) const;
  /* Identifiers with ^superstate and ^type state, sorted */
  const std::vector<std::string> &state_ids() const { return states; }
  const std::string &top_state() const { return top; }

private:
  using Key = std::vector<std::string>; /* id, attr, value */
  std::map<std::string, std::vector<Key>> out;
  std::map<Key, WmeRef> refs;
  std::vector<std::string> states;
  std::string top;
};

/* ---------- The whole retrieval ---------- */

/* The highest that costs neither English nor German more than 0.01 of key
   recall on the development items (docs/linking-evaluation.md in the
   explainable-soar-agents repository), for the whole question. It filters
   little: German questions score lower against an English datamap, so a
   higher one costs them first. */
constexpr double DEFAULT_THRESHOLD = 0.35;
constexpr int DEFAULT_TOP_K = 5;

struct Options {
  double threshold = -1;       /* minimum score of a link; below 0:
                                  DEFAULT_THRESHOLD */
  int top_k = 0;               /* datamap targets to link; 0: DEFAULT_TOP_K */
  bool all_states = false;     /* follow paths from every state, not only the
                                  top state */
  int max_depth = 4;           /* of datamap paths */
  bool wm_only = false;        /* only the WMEs along matched datamap paths */
  int max_rules_per_term = 10; /* a rule-name word in more rules than this
                                  says nothing about the question */

  /* The linker compares the sentence embedding of the whole question with
     documents about the datamap items, the rule names and the long-term
     identifiers, and returns the top_k best datamap targets and the
     rule_top_k best rules that reach the threshold, which can be none. */
  std::string model_dir; /* the model directory; empty: the environment
                            variable SOAR_EMBEDDING_MODEL */
  int rule_top_k = 3;    /* rules to return */

  /* Episodic and semantic memory, read without writing to the agent. For every
     datamap target, the memory_top_k latest episodes in which what it reaches
     changed, looking back over at most episodes_scanned episodes; and the
     memory_top_k long-term identifiers most like the question. 0: neither. */
  int memory_top_k = 3;
  int episodes_scanned = 1000;
};

/* Runs the retrieval for one question and returns its result as JSON:
   question, mappings, rule_mappings, smem_mappings, query, decision_log and
   results.
   Each result is an element in the gold-trace format (wme, decision,
   candidate, condition, decision-preference, preference, rule,
   firing-count, stat, aggregate) with the score p of the mapping that led
   to it and "via", which says how it was found:
     path        a WME along a matched datamap path ("path" is that path)
     provenance  the preferences that support a path WME on a state
     operator    decisions, preferences, rules and counts of an operator
                 whose name the question is linked to
     rule        a rule whose name the question is linked to, and its count
     context     the current deliberation, included for every question:
                 goal stack, operator preferences, the latest decision per
                 state, impasses at the top state, run statistics (p null)
   On failure the object has an "error" field. */
nlohmann::json retrieve(agent *thisAgent, const std::string &question,
                        const std::string &datamap_json,
                        const Options &options);

/* Human-readable form of a retrieve() result */
std::string format_retrieval(const nlohmann::json &result);

} // namespace explain
} // namespace soar

#endif /* EXPLAIN_QUESTION_H */
