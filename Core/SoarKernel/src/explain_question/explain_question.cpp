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

/* Question and filler words that carry no concept to look up */
const char *const STOPWORDS_EN[] = {
    "a",       "about",  "after", "again",     "all",      "already", "also",
    "am",      "an",     "and",   "any",       "anything", "are",     "as",
    "at",      "be",     "been",  "before",    "being",    "both",    "but",
    "by",      "can",    "could", "currently", "did",      "do",      "does",
    "doing",   "ever",   "far",   "for",       "from",     "had",     "has",
    "have",    "having", "here",  "how",       "i",        "if",      "in",
    "into",    "is",     "it",    "its",       "just",     "let",     "many",
    "me",      "more",   "most",  "much",      "my",       "myself",  "no",
    "not",     "now",    "of",    "off",       "often",    "on",      "once",
    "only",    "or",     "other", "our",       "out",      "over",    "own",
    "right",   "so",     "some",  "something", "still",    "such",    "than",
    "that",    "the",    "their", "them",      "then",     "there",   "these",
    "they",    "this",   "those", "through",   "to",       "too",     "under",
    "until",   "up",     "very",  "was",       "we",       "were",    "what",
    "when",    "where",  "which", "while",     "who",      "whom",    "why",
    "will",    "with",   "would", "yet",       "you",      "your",    "yours",
    "yourself"};

const char *const STOPWORDS_DE[] = {
    "aber",    "alle",   "allem",  "allen",   "aller",   "alles",
    "als",     "also",   "am",     "an",      "auch",    "auf",
    "aus",     "bei",    "bin",    "bis",     "bisher",  "bist",
    "da",      "dann",   "das",    "dass",    "dein",    "deine",
    "deinem",  "deinen", "deiner", "dem",     "den",     "denn",
    "der",     "des",    "die",    "dies",    "diese",   "diesem",
    "diesen",  "dieser", "doch",   "du",      "durch",   "eigentlich",
    "ein",     "eine",   "einem",  "einen",   "einer",   "es",
    "etwas",   "für",    "gerade", "gibt",    "habe",    "haben",
    "hast",    "hat",    "hatte",  "hier",    "ich",     "ihm",
    "ihn",     "ihr",    "im",     "in",      "ist",     "ja",
    "jetzt",   "kann",   "kannst", "mal",     "man",     "mein",
    "meine",   "mich",   "mir",    "mit",     "nach",    "nicht",
    "noch",    "nun",    "nur",    "ob",      "oder",    "oft",
    "schon",   "sehr",   "sein",   "sich",    "sie",     "sind",
    "so",      "um",     "und",    "uns",     "unter",   "viel",
    "viele",   "vom",    "von",    "vor",     "war",     "warum",
    "was",     "weil",   "welche", "welchem", "welchen", "welcher",
    "welches", "wenn",   "wer",    "wie",     "wieso",   "wird",
    "wirst",   "wo",     "woher",  "wohin",   "woran",   "worauf",
    "wurde",   "zu",     "zum",    "zur",     "über"};

/* Inflection endings tried when matching a word, longest first */
const char *const SUFFIXES_EN[] = {"ing", "es", "ed", "s"};
const char *const SUFFIXES_DE[] = {"en", "er", "es", "e", "n", "s"};

const std::pair<const char *, const char *> CONTRACTIONS[] = {
    {"n't", " not"}, {"'re", " are"},  {"'ve", " have"}, {"'ll", " will"},
    {"'m", " am"},   {"'d", " would"}, {"'s", ""}};

const std::set<std::string> &stopwords(const std::string &lang) {
  static const std::set<std::string> en(std::begin(STOPWORDS_EN),
                                        std::end(STOPWORDS_EN));
  static const std::set<std::string> de(std::begin(STOPWORDS_DE),
                                        std::end(STOPWORDS_DE));
  static const std::set<std::string> none;
  return lang == "en" ? en : (lang == "de" ? de : none);
}

