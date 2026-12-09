/*************************************************************************
 * PLEASE SEE THE FILE "license.txt" (INCLUDED WITH THIS SOFTWARE PACKAGE)
 * FOR LICENSE AND COPYRIGHT INFORMATION.
 *************************************************************************/

#include "datamap_text.h"

#include <algorithm>
#include <cctype>
#include <deque>
#include <map>
#include <set>
#include <sstream>
#include <vector>

namespace soar {
namespace explain {

/* Named, not anonymous: the kernel is built as one translation unit
   (SoarKernel.cxx), in which every file's helpers meet */
namespace datamap_rendering {

using json = nlohmann::json;

/* Text on one line: line breaks and runs of white space become one space */
std::string one_line(const std::string &text) {
  std::istringstream words(text);
  std::string word, out;
  while (words >> word) {
    out += (out.empty() ? "" : " ") + word;
  }
  return out;
}

std::string text_of(const json &object, const char *key) {
  auto it = object.find(key);
  return it != object.end() && it->is_string() ? it->get<std::string>() : "";
}

std::string number_of(const json &object, const char *key) {
  auto it = object.find(key);
  return it != object.end() && it->is_number() ? it->dump() : "";
}

/* The datamap of a VisualSoar project as text: one section per state, each
   identifier's attributes listed once */
class DatamapText {
public:
  bool read(const std::string &vsa_json);
  std::string text();
  struct Entry {
    std::string state, path, type;
  };
  std::vector<Entry> entries; /* every line of text(), once it ran */

private:
  struct Edge {
    std::string name, to, comment;
  };
  struct Vertex {
    std::string type, min, max;
    std::vector<std::string> choices;
    std::vector<Edge> edges; /* by name; repeated names in project order */
  };
  struct State {
    std::string root, name; /* the name is empty for the top state */
  };
  struct Place {
    size_t state;
    std::string path; /* without its leading ^ */
  };

  void add_states(const json &node, const std::string &path);
  void place();
  bool listed_apart(const std::string &id) const;
  std::string step(const Vertex &parent, const Edge &edge) const;
  std::string type(const std::string &id, size_t here) const;
  std::string state(size_t s, size_t here) const;
  void list(const Vertex &vertex, const std::string &path, int depth,
            size_t here, std::ostringstream &s);

