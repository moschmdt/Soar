/*************************************************************************
 * PLEASE SEE THE FILE "license.txt" (INCLUDED WITH THIS SOFTWARE PACKAGE)
 * FOR LICENSE AND COPYRIGHT INFORMATION.
 *************************************************************************/

/*************************************************************************
 *
 *  file:  datamap_text.h
 *
 * =======================================================================
 *  The agent's datamap as text for an LLM, and its lines as entries an
 *  LLM can cite:
 *
 *    explain datamap [--json]
 *
 *  prints the datamap stored in the agent (load datamap, SML set_datamap,
 *  a loaded snapshot) as text, or with --json each line of that text as
 *  an entry. A client sends the text to its LLM when it connects, so that
 *  the LLM knows what the agent can represent before it asks.
 * =======================================================================
 */

#ifndef DATAMAP_TEXT_H
#define DATAMAP_TEXT_H

#include <string>

#include <nlohmann/json.hpp>

namespace soar {
namespace explain {

/* The whole datamap of a VisualSoar project (.vsa.json), without its file
   layout, as context for an LLM: one section for the top state and one for
   each substate of a high-level operator or impasse in the layout, each
   attribute on a line with its type, enumeration values and comment, the
   attributes of an identifier indented below it. An identifier is listed once,
   where it is found first; elsewhere a line refers to that place ('like ^x'),
   so the text grows with the datamap's edges, not with its paths. Empty if the
   text holds no datamap. */
std::string datamap_text(const std::string &vsa_json);

/* Every line of datamap_text as an entry an LLM can cite, in the order of
   the text: a JSON array of {"state": "top" or the substate's name,
   "path": the attributes from the state joined by '.', each with its label
   where it repeats, as in operator (fill).fill-jug, "type": the rest of the
   line without the comment}. Empty if the text holds no datamap. */
nlohmann::json datamap_entries(const std::string &vsa_json);

} // namespace explain
} // namespace soar

#endif