std::vector<uint32_t> decode_utf8(const std::string &s) {
  std::vector<uint32_t> cps;
  for (size_t i = 0; i < s.size();) {
    unsigned char c = static_cast<unsigned char>(s[i]);
    int len = c < 0x80         ? 1
              : (c >> 5) == 6  ? 2
              : (c >> 4) == 14 ? 3
              : (c >> 3) == 30 ? 4
                               : 0;
    if (len == 0 || i + len > s.size()) {
      cps.push_back(0xFFFD);
      i++;
      continue;
    }
    uint32_t cp = len == 1 ? c : c & (0x7F >> len);
    for (int k = 1; k < len; k++) {
      cp = (cp << 6) | (static_cast<unsigned char>(s[i + k]) & 0x3F);
    }
    cps.push_back(cp);
    i += len;
  }
  return cps;
}

void append_utf8(std::string &out, uint32_t cp) {
  if (cp < 0x80) {
    out += static_cast<char>(cp);
  } else if (cp < 0x800) {
    out += static_cast<char>(0xC0 | (cp >> 6));
    out += static_cast<char>(0x80 | (cp & 0x3F));
  } else if (cp < 0x10000) {
    out += static_cast<char>(0xE0 | (cp >> 12));
    out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
    out += static_cast<char>(0x80 | (cp & 0x3F));
  } else {
    out += static_cast<char>(0xF0 | (cp >> 18));
    out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
    out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
    out += static_cast<char>(0x80 | (cp & 0x3F));
  }
}

size_t length(const std::string &s) { return decode_utf8(s).size(); }

/* The characters a word consists of: a-z, 0-9, ä, ö, ü, ß */
bool is_word_char(uint32_t cp) {
  return (cp >= 'a' && cp <= 'z') || (cp >= '0' && cp <= '9') || cp == 0xE4 ||
         cp == 0xF6 || cp == 0xFC || cp == 0xDF;
}

void replace_all(std::string &s, const std::string &from,
                 const std::string &to) {
  for (size_t pos = s.find(from); pos != std::string::npos;
       pos = s.find(from, pos + to.size())) {
    s.replace(pos, from.size(), to);
  }
}

double round4(double x) { return std::round(x * 10000.0) / 10000.0; }

/* A datamap word and its hyphenated parts: fill-jug -> fill, fill-jug, jug */
std::vector<std::string> parts(const std::string &word) {
  std::set<std::string> out{word};
  size_t start = 0;
  for (size_t pos = 0; pos <= word.size(); pos++) {
    if (pos == word.size() || word[pos] == '-') {
      std::string part = word.substr(start, pos - start);
      if (length(part) > 1) {
        out.insert(part);
      }
      start = pos + 1;
    }
  }
  return std::vector<std::string>(out.begin(), out.end());
}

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

/* ---------- Question text ---------- */

std::string to_lower(const std::string &text) {
  std::string out;
  for (uint32_t cp : decode_utf8(text)) {
    if (cp >= 'A' && cp <= 'Z') {
      cp += 32;
    } else if (cp >= 0xC0 && cp <= 0xDE && cp != 0xD7) {
      cp += 0x20; /* Latin-1 capitals */
    }
    append_utf8(out, cp);
  }
  return out;
}

std::vector<std::string> tokens(const std::string &text) {
  std::string s = to_lower(text);
  replace_all(s, "\xE2\x80\x99", "'"); /* right single quotation mark */
  for (const auto &c : CONTRACTIONS) {
    replace_all(s, c.first, c.second);
  }
  std::vector<uint32_t> cps = decode_utf8(s);
  std::vector<std::string> words;
  size_t i = 0;
  while (i < cps.size()) {
    if (!is_word_char(cps[i])) {
      i++;
      continue;
    }
    std::string word;
    while (i < cps.size()) {
      if (is_word_char(cps[i])) {
        append_utf8(word, cps[i++]);
      } else if (cps[i] == '-' && i + 1 < cps.size() &&
                 is_word_char(cps[i + 1])) {
        append_utf8(word, cps[i++]);
      } else {
        break;
      }
    }
    words.push_back(word);
  }
  return words;
}

std::string detect_language(const std::string &text) {
  int de = 0;
  int en = 0;
  for (const auto &w : tokens(text)) {
    de += stopwords("de").count(w);
    en += stopwords("en").count(w);
  }
  for (uint32_t cp : decode_utf8(to_lower(text))) {
    de += (cp == 0xE4 || cp == 0xF6 || cp == 0xFC || cp == 0xDF);
  }
  return de > en ? "de" : "en";
}

