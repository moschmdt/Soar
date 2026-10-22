/*************************************************************************
 * PLEASE SEE THE FILE "license.txt" (INCLUDED WITH THIS SOFTWARE PACKAGE)
 * FOR LICENSE AND COPYRIGHT INFORMATION.
 *************************************************************************/

#include "question_classifier.h"

#include <algorithm>
#include <fstream>
#include <sstream>

namespace soar {
namespace mcp {

namespace {

std::string trim(const std::string &s) {
  size_t b = s.find_first_not_of(" \t\r\n");
  size_t e = s.find_last_not_of(" \t\r\n");
  return b == std::string::npos ? "" : s.substr(b, e - b + 1);
}

/* Splits CSV text into records of fields: ';' separates fields, '"' quotes
   a field that may contain ';', newlines and doubled quotes */
std::vector<std::vector<std::string>> parse_csv(const std::string &text) {
  std::vector<std::vector<std::string>> records;
  std::vector<std::string> record;
  std::string field;
  bool quoted = false;
  for (size_t i = 0; i < text.size(); i++) {
    char c = text[i];
    if (quoted) {
      if (c == '"' && i + 1 < text.size() && text[i + 1] == '"') {
        field += '"';
        i++;
      } else if (c == '"') {
        quoted = false;
      } else {
        field += c;
      }
    } else if (c == '"') {
      quoted = true;
    } else if (c == ';') {
      record.push_back(field);
      field.clear();
    } else if (c == '\n' || c == '\r') {
      if (c == '\r' && i + 1 < text.size() && text[i + 1] == '\n') {
        i++;
      }
      record.push_back(field);
      field.clear();
      records.push_back(record);
      record.clear();
    } else {
      field += c;
    }
  }
  if (!field.empty() || !record.empty()) {
    record.push_back(field);
    records.push_back(record);
  }
  return records;
}

} // namespace

bool read_csv(const std::string &path,
              std::vector<std::map<std::string, std::string>> &rows,
              std::string &error) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    error = "Cannot read '" + path + "'.";
    return false;
  }
  std::ostringstream text;
  text << in.rdbuf();
  std::vector<std::vector<std::string>> records = parse_csv(text.str());
  if (records.empty()) {
    error = "'" + path + "' is empty.";
    return false;
  }
  const std::vector<std::string> &header = records[0];
  for (size_t r = 1; r < records.size(); r++) {
    if (records[r].size() == 1 && records[r][0].empty()) {
      continue; /* blank line */
    }
    std::map<std::string, std::string> row;
    for (size_t c = 0; c < header.size(); c++) {
      row[header[c]] = c < records[r].size() ? records[r][c] : "";
    }
    rows.push_back(row);
  }
  return true;
}

bool QuestionClassifier::load(const std::string &csv_path, std::string &error) {
  std::vector<std::map<std::string, std::string>> rows;
  if (!read_csv(csv_path, rows, error)) {
    return false;
  }
  if (rows.empty() || !rows[0].count("Question") || !rows[0].count("Group")) {
    error = "'" + csv_path + "' needs the columns Question and Group.";
    return false;
  }
  for (const auto &row : rows) {
    std::vector<std::string> categories;
    std::stringstream groups(row.at("Group"));
    std::string c;
    while (std::getline(groups, c, ',')) {
      if (!trim(c).empty()) {
        categories.push_back(trim(c));
      }
    }
    auto imp = row.find("Q_Importance");
    double importance = 0.0;
    bool has_importance = imp != row.end() && !trim(imp->second).empty();
    if (has_importance) {
      importance = std::stod(imp->second);
    }
    add(row.at("Question"), categories, importance, has_importance);
  }
  return true;
}

void QuestionClassifier::add(const std::string &question,
                             const std::vector<std::string> &categories,
                             double importance, bool has_importance) {
  examples.push_back(
      {soar::explain::ngrams(soar::explain::to_lower(question)), categories});
  if (!has_importance) {
    return;
  }
  for (const auto &c : categories) {
    std::vector<double> &r = ratings[c];
    r.push_back(importance);
    double sum = 0.0;
    for (double x : r) {
      sum += x;
    }
    criticality_table[c] = (sum / r.size() - 1.0) / (5.0 - 1.0);
  }
}

std::pair<std::string, double>
QuestionClassifier::classify(const std::string &question) const {
  soar::explain::NGrams v =
      soar::explain::ngrams(soar::explain::to_lower(question));
  std::vector<std::pair<double, size_t>> sims;
  for (size_t i = 0; i < examples.size(); i++) {
    sims.push_back({soar::explain::cosine(v, examples[i].grams), i});
  }
  std::stable_sort(
      sims.begin(), sims.end(),
      [](const std::pair<double, size_t> &a,
         const std::pair<double, size_t> &b) { return a.first > b.first; });
  std::map<std::string, double> votes;
  for (size_t n = 0; n < sims.size() && n < static_cast<size_t>(k); n++) {
    const Example &e = examples[sims[n].second];
    for (const auto &c : e.categories) {
      votes[c] += sims[n].first / e.categories.size();
    }
  }
  double total = 0.0;
  std::string category;
  for (const auto &kv : votes) {
    total += kv.second;
    if (category.empty() || kv.second > votes.at(category)) {
      category = kv.first;
    }
  }
  if (total == 0.0) {
    return {"", 0.0};
  }
  return {category, votes.at(category) / total};
}

double QuestionClassifier::criticality(const std::string &category) const {
  auto it = criticality_table.find(category);
  return it == criticality_table.end() ? 1.0 : it->second;
}

} // namespace mcp
} // namespace soar
