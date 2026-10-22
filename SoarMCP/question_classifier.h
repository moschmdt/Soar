/*************************************************************************
 * PLEASE SEE THE FILE "license.txt" (INCLUDED WITH THIS SOFTWARE PACKAGE)
 * FOR LICENSE AND COPYRIGHT INFORMATION.
 *************************************************************************/

/*************************************************************************
 *
 *  file:  question_classifier.h
 *
 * =======================================================================
 *  Question category and its criticality, learned from a labelled
 *  question dataset such as the one of Wachowiak et al. (CSV with ';',
 *  columns Question, Group and Q_Importance). The dataset is not part of
 *  Soar; soar-mcp loads it from a file.
 *
 *  A question gets the category of its k most similar dataset questions
 *  (cosine of character trigrams, votes weighted by similarity). A
 *  category's criticality is its mean importance rating mapped from 1..5
 *  to [0, 1], until an expert rating replaces it (--criticality).
 * =======================================================================
 */

#ifndef SOAR_MCP_QUESTION_CLASSIFIER_H
#define SOAR_MCP_QUESTION_CLASSIFIER_H

#include "explain_question.h"

#include <map>
#include <string>
#include <utility>
#include <vector>

namespace soar {
namespace mcp {

/* Rows of a ';'-separated CSV file with a header (RFC 4180 quoting) */
bool read_csv(const std::string &path,
              std::vector<std::map<std::string, std::string>> &rows,
              std::string &error);

class QuestionClassifier {
public:
  explicit QuestionClassifier(int k = 7) : k(k) {}

  bool load(const std::string &csv_path, std::string &error);
  void add(const std::string &question,
           const std::vector<std::string> &categories, double importance,
           bool has_importance);
  /* Replaces the criticality table, e.g. with expert ratings */
  void set_criticality(const std::map<std::string, double> &table) {
    criticality_table = table;
  }

  /* (category, confidence); empty category without examples */
  std::pair<std::string, double> classify(const std::string &question) const;
  /* Criticality in [0, 1]; an unknown category counts as fully critical */
  double criticality(const std::string &category) const;
  bool empty() const { return examples.empty(); }

private:
  struct Example {
    soar::explain::NGrams grams;
    std::vector<std::string> categories;
  };
  int k;
  std::vector<Example> examples;
  std::map<std::string, std::vector<double>> ratings;
  std::map<std::string, double> criticality_table;
};

} // namespace mcp
} // namespace soar

#endif