std::vector<std::string> extract_concepts(const std::string &text,
                                          const std::string &lang) {
  std::vector<std::string> out;
  for (const auto &w : tokens(text)) {
    bool digits = std::all_of(w.begin(), w.end(),
                              [](char c) { return c >= '0' && c <= '9'; });
    if (stopwords(lang).count(w) || digits || length(w) < 2 ||
        std::find(out.begin(), out.end(), w) != out.end()) {
      continue;
    }
    out.push_back(w);
  }
  return out;
}

std::vector<std::string> word_forms(const std::string &word,
                                    const std::string &lang) {
  std::vector<std::string> forms{word};
  std::vector<std::string> suffixes;
  if (lang == "en") {
    suffixes.assign(std::begin(SUFFIXES_EN), std::end(SUFFIXES_EN));
  } else if (lang == "de") {
    suffixes.assign(std::begin(SUFFIXES_DE), std::end(SUFFIXES_DE));
  }
  size_t len = length(word);
  for (const auto &suffix : suffixes) {
    if (word.size() >= suffix.size() &&
        word.compare(word.size() - suffix.size(), suffix.size(), suffix) == 0 &&
        len >= suffix.size() + 3) {
      forms.push_back(word.substr(0, word.size() - suffix.size()));
    }
  }
  return forms;
}

NGrams ngrams(const std::string &text, size_t n) {
  std::vector<uint32_t> cps = decode_utf8("#" + text + "#");
  NGrams grams;
  for (size_t i = 0; i + n <= cps.size(); i++) {
    std::string gram;
    for (size_t k = i; k < i + n; k++) {
      append_utf8(gram, cps[k]);
    }
    grams[gram]++;
  }
  return grams;
}

double cosine(const NGrams &a, const NGrams &b) {
  int64_t dot = 0;
  int64_t na = 0;
  int64_t nb = 0;
  for (const auto &kv : a) {
    auto it = b.find(kv.first);
    if (it != b.end()) {
      dot += static_cast<int64_t>(kv.second) * it->second;
    }
    na += static_cast<int64_t>(kv.second) * kv.second;
  }
  for (const auto &kv : b) {
    nb += static_cast<int64_t>(kv.second) * kv.second;
  }
  double norm =
      std::sqrt(static_cast<double>(na)) * std::sqrt(static_cast<double>(nb));
  return norm != 0.0 ? static_cast<double>(dot) / norm : 0.0;
}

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
  terms.clear();
  for (const auto &kv : merged) {
    items.push_back({kv.first,
                     std::vector<std::string>(kv.second.choices.begin(),
                                              kv.second.choices.end()),
                     std::vector<std::string>(kv.second.comments.begin(),
                                              kv.second.comments.end())});
  }
  for (size_t i = 0; i < items.size(); i++) {
    const DatamapItem &item = items[i];
    for (const auto &w : parts(item.path.back())) {
      terms.push_back({w, "attribute", i, false, ""});
    }
    for (const auto &c : item.choices) {
      for (const auto &w : parts(c)) {
        terms.push_back({w, "value", i, true, c});
      }
    }
    for (const auto &c : item.comments) {
      for (const auto &w : tokens(c)) {
        terms.push_back({w, "comment", i, false, ""});
      }
    }
  }
  return true;
}

/* ---------- Matching and query ---------- */

