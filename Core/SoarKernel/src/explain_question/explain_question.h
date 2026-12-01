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
 *  The question's content words are matched to the terms of the agent's
 *  VisualSoar datamap (attribute names, their hyphenated parts,
 *  enumeration values, comments) by the cosine of their character
 *  trigrams. The datamap paths of the matched terms are then followed in
 *  working memory, and every WME on the way is returned with the
 *  alignment score of the term that led to it.
 *
 *    explain question [--json] [--datamap <file>] [--language <en|de>]
 *                     [--threshold <x>] [--top-k <n>] [--scope <top|all>]
 *                     <question ...>
 *
 *  The datamap is the .vsa.json stored with the SML command set_datamap,
 *  or the file given with --datamap. Everything here is deterministic:
 *  translation is left to the client (soar-mcp).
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
using NGrams = std::map<std::string, int>;

/* ---------- Question text ---------- */

/* Lower-cased words of the text; contractions such as "n't" are expanded */
std::vector<std::string> tokens(const std::string &text);
/* "de" or "en", by which stopword list covers more of the words */
std::string detect_language(const std::string &text);
/* The content words of the text, in order and without duplicates */
std::vector<std::string> extract_concepts(const std::string &text,
                                          const std::string &lang);
/* The word and its forms without a common inflection ending */
std::vector<std::string> word_forms(const std::string &word,
                                    const std::string &lang);
/* Character n-grams of "#text#", counted by code point */
NGrams ngrams(const std::string &text, size_t n = 3);
double cosine(const NGrams &a, const NGrams &b);
/* Lower-cases ASCII and Latin-1 letters of UTF-8 text */
std::string to_lower(const std::string &text);

/* ---------- Datamap ---------- */

struct DatamapItem {
  Path path;                         /* attribute path from the state */
  std::vector<std::string> choices;  /* enumeration values at its end */
  std::vector<std::string> comments; /* comments on its last edge */
};

struct Term {
  std::string text;
  std::string kind; /* "attribute", "value" or "comment" */
  size_t item;      /* index into Datamap::items */
  bool has_value;   /* kind "value": filter on the enumeration value */
  std::string value;
};

class Datamap {
public:
  /* Parses a .vsa.json project; returns false and sets error on failure */
  bool parse(const std::string &json_text, int max_depth, std::string &error);

  std::vector<DatamapItem> items; /* sorted by path */
  std::vector<Term> terms;
};

/* ---------- Matching and query ---------- */

struct Target {
  Path path;
  bool has_value;
  std::string value;
};

struct Mapping {
  std::string question_term;
  std::string datamap_term;
  double score;
  std::string kind;
  std::vector<Target> targets;
};

struct QueryPath {
  Path path;
  bool has_value;
  std::string value;
  double score;
};

/* For each concept, the datamap terms at its top_k best alignment scores
   >= threshold; terms with the same score share a rank */
std::vector<Mapping> match(const std::vector<std::string> &concepts,
                           const Datamap &datamap, const std::string &lang,
                           double threshold, int top_k);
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

constexpr double DEFAULT_THRESHOLD_LEXICAL = 0.7;
/* The highest that costs neither English nor German more than 0.01 of key
   recall on the development items (docs/linking-evaluation.md in the
   explainable-soar-agents repository). It filters little: German questions
   score lower against an English datamap, so a higher one costs them first. */
constexpr double DEFAULT_THRESHOLD_EMBEDDING = 0.5;

struct Options {
  double threshold = -1;       /* minimum score of a link. Below 0: the linker's
                                  default, DEFAULT_THRESHOLD_LEXICAL or
                                  DEFAULT_THRESHOLD_EMBEDDING, because the two
                                  scores are on different scales */
  int top_k = 0;               /* 0: the linker's default, 1 for lexical (score
                                  levels), 5 for embedding (targets) */
  bool all_states = false;     /* follow paths from every state, not only the
                                  top state */
  std::string language;        /* of the concepts; empty: detect it */
  int max_depth = 4;           /* of datamap paths */
  bool wm_only = false;        /* only the WMEs along matched datamap paths */
  int max_rules_per_term = 10; /* a rule-name word in more rules than this
                                  says nothing about the question */

  /* How question and datamap are linked. "lexical" compares character
     trigrams of the question's content words (stopword lists, English and
     German only). "embedding" compares sentence embeddings of the question's
     word spans with documents about the datamap items and the rule names,
     for any language the model knows (BAAI/bge-m3, see embedding_linker.h).
     The embedding linker returns the top_k best datamap targets and the
     rule_top_k best rules that reach the threshold, which can be none. */
  std::string linker = "lexical";
  std::string model_dir;  /* embedding: the model directory; empty: the
                             environment variable SOAR_EMBEDDING_MODEL */
  int span_words = 3;     /* embedding: longest word span of the question */
  int rule_top_k = 3;     /* embedding: rules to return */

  /* Episodic and semantic memory, read without writing to the agent. For every
     datamap target, the memory_top_k latest episodes in which what it reaches
     changed, looking back over at most episodes_scanned episodes; and the
     memory_top_k long-term identifiers most like the question. 0: neither. */
  int memory_top_k = 3;
  int episodes_scanned = 1000;

  /* For evaluating other linkers outside the kernel. links_json, if not
     empty, is the linker "external": the links someone else chose, as
     {"targets": [{"path": [...], "value": null | "...", "score": x}],
      "rules": [{"document": "...", "score": x}],
      "smem": [{"lti": "@N", "score": x}]}
     (question_term and datamap_term optional). They are used as they are,
     without threshold or top_k, and everything after the linking runs as
     for the other linkers. documents adds "documents" to the result: the
     question's spans and every text the embedding linker compares them
     with (datamap, rules, semantic memory), whatever the linker. */
  std::string links_json;
  bool documents = false;
};

/* Runs the retrieval for one question and returns its result as JSON:
   question, language, concepts, mappings, rule_mappings, query and results.
   Each result is an element in the gold-trace format (wme, decision,
   candidate, condition, decision-preference, preference, rule,
   firing-count, stat, aggregate) with the score p of the mapping that led
   to it and "via", which says how it was found:
     path        a WME along a matched datamap path ("path" is that path)
     provenance  the preferences that support a path WME on a state
     operator    decisions, preferences, rules and counts of an operator
                 whose name the question matched
     rule        a rule whose name the question matched, and its count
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