  std::map<std::string, Vertex> vertices;
  std::vector<State> states; /* the top state first */
  std::map<std::string, size_t> state_of_root;
  std::map<std::string, Place> home; /* where an identifier's attributes are */
  std::set<std::string> listed;
};

bool DatamapText::read(const std::string &vsa_json) {
  json doc = json::parse(vsa_json, nullptr, false);
  if (doc.is_discarded()) {
    return false;
  }
  auto datamap = doc.find("datamap");
  if (datamap == doc.end()) {
    return false;
  }
  auto all = datamap->find("vertices");
  if (all == datamap->end() || !all->is_array()) {
    return false;
  }
  for (const json &v : *all) {
    std::string id = text_of(v, "id");
    if (id.empty()) {
      continue;
    }
    Vertex &vertex = vertices[id];
    vertex.type = text_of(v, "type");
    vertex.min = number_of(v, "min");
    vertex.max = number_of(v, "max");
    auto choices = v.find("choices");
    if (choices != v.end() && choices->is_array()) {
      for (const json &c : *choices) {
        if (c.is_string()) {
          vertex.choices.push_back(c.get<std::string>());
        }
      }
    }
    auto edges = v.find("outEdges");
    if (edges != v.end() && edges->is_array()) {
      for (const json &e : *edges) {
        Edge edge{text_of(e, "name"), text_of(e, "toId"),
                  text_of(e, "comment")};
        if (!edge.name.empty() && !edge.to.empty()) {
          vertex.edges.push_back(edge);
        }
      }
    }
    std::stable_sort(
        vertex.edges.begin(), vertex.edges.end(),
        [](const Edge &a, const Edge &b) { return a.name < b.name; });
  }
  std::string root = text_of(*datamap, "rootId");
  auto top = vertices.find(root);
  if (top == vertices.end() || top->second.type != "SOAR_ID") {
    return false;
  }
  states.push_back({root, ""});
  state_of_root[root] = 0;
  auto layout = doc.find("layout");
  if (layout != doc.end()) {
    add_states(*layout, "");
  }
  for (const State &s : states) {
    if (!vertices[s.root].edges.empty()) {
      place();
      return true;
    }
  }
  return false;
}

/* A layout node with a dmId (a high-level operator, impasse or file
   operator) owns the datamap of its substate: the root of another state */
void DatamapText::add_states(const json &node, const std::string &path) {
  std::string here = path;
  auto dm = node.find("dmId");
  if (dm != node.end() && dm->is_string()) {
    std::string name = text_of(node, "name");
    here = path.empty() ? name : path + " > " + name;
    std::string root = dm->get<std::string>();
    auto v = vertices.find(root);
    if (v != vertices.end() && v->second.type == "SOAR_ID" &&
        !state_of_root.count(root)) {
      state_of_root[root] = states.size();
      states.push_back({root, here});
    }
  }
  auto children = node.find("children");
  if (children != node.end() && children->is_array()) {
    for (const json &child : *children) {
      add_states(child, here);
    }
  }
}

/* Whether an identifier's attributes are listed under one place of their own:
   it has some, and it is not the root of a state */
bool DatamapText::listed_apart(const std::string &id) const {
  auto v = vertices.find(id);
  return v != vertices.end() && v->second.type == "SOAR_ID" &&
         !v->second.edges.empty() && !state_of_root.count(id);
}

/* Every identifier is listed where it is found first: state by state, the
   shortest path, attributes by name */
void DatamapText::place() {
  for (size_t s = 0; s < states.size(); s++) {
    std::deque<std::pair<std::string, std::string>> queue{{states[s].root, ""}};
    while (!queue.empty()) {
      auto [id, path] = queue.front();
      queue.pop_front();
      const Vertex &vertex = vertices[id];
      for (const Edge &e : vertex.edges) {
        if (!listed_apart(e.to) || home.count(e.to)) {
          continue;
        }
        std::string p = (path.empty() ? "" : path + ".") + step(vertex, e);
        home[e.to] = {s, p};
        queue.emplace_back(e.to, p);
      }
    }
  }
}

/* One step of a path: an attribute's name and, if the identifier has it more
   than once, which one: by the value of its ^name if that tells them apart,
   else by position */
std::string DatamapText::step(const Vertex &parent, const Edge &edge) const {
  std::vector<std::string> names;
  size_t position = 0;
  for (const Edge &e : parent.edges) {
    if (e.name != edge.name) {
      continue;
    }
    if (&e == &edge) {
      position = names.size();
    }
    std::string label;
    auto v = vertices.find(e.to);
    if (v != vertices.end()) {
      for (const Edge &n : v->second.edges) {
        auto c = vertices.find(n.to);
        if (n.name == "name" && c != vertices.end() &&
            c->second.type == "ENUMERATION" && c->second.choices.size() == 1) {
          label = c->second.choices[0];
        }
      }
    }
    names.push_back(label);
  }
  if (names.size() < 2) {
    return edge.name;
  }
  std::string label = names[position];
  if (label.empty() || std::count(names.begin(), names.end(), label) > 1) {
    label = std::to_string(position + 1);
  }
  return edge.name + " (" + label + ")";
}

std::string DatamapText::state(size_t s, size_t here) const {
  if (s == here) {
    return "this state";
  }
  return s == 0 ? "the top state" : "the state of " + states[s].name;
}

std::string DatamapText::type(const std::string &id, size_t here) const {
  auto v = vertices.find(id);
  if (v == vertices.end()) {
    return "unknown";
  }
  auto root = state_of_root.find(id);
  if (root != state_of_root.end()) {
    return "identifier, " + state(root->second, here);
  }
  const Vertex &vertex = v->second;
  if (vertex.type == "SOAR_ID") {
    return "identifier";
  }
  if (vertex.type == "ENUMERATION") {
    std::string text = "enumeration";
    for (size_t i = 0; i < vertex.choices.size(); i++) {
      text += (i ? ", " : " ") + vertex.choices[i];
    }
    return text;
  }
  if (vertex.type == "INTEGER") {
    if (!vertex.min.empty() && !vertex.max.empty()) {
      return "integer " + vertex.min + ".." + vertex.max;
    }
    if (!vertex.min.empty()) {
      return "integer from " + vertex.min;
    }
    return vertex.max.empty() ? "integer" : "integer up to " + vertex.max;
  }
  std::string text = vertex.type;
  std::transform(text.begin(), text.end(), text.begin(),
                 [](unsigned char c) { return std::tolower(c); });
  return text; /* float, string */
}

/* The attributes of an identifier, each on a line, indented by depth; an
   identifier listed elsewhere refers to that place */
void DatamapText::list(const Vertex &vertex, const std::string &path, int depth,
                       size_t here, std::ostringstream &s) {
  for (const Edge &e : vertex.edges) {
    std::string p = (path.empty() ? "" : path + ".") + step(vertex, e);
    std::ostringstream line;
    line << type(e.to, here);
    bool expand = false;
    auto h = home.find(e.to);
    if (h != home.end()) {
      const Place &at = h->second;
      if (at.state == here && at.path == p && listed.insert(e.to).second) {
        expand = true;
      } else {
        line << ", like ^" << at.path;
        if (at.state != here) {
          line << (at.state == 0 ? " in the top state"
                                 : " in the substate " + states[at.state].name);
        }
      }
    }
    s << std::string(2 * depth, ' ') << '^' << e.name << ": " << line.str();
    entries.push_back({here == 0 ? "top" : states[here].name, p, line.str()});
    if (!e.comment.empty()) {
      s << "  # " << one_line(e.comment);
    }
    s << "\n";
    if (expand) {
      list(vertices[e.to], p, depth + 1, here, s);
    }
  }
}

std::string DatamapText::text() {
  std::ostringstream s;
  s << "The agent's datamap, from its VisualSoar project: what its states "
       "can hold, not what they hold now; the values come only from the "
       "tools. One section per state: the top state, then each substate "
       "the project describes, named by the path of operators and impasses "
       "that leads to it (an operator's substate arises when the agent "
       "selects the operator and no rule applies it). Each line is an "
       "attribute and its type: identifier, integer, float, string, or "
       "enumeration with its values; the attributes of an identifier follow "
       "it, indented. 'like ^x' marks an identifier whose attributes are "
       "listed at ^x. An attribute that occurs more than once is told apart "
       "by its ^name or its position, as in ^operator (fill). Comments follow "
       "'#'.\n";
  for (size_t i = 0; i < states.size(); i++) {
    s << "\n"
      << (i == 0 ? std::string("Top state") : "Substate " + states[i].name)
      << ":\n";
    list(vertices[states[i].root], "", 0, i, s);
  }
  return s.str();
}

} // namespace datamap_rendering

std::string datamap_text(const std::string &vsa_json) {
  datamap_rendering::DatamapText datamap;
  return datamap.read(vsa_json) ? datamap.text() : "";
}

nlohmann::json datamap_entries(const std::string &vsa_json) {
  nlohmann::json out = nlohmann::json::array();
  datamap_rendering::DatamapText datamap;
  if (!datamap.read(vsa_json)) {
    return out;
  }
  datamap.text();
  for (const auto &e : datamap.entries) {
    out.push_back({{"state", e.state}, {"path", e.path}, {"type", e.type}});
  }
  return out;
}

} // namespace explain
} // namespace soar