std::vector<Mapping> match(const std::vector<std::string> &concepts,
                           const Datamap &datamap, const std::string &lang,
                           double threshold, int top_k) {
  using Key = std::pair<std::string, std::string>; /* text, kind */
  std::vector<Key> keys;
  std::map<Key, std::vector<const Term *>> grouped;
  for (const auto &t : datamap.terms) {
    Key key{t.text, t.kind};
    if (!grouped.count(key)) {
      keys.push_back(key);
    }
    grouped[key].push_back(&t);
  }
  std::map<Key, NGrams> vectors;
  for (const auto &key : keys) {
    vectors[key] = ngrams(key.first);
  }

  std::vector<Mapping> mappings;
  for (const auto &word : concepts) {
    std::vector<NGrams> forms;
    for (const auto &f : word_forms(word, lang)) {
      forms.push_back(ngrams(f));
    }
    /* rounded, so that float noise cannot break a tie */
    std::vector<std::pair<double, Key>> scored;
    std::set<double, std::greater<double>> levels;
    for (const auto &key : keys) {
      double best = 0.0;
      for (const auto &f : forms) {
        best = std::max(best, cosine(f, vectors[key]));
      }
      double s = round4(best);
      scored.push_back({s, key});
      if (s >= threshold) {
        levels.insert(s);
      }
    }
    std::set<double> kept;
    for (double s : levels) {
      if (static_cast<int>(kept.size()) >= top_k) {
        break;
      }
      kept.insert(s);
    }
    std::vector<std::pair<double, Key>> selected;
    for (const auto &sk : scored) {
      if (kept.count(sk.first)) {
        selected.push_back(sk);
      }
    }
    std::sort(selected.begin(), selected.end());
    for (const auto &sk : selected) {
      std::set<std::tuple<Path, bool, std::string>> targets;
      for (const Term *t : grouped[sk.second]) {
        targets.insert({datamap.items[t->item].path, t->has_value, t->value});
      }
      Mapping m{word, sk.second.first, sk.first, sk.second.second, {}};
      for (const auto &tg : targets) {
        m.targets.push_back(
            {std::get<0>(tg), std::get<1>(tg), std::get<2>(tg)});
      }
      mappings.push_back(m);
    }
  }
  std::stable_sort(
      mappings.begin(), mappings.end(), [](const Mapping &a, const Mapping &b) {
        return std::make_tuple(-a.score, a.question_term, a.datamap_term) <
               std::make_tuple(-b.score, b.question_term, b.datamap_term);
      });
  return mappings;
}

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

/* The words of a rule name: its '*'-separated parts and their hyphenated
   parts, lower-cased */
std::set<std::string> rule_words(const std::string &name) {
  std::set<std::string> words;
  size_t start = 0;
  for (size_t pos = 0; pos <= name.size(); pos++) {
    if (pos == name.size() || name[pos] == '*') {
      for (const auto &w : parts(to_lower(name.substr(start, pos - start)))) {
        bool digits = std::all_of(w.begin(), w.end(), [](char c) {
          return (c >= '0' && c <= '9') || c == '-';
        });
        if (length(w) > 1 && !digits) {
          words.insert(w);
        }
      }
      start = pos + 1;
    }
  }
  return words;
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

/* Rules whose name the question's concepts match */
json rule_evidence(agent *thisAgent, const std::vector<std::string> &concepts,
                   const std::string &lang, const Options &options,
                   Evidence &ev) {
  std::map<std::string, std::vector<const production *>> by_word;
  for (const production *p : all_rules(thisAgent)) {
    for (const auto &w : rule_words(rule_name(p))) {
      by_word[w].push_back(p);
    }
  }
  std::vector<std::string> words;
  std::map<std::string, NGrams> vectors;
  for (const auto &kv : by_word) {
    if (static_cast<int>(kv.second.size()) <= options.max_rules_per_term) {
      words.push_back(kv.first);
      vectors[kv.first] = ngrams(kv.first);
    }
  }

  json mappings = json::array();
  for (const auto &word : concepts) {
    std::vector<NGrams> forms;
    for (const auto &f : word_forms(word, lang)) {
      forms.push_back(ngrams(f));
    }
    std::vector<std::pair<double, std::string>> scored;
    std::set<double, std::greater<double>> levels;
    for (const auto &w : words) {
      double best = 0.0;
      for (const auto &f : forms) {
        best = std::max(best, cosine(f, vectors[w]));
      }
      double s = round4(best);
      scored.push_back({s, w});
      if (s >= options.threshold) {
        levels.insert(s);
      }
    }
    std::set<double> kept;
    for (double s : levels) {
      if (static_cast<int>(kept.size()) >= options.top_k) {
        break;
      }
      kept.insert(s);
    }
    std::sort(scored.begin(), scored.end(),
              [](const std::pair<double, std::string> &a,
                 const std::pair<double, std::string> &b) {
                return std::make_tuple(-a.first, a.second) <
                       std::make_tuple(-b.first, b.second);
              });
    for (const auto &sw : scored) {
      if (!kept.count(sw.first)) {
        continue;
      }
      json names = json::array();
      for (const production *p : by_word[sw.second]) {
        names.push_back(rule_name(p));
        add_rule(ev, p, "rule", sw.first);
      }
      mappings.push_back({{"question_term", word},
                          {"rule_term", sw.second},
                          {"score", sw.first},
                          {"rules", names}});
    }
  }
  return mappings;
}

/* ---------- Embedding linker ---------- */

bool embedding_word_char(uint32_t cp) {
  if (cp < 0x80) {
    return (cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z') ||
           (cp >= '0' && cp <= '9');
  }
  if (cp == 0xAA || cp == 0xB5 || cp == 0xBA) {
    return true;
  }
  if (cp < 0xC0 || cp == 0xD7 || cp == 0xF7) {
    return false;
  }
  /* general punctuation, CJK punctuation, fullwidth punctuation */
  return !((cp >= 0x2000 && cp <= 0x206F) || (cp >= 0x3000 && cp <= 0x303F) ||
           (cp >= 0xFF00 && cp <= 0xFF0F));
}

/* The words of a question in any language: runs of letters and digits, with
   hyphens between them. Case and word forms are kept; no word is dropped. */
std::vector<std::string> question_words(const std::string &question) {
  std::vector<std::string> words;
  std::string word;
  std::vector<uint32_t> cps = decode_utf8(question);
  for (size_t i = 0; i < cps.size(); i++) {
    if (embedding_word_char(cps[i])) {
      append_utf8(word, cps[i]);
    } else if (cps[i] == '-' && !word.empty() && i + 1 < cps.size() &&
               embedding_word_char(cps[i + 1])) {
      word += '-';
    } else if (!word.empty()) {
      words.push_back(word);
      word.clear();
    }
  }
  if (!word.empty()) {
    words.push_back(word);
  }
  return words;
}

/* All runs of 1 to max_words consecutive words */
std::vector<std::string> word_spans(const std::vector<std::string> &words,
                                    int max_words) {
  std::vector<std::string> spans;
  for (int n = 1; n <= max_words; n++) {
    for (size_t i = 0; i + n <= words.size(); i++) {
      std::string span = words[i];
      for (int k = 1; k < n; k++) {
        span += " " + words[i + k];
      }
      spans.push_back(span);
    }
  }
  return spans;
}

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

/* The top_k datamap targets that the question's spans resemble most. The
   score is the cosine of the best span and the best document of the target.
   Targets with the same rounded score are ordered by path. */
std::vector<Mapping> match_embedding(SentenceEmbedder &embedder,
                                     const std::vector<std::string> &spans,
                                     const Datamap &datamap, double threshold,
                                     int top_k, std::string &error) {
  std::vector<Mapping> mappings;
  if (spans.empty()) {
    return mappings;
  }
  std::map<std::string, Document> docs = datamap_documents(datamap);
  std::vector<std::string> texts = spans;
  for (const auto &kv : docs) {
    texts.push_back(kv.first);
  }
  auto vectors = embedder.embed(texts, error);
  if (vectors.size() != texts.size()) {
    return mappings;
  }
  struct Candidate {
    double score = -2.0;
    std::string span, doc, kind;
  };
  std::map<std::tuple<Path, bool, std::string>, Candidate> candidates;
  size_t d = spans.size();
  for (const auto &kv : docs) {
    double best = -2.0;
    size_t best_span = 0;
    for (size_t i = 0; i < spans.size(); i++) {
      double s = dot(vectors[i], vectors[d]);
      if (s > best) {
        best = s;
        best_span = i;
      }
    }
    for (const auto &tg : kv.second.targets) {
      Candidate &c = candidates[tg];
      if (round4(best) > c.score) {
        c = {round4(best), spans[best_span], kv.first, kv.second.kind};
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
    mappings.push_back({c.span,
                        c.doc,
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

/* The rule_top_k rule documents that the question's spans resemble most, and
   the rules behind them. A document that many rules share says nothing
   specific, as for the lexical linker, and is skipped. */
json rule_evidence_embedding(agent *thisAgent, SentenceEmbedder &embedder,
                             const std::vector<std::string> &spans,
                             const Options &options, Evidence &ev,
                             std::string &error) {
  json mappings = json::array();
  std::map<std::string, std::vector<const production *>> by_document;
  for (const production *p : all_rules(thisAgent)) {
    by_document[rule_document(rule_name(p))].push_back(p);
  }
  std::vector<std::string> docs, texts = spans;
  for (const auto &kv : by_document) {
    if (!kv.first.empty() &&
        static_cast<int>(kv.second.size()) <= options.max_rules_per_term) {
      docs.push_back(kv.first);
      texts.push_back(kv.first);
    }
  }
  if (spans.empty() || docs.empty()) {
    return mappings;
  }
  auto vectors = embedder.embed(texts, error);
  if (vectors.size() != texts.size()) {
    return mappings;
  }
  struct Scored {
    double score;
    size_t doc, span;
  };
  std::vector<Scored> scored;
  for (size_t d = 0; d < docs.size(); d++) {
    Scored best{-2.0, d, 0};
    for (size_t i = 0; i < spans.size(); i++) {
      double s = dot(vectors[i], vectors[spans.size() + d]);
      if (s > best.score) {
        best.score = s;
        best.span = i;
      }
    }
    best.score = round4(best.score);
    scored.push_back(best);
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
    mappings.push_back({{"question_term", spans[scored[i].span]},
                        {"rule_term", docs[scored[i].doc]},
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

/* A long-term identifier as a document: its attributes and constant values */
struct Lti {
  std::string name, document, term;
  std::vector<std::pair<std::string, std::string>> augmentations;
  double score;
};

/* Every long-term identifier with a document. It only reads. */
std::vector<Lti> lti_documents(agent *thisAgent) {
  std::vector<Lti> ltis;
  if (!thisAgent->SMem->enabled()) {
    return ltis;
  }
  thisAgent->SMem->attach();
  std::vector<uint64_t> ids;
  thisAgent->SMem->read_lti_ids(ids);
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
  return ltis;
}

void add_lti(const Lti &l, double score, Evidence &ev) {
  for (const auto &a : l.augmentations) {
    ev.add({{"type", "smem-wme"},
            {"lti", l.name},
            {"attr", a.first},
            {"value", a.second}},
           "smem", score);
  }
}

/* The long-term identifiers the question resembles most, with what they hold.
   The datamap does not describe them, so each is a document of its own: its
   attributes and constant values. It only reads. */
json semantic_evidence(agent *thisAgent, SentenceEmbedder *embedder,
                       const std::vector<std::string> &spans,
                       const std::vector<std::string> &concepts,
                       const std::string &lang, const Options &options,
                       Evidence &ev, std::string &error) {
  json mappings = json::array();
  if (options.memory_top_k <= 0 || !thisAgent->SMem->enabled()) {
    return mappings;
  }
  std::vector<Lti> ltis = lti_documents(thisAgent);
  if (ltis.empty()) {
    return mappings;
  }
  if (embedder) {
    if (spans.empty()) {
      return mappings;
    }
    std::vector<std::string> texts = spans;
    for (const auto &l : ltis) {
      texts.push_back(l.document);
    }
    auto vectors = embedder->embed(texts, error);
    if (vectors.size() != texts.size()) {
      return mappings;
    }
    for (size_t d = 0; d < ltis.size(); d++) {
      for (size_t i = 0; i < spans.size(); i++) {
        double s = dot(vectors[i], vectors[spans.size() + d]);
        if (s > ltis[d].score) {
          ltis[d].score = s;
          ltis[d].term = spans[i];
        }
      }
    }
  } else {
    for (auto &l : ltis) {
      std::istringstream words(to_lower(l.document));
      std::vector<NGrams> terms;
      std::string word;
      while (words >> word) {
        terms.push_back(ngrams(word));
      }
      for (const auto &concept_word : concepts) {
        for (const auto &form : word_forms(concept_word, lang)) {
          NGrams grams = ngrams(form);
          for (const auto &term : terms) {
            double s = cosine(grams, term);
            if (s > l.score) {
              l.score = s;
              l.term = concept_word;
            }
          }
        }
      }
    }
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
    add_lti(l, score, ev);
    mappings.push_back({{"question_term", l.term},
                        {"lti", l.name},
                        {"document", l.document},
                        {"score", score}});
  }
  return mappings;
}

/* ---------- External links (evaluation of other linkers) ---------- */

/* Rule documents with the rules behind them, as rule_evidence_embedding
   compares them: a document of more than max_rules_per_term rules is left
   out */
std::map<std::string, std::vector<const production *>>
rule_documents(agent *thisAgent, const Options &options) {
  std::map<std::string, std::vector<const production *>> by_document, out;
  for (const production *p : all_rules(thisAgent)) {
    by_document[rule_document(rule_name(p))].push_back(p);
  }
  for (auto &kv : by_document) {
    if (!kv.first.empty() &&
        static_cast<int>(kv.second.size()) <= options.max_rules_per_term) {
      out[kv.first] = std::move(kv.second);
    }
  }
  return out;
}

/* Everything the embedding linker compares a question with */
json linker_documents(agent *thisAgent, const Datamap &datamap,
                      const std::vector<std::string> &spans,
                      const Options &options) {
  json docs;
  docs["spans"] = spans;
  docs["datamap"] = json::array();
  for (const auto &kv : datamap_documents(datamap)) {
    json targets = json::array();
    for (const auto &t : kv.second.targets) {
      targets.push_back({path_json(std::get<0>(t)),
                         std::get<1>(t) ? json(std::get<2>(t)) : json(nullptr)});
    }
    docs["datamap"].push_back(
        {{"text", kv.first}, {"kind", kv.second.kind}, {"targets", targets}});
  }
  docs["rules"] = json::array();
  for (const auto &kv : rule_documents(thisAgent, options)) {
    json names = json::array();
    for (const production *p : kv.second) {
      names.push_back(rule_name(p));
    }
    docs["rules"].push_back({{"text", kv.first}, {"rules", names}});
  }
  docs["smem"] = json::array();
  if (options.memory_top_k > 0) {
    for (const auto &l : lti_documents(thisAgent)) {
      docs["smem"].push_back({{"lti", l.name}, {"text", l.document}});
    }
  }
  return docs;
}

double link_score(const json &link) {
  return link.contains("score") && link["score"].is_number()
             ? link["score"].get<double>()
             : 0.0;
}

std::string link_text(const json &link, const char *field) {
  return link.contains(field) && link[field].is_string()
             ? link[field].get<std::string>()
             : std::string();
}

/* The datamap links of the external linker, in the order given */
bool external_mappings(const json &links, std::vector<Mapping> &mappings,
                       std::string &error) {
  if (!links.contains("targets")) {
    return true;
  }
  for (const auto &t : links["targets"]) {
    if (!t.contains("path") || !t["path"].is_array()) {
      error = "Every external target needs a \"path\".";
      return false;
    }
    Target target{t["path"].get<Path>(), false, ""};
    if (t.contains("value") && t["value"].is_string()) {
      target.has_value = true;
      target.value = t["value"].get<std::string>();
    }
    mappings.push_back({link_text(t, "question_term"),
                        link_text(t, "datamap_term"), link_score(t),
                        "external", {target}});
  }
  return true;
}

/* The rules of the external linker's rule documents */
json external_rule_evidence(agent *thisAgent, const json &links,
                            const Options &options, Evidence &ev) {
  json mappings = json::array();
  if (!links.contains("rules")) {
    return mappings;
  }
  auto by_document = rule_documents(thisAgent, options);
  for (const auto &r : links["rules"]) {
    auto it = by_document.find(link_text(r, "document"));
    if (it == by_document.end()) {
      continue;
    }
    json names = json::array();
    for (const production *p : it->second) {
      names.push_back(rule_name(p));
      add_rule(ev, p, "rule", link_score(r));
    }
    mappings.push_back({{"question_term", link_text(r, "question_term")},
                        {"rule_term", it->first},
                        {"score", link_score(r)},
                        {"rules", names}});
  }
  return mappings;
}

/* What the external linker's long-term identifiers hold */
json external_semantic_evidence(agent *thisAgent, const json &links,
                                const Options &options, Evidence &ev) {
  json mappings = json::array();
  if (!links.contains("smem") || options.memory_top_k <= 0) {
    return mappings;
  }
  std::map<std::string, Lti> ltis;
  for (auto &l : lti_documents(thisAgent)) {
    ltis[l.name] = std::move(l);
  }
  for (const auto &s : links["smem"]) {
    auto it = ltis.find(link_text(s, "lti"));
    if (it == ltis.end()) {
      continue;
    }
    add_lti(it->second, link_score(s), ev);
    mappings.push_back({{"question_term", link_text(s, "question_term")},
                        {"lti", it->first},
                        {"document", it->second.document},
                        {"score", link_score(s)}});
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
  const bool external = !options.links_json.empty();
  if (external) {
    options.linker = "external";
  }
  if (options.threshold < 0) {
    options.threshold = external                         ? 0.0
                        : options.linker == "embedding" ? DEFAULT_THRESHOLD_EMBEDDING
                                                        : DEFAULT_THRESHOLD_LEXICAL;
  }
  Datamap datamap;
  std::string error;
  if (!datamap.parse(datamap_json, options.max_depth, error)) {
    return json{{"error", error}};
  }

  std::string lang =
      options.language.empty() ? detect_language(question) : options.language;
  const bool embedding = options.linker == "embedding";
  if (!embedding && !external && options.linker != "lexical") {
    return json{{"error", "The linker is either 'lexical' or 'embedding'."}};
  }
  std::vector<std::string> concepts, spans;
  std::vector<Mapping> mappings;
  SentenceEmbedder *embedder = nullptr;
  json links;
  error.clear();
  if (external) {
    links = json::parse(options.links_json, nullptr, false);
    if (links.is_discarded() || !links.is_object()) {
      return json{{"error", "The external links are not a JSON object."}};
    }
    concepts = question_words(question);
    spans = word_spans(concepts, std::max(1, options.span_words));
    if (!external_mappings(links, mappings, error)) {
      return json{{"error", error}};
    }
  } else if (embedding) {
    std::string dir = options.model_dir;
    if (dir.empty() && std::getenv("SOAR_EMBEDDING_MODEL")) {
      dir = std::getenv("SOAR_EMBEDDING_MODEL");
    }
    if (dir.empty()) {
      return json{{"error", "The embedding linker needs a model directory: "
                            "--model <dir> or SOAR_EMBEDDING_MODEL."}};
    }
    embedder = SentenceEmbedder::open(dir, error);
    if (!embedder) {
      return json{{"error", error}};
    }
    concepts = question_words(question);
    spans = word_spans(concepts, std::max(1, options.span_words));
    mappings = match_embedding(*embedder, spans, datamap, options.threshold,
                               options.top_k > 0 ? options.top_k : 5, error);
    if (!error.empty()) {
      return json{{"error", error}};
    }
  } else {
    concepts = extract_concepts(question, lang);
    mappings = match(concepts, datamap, lang, options.threshold,
                     options.top_k > 0 ? options.top_k : 1);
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
    if (external) {
      rule_mappings = external_rule_evidence(thisAgent, links, options, ev);
    } else if (embedding) {
      rule_mappings =
          rule_evidence_embedding(thisAgent, *embedder, spans, options, ev, error);
      if (!error.empty()) {
        return json{{"error", error}};
      }
    } else {
      Options lexical = options;
      lexical.top_k = options.top_k > 0 ? options.top_k : 1;
      rule_mappings = rule_evidence(thisAgent, concepts, lang, lexical, ev);
    }
    episode_evidence(thisAgent, query, options, ev);
    smem_mappings =
        external ? external_semantic_evidence(thisAgent, links, options, ev)
                 : semantic_evidence(thisAgent, embedder, spans, concepts, lang,
                                     options, ev, error);
    if (!error.empty()) {
      return json{{"error", error}};
    }
    context_evidence(thisAgent, wm, log, ev);
  }

  json out;
  out["question"] = question;
  out["language"] = lang;
  out["concepts"] = concepts;
  out["linker"] = options.linker;
  out["mappings"] = json::array();
  for (const auto &m : mappings) {
    json targets = json::array();
    for (const auto &t : m.targets) {
      targets.push_back(
          {path_json(t.path), t.has_value ? json(t.value) : json(nullptr)});
    }
    out["mappings"].push_back({{"question_term", m.question_term},
                               {"datamap_term", m.datamap_term},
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
  if (options.documents) {
    out["documents"] = linker_documents(
        thisAgent, datamap,
        spans.empty() ? word_spans(question_words(question),
                                   std::max(1, options.span_words))
                      : spans,
        options);
  }
  return out;
}

std::string format_retrieval(const json &result) {
  std::ostringstream s;
  s << "Concepts (" << result.value("language", "") << "):";
  for (const auto &c : result["concepts"]) {
    s << " " << c.get<std::string>();
  }
  s << "\n";
  if (result["mappings"].empty() && result["rule_mappings"].empty()) {
    s << "No datamap term or rule name matches the question.\n";
  }
  if (!result["mappings"].empty()) {
    s << "Mappings:\n";
    for (const auto &m : result["mappings"]) {
      s << "  " << m["question_term"].get<std::string>() << " -> "
        << m["datamap_term"].get<std::string>() << " ("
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
      s << "  " << m["question_term"].get<std::string>() << " -> "
        << m["rule_term"].get<std::string>() << " (" << m["score"].get<double>()
        << "): " << m["rules"].size() << " rules\n";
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
