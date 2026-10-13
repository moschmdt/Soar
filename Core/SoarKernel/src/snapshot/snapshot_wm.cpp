/*************************************************************************
 *
 *  file:  snapshot_wm.cpp
 *
 * =======================================================================
 *  Working memory part of the snapshot: saves and restores the goal stack,
 *  every wme with its identifiers and timetag, the preferences and
 *  instantiations that support them, and the counters that drive
 *  identifier and timetag generation.
 *
 *  Supported: agents that are stopped between phases, with any goal stack,
 *  as long as chunking is off and no justification exists. Everything that
 *  is not supported yet is detected when saving, so a snapshot never
 *  silently loses state.
 *
 *  Restoring does not fire any rule. A freshly created agent already
 *  contains the architecture's wmes (S1, its io structure, ...) with the
 *  same timetags as in the snapshot. Substates are created with the
 *  kernel's own goal creation code after the identifier and timetag
 *  counters were set to the values they had originally, which yields the
 *  same identifiers and timetags. All other wmes are created with their
 *  saved timetags, preferences are attached to their slots, and the rete
 *  matches that were already instantiated in the snapshot are linked to
 *  their saved instantiations instead of being fired again.
 *
 *  Instantiations of substates keep their full condition lists, including
 *  the wmes and preferences they refer to after those left working memory
 *  ("zombies"), because the chunker backtraces through them when a result
 *  is returned.
 * =======================================================================
 */

#include "snapshot.h"

#include "agent.h"
#include "condition.h"
#include "decide.h"
#include "ebc.h"
#include "ebc_settings.h"
#include "episodic_memory.h"
#include "instantiation.h"
#include "io_link.h"
#include "mem.h"
#include "preference.h"
#include "production.h"
#include "reinforcement_learning.h"
#include "rete.h"
#include "semantic_memory.h"
#include "slot.h"
#include "soar_rand.h"
#include "symbol.h"
#include "symbol_manager.h"
#include "test.h"
#include "working_memory.h"
#include "working_memory_activation.h"

#include <algorithm>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace soar
{
namespace snapshot
{

using json = nlohmann::json;

namespace
{

/* ------------------------------------------------------------------ */
/* Symbols                                                             */
/* ------------------------------------------------------------------ */

/* Identifiers carry their level so that they can be recreated at the right level */
json symbol_to_json(Symbol* s)
{
    switch (s->symbol_type)
    {
        case IDENTIFIER_SYMBOL_TYPE:
            return json::array({"i", std::string(1, s->id->name_letter), s->id->name_number, static_cast<int>(s->id->level), s->id->LTI_ID});
        case STR_CONSTANT_SYMBOL_TYPE:
            return json::array({"s", std::string(s->sc->name)});
        case INT_CONSTANT_SYMBOL_TYPE:
            return json::array({"n", static_cast<int64_t>(s->ic->value)});
        case FLOAT_CONSTANT_SYMBOL_TYPE:
            return json::array({"f", s->fc->value});
        case VARIABLE_SYMBOL_TYPE:
            return json::array({"v", std::string(s->var->name)});
        default:
            return json();
    }
}

/* Two symbols are the same if kind and name/value agree, an identifier's level may differ */
bool symbol_json_equal(const json& x, const json& y)
{
    if (!x.is_array() || !y.is_array() || x.size() < 2 || y.size() < 2)
    {
        return false;
    }
    if (x.at(0) != y.at(0))
    {
        return false;
    }
    if (x.at(0).get<std::string>() == "i")
    {
        return x.at(1) == y.at(1) && x.at(2) == y.at(2);
    }
    return x.at(1) == y.at(1);
}

/* Keeps one reference on every symbol the restore touches until it is done */
class SymbolHolder
{
  public:
    explicit SymbolHolder(agent* thisAgent) : thisAgent(thisAgent) {}
    ~SymbolHolder()
    {
        for (Symbol* s : held)
        {
            thisAgent->symbolManager->symbol_remove_ref(&s);
        }
    }

    Symbol* make(const json& j)
    {
        const std::string kind = j.at(0).get<std::string>();
        Symbol* s = nullptr;
        if (kind == "i")
        {
            const char letter = j.at(1).get<std::string>().at(0);
            const uint64_t number = j.at(2).get<uint64_t>();
            s = thisAgent->symbolManager->find_identifier(letter, number);
            if (s)
            {
                thisAgent->symbolManager->symbol_add_ref(s);
            }
            else
            {
                const goal_stack_level level = static_cast<goal_stack_level>(j.size() > 3 ? j.at(3).get<int>() : TOP_GOAL_LEVEL);
                s = thisAgent->symbolManager->make_new_identifier(letter, level, number, false);
                if (j.size() > 4 && j.at(4).get<uint64_t>() != 0)
                {
                    thisAgent->SMem->restore_lti(s, j.at(4).get<uint64_t>());
                }
            }
        }
        else if (kind == "s")
        {
            s = thisAgent->symbolManager->make_str_constant(j.at(1).get<std::string>().c_str());
        }
        else if (kind == "n")
        {
            s = thisAgent->symbolManager->make_int_constant(j.at(1).get<int64_t>());
        }
        else if (kind == "f")
        {
            s = thisAgent->symbolManager->make_float_constant(j.at(1).get<double>());
        }
        else if (kind == "v")
        {
            s = thisAgent->symbolManager->make_variable(j.at(1).get<std::string>().c_str());
        }
        if (s)
        {
            held.push_back(s);
        }
        return s;
    }

  private:
    agent* thisAgent;
    std::vector<Symbol*> held;
};

/* ------------------------------------------------------------------ */
/* Tests and conditions                                                */
/* ------------------------------------------------------------------ */

json test_to_json(test t)
{
    if (!t)
    {
        return json();
    }
    json j;
    j["t"] = static_cast<int>(t->type);
    switch (t->type)
    {
        case DISJUNCTION_TEST:
        {
            json items = json::array();
            for (cons* c = t->data.disjunction_list; c; c = c->rest)
            {
                items.push_back(symbol_to_json(static_cast<Symbol*>(c->first)));
            }
            j["d"] = items;
            break;
        }
        case CONJUNCTIVE_TEST:
        {
            json items = json::array();
            for (cons* c = t->data.conjunct_list; c; c = c->rest)
            {
                items.push_back(test_to_json(static_cast<test>(c->first)));
            }
            j["c"] = items;
            break;
        }
        case GOAL_ID_TEST:
        case IMPASSE_ID_TEST:
            break;
        default:
            if (t->data.referent)
            {
                j["r"] = symbol_to_json(t->data.referent);
            }
            break;
    }
    return j;
}

test test_from_json(agent* a, SymbolHolder& symbols, const json& j)
{
    if (j.is_null())
    {
        return nullptr;
    }
    const TestType type = static_cast<TestType>(j.at("t").get<int>());
    switch (type)
    {
        case CONJUNCTIVE_TEST:
        {
            /* add_test puts a new test at the head of the conjunct list, so add them back to front */
            test result = nullptr;
            const json& items = j.at("c");
            for (auto it = items.rbegin(); it != items.rend(); ++it)
            {
                add_test(a, &result, test_from_json(a, symbols, *it));
            }
            return result;
        }
        case DISJUNCTION_TEST:
        {
            test t = make_test(a, nullptr, DISJUNCTION_TEST);
            cons* tail = nullptr;
            for (const json& item : j.at("d"))
            {
                Symbol* s = symbols.make(item);
                a->symbolManager->symbol_add_ref(s);
                cons* c = nullptr;
                allocate_cons(a, &c);
                c->first = s;
                c->rest = nullptr;
                if (tail)
                {
                    tail->rest = c;
                }
                else
                {
                    t->data.disjunction_list = c;
                }
                tail = c;
            }
            return t;
        }
        case GOAL_ID_TEST:
        case IMPASSE_ID_TEST:
            return make_test(a, nullptr, type);
        default:
            return make_test(a, j.contains("r") ? symbols.make(j.at("r")) : nullptr, type);
    }
}

/* ------------------------------------------------------------------ */
/* Scalar agent state                                                  */
/* ------------------------------------------------------------------ */

struct CounterRef
{
    const char* name;
    uint64_t* ptr;
};

std::vector<CounterRef> counters(agent* a)
{
    return {
        {"d_cycle_count", &a->d_cycle_count},
        {"e_cycle_count", &a->e_cycle_count},
        {"e_cycles_this_d_cycle", &a->e_cycles_this_d_cycle},
        {"pe_cycle_count", &a->pe_cycle_count},
        {"pe_cycles_this_d_cycle", &a->pe_cycles_this_d_cycle},
        {"inner_e_cycle_count", &a->inner_e_cycle_count},
        {"decide_phases_count", &a->decide_phases_count},
        {"production_firing_count", &a->production_firing_count},
        {"start_dc_production_firing_count", &a->start_dc_production_firing_count},
        {"d_cycle_last_output", &a->d_cycle_last_output},
        {"run_phase_count", &a->run_phase_count},
        {"run_elaboration_count", &a->run_elaboration_count},
        {"run_last_output_count", &a->run_last_output_count},
        {"run_generated_output_count", &a->run_generated_output_count},
        {"wme_addition_count", &a->wme_addition_count},
        {"wme_removal_count", &a->wme_removal_count},
        {"max_wm_size", &a->max_wm_size},
        {"num_wm_sizes_accumulated", &a->num_wm_sizes_accumulated},
        {"init_count", &a->init_count},
    };
}

int level_of(Symbol* goal)
{
    return goal ? static_cast<int>(goal->id->level) : 0;
}

Symbol* goal_at_level(agent* a, int level)
{
    for (Symbol* g = a->top_goal; g; g = g->id->lower_goal)
    {
        if (static_cast<int>(g->id->level) == level)
        {
            return g;
        }
    }
    return nullptr;
}

json save_scalars(agent* a)
{
    json j;
    for (const CounterRef& c : counters(a))
    {
        j[c.name] = *c.ptr;
    }
    j["cumulative_wm_size"] = a->cumulative_wm_size;
    j["current_phase"] = static_cast<int>(a->current_phase);
    j["firing_type"] = a->FIRING_TYPE;
    j["input_period"] = a->input_period;
    j["input_cycle_flag"] = a->input_cycle_flag;
    j["active_level"] = static_cast<int64_t>(a->active_level);
    j["highest_active_level"] = static_cast<int64_t>(a->highest_active_level);
    j["change_level"] = static_cast<int64_t>(a->change_level);
    j["next_change_level"] = static_cast<int64_t>(a->next_change_level);
    j["active_goal"] = level_of(a->active_goal);
    j["highest_active_goal"] = level_of(a->highest_active_goal);
    j["wma_d_cycle_count"] = static_cast<uint64_t>(a->WM->wma_d_cycle_count);
    j["inst_id_counter"] = a->explanationBasedChunker->get_instantiation_count();
    j["prod_id_counter"] = a->explanationBasedChunker->get_production_count();
    j["current_wme_timetag"] = a->current_wme_timetag;
    {
        json naming = json::array();
        for (int i = 0; i < 4; i++)
        {
            naming.push_back(*a->explanationBasedChunker->naming_counters(i));
        }
        j["naming_counters"] = naming;
    }
    j["system_halted"] = a->system_halted;
    j["rl_template_count"] = a->RL->rl_template_count;
    j["rl_update_error"] = a->RL->rl_stats->update_error->get_value();
    j["rl_total_reward"] = a->RL->rl_stats->total_reward->get_value();
    j["rl_global_reward"] = a->RL->rl_stats->global_reward->get_value();
    j["ol_reported"] = true;
    for (output_link* ol = a->existing_output_links; ol; ol = ol->next)
    {
        if (ol->status != 1 /* UNCHANGED_OL_STATUS */)
        {
            j["ol_reported"] = false;
        }
    }

    json ids = json::array();
    for (int i = 0; i < 26; i++)
    {
        ids.push_back(*a->symbolManager->get_id_counter(i));
    }
    j["id_counters"] = ids;

    std::vector<uint32_t> rng;
    SoarSaveRNGState(rng);
    j["rng"] = rng;
    return j;
}

uint64_t timetag_of(wme* w)
{
    return w ? w->timetag : 0;
}

/* Everything the kernel keeps per state beyond its wmes */
json save_goal(agent* a, Symbol* g)
{
    json j;
    j["id"] = symbol_to_json(g);
    j["level"] = static_cast<int>(g->id->level);
    j["impasse_type"] = static_cast<int>(g->id->impasse_type);
    j["did_PE"] = g->id->did_PE;
    j["saved_firing_type"] = g->id->saved_firing_type;
    j["allow_bottom_up_chunks"] = g->id->allow_bottom_up_chunks;

    /* How the state came to be: the attribute of the impasse and the wmes the creation made */
    json attribute;
    uint64_t first_timetag = 0;
    for (wme* w = g->id->impasse_wmes; w; w = w->next)
    {
        if (w->attr == a->symbolManager->soarSymbols.attribute_symbol)
        {
            attribute = symbol_to_json(w->value);
        }
        if (w->attr == a->symbolManager->soarSymbols.type_symbol && (first_timetag == 0 || w->timetag < first_timetag))
        {
            first_timetag = w->timetag;
        }
    }
    j["attribute"] = attribute;
    j["first_timetag"] = first_timetag;

    epmem_data* e = g->id->epmem_info;
    smem_data* sm = g->id->smem_info;
    rl_data* rl = g->id->rl_info;

    json arch;
    arch["rl_link"] = timetag_of(rl->rl_link_wme);
    arch["epmem_link"] = timetag_of(e->epmem_link_wme);
    arch["epmem_cmd"] = timetag_of(e->cmd_wme);
    arch["epmem_result"] = timetag_of(e->result_wme);
    arch["epmem_time"] = timetag_of(e->epmem_time_wme);
    arch["smem_link"] = timetag_of(sm->smem_link_wme);
    arch["smem_cmd"] = timetag_of(sm->cmd_wme);
    arch["smem_result"] = timetag_of(sm->result_wme);
    j["arch"] = arch;

    /* The identifiers created together with the state, in the order they were created */
    json arch_ids = json::array();
    arch_ids.push_back(symbol_to_json(g));
    for (wme* w : {rl->rl_link_wme, e->epmem_link_wme, e->cmd_wme, e->result_wme, sm->smem_link_wme, sm->cmd_wme, sm->result_wme})
    {
        if (w && w->value->symbol_type == IDENTIFIER_SYMBOL_TYPE)
        {
            arch_ids.push_back(symbol_to_json(w->value));
        }
    }
    j["arch_ids"] = arch_ids;

    j["epmem_last_ol_time"] = e->last_ol_time;
    j["epmem_last_ol_count"] = e->last_ol_count;
    j["epmem_last_cmd_time"] = e->last_cmd_time;
    j["epmem_last_cmd_count"] = e->last_cmd_count;
    j["epmem_last_memory"] = static_cast<uint64_t>(e->last_memory);
    j["smem_last_cmd_time"] = json::array({sm->last_cmd_time[0], sm->last_cmd_time[1]});
    j["smem_last_cmd_count"] = json::array({sm->last_cmd_count[0], sm->last_cmd_count[1]});

    json r;
    r["previous_q"] = rl->previous_q;
    r["reward"] = rl->reward;
    r["rho"] = rl->rho;
    r["gap_age"] = rl->gap_age;
    r["hrl_age"] = rl->hrl_age;
    json traces = json::array();
    for (const auto& trace : *rl->eligibility_traces)
    {
        traces.push_back(json::array({std::string(trace.first->name->sc->name), trace.second}));
    }
    r["eligibility_traces"] = traces;
    json previous = json::array();
    for (production* p : *rl->prev_op_rl_rules)
    {
        previous.push_back(std::string(p->name->sc->name));
    }
    r["prev_op_rl_rules"] = previous;
    j["rl"] = r;

    /* Results of retrievals that the architecture removes itself when the next command comes */
    j["smem_wmes"] = json::array();
    j["epmem_wmes"] = json::array();
    if (g->id->gds)
    {
        json gds = json::array();
        for (wme* w = g->id->gds->wmes_in_gds; w; w = w->gds_next)
        {
            gds.push_back(w->timetag);
        }
        j["gds"] = gds;
    }
    else
    {
        j["gds"] = json();
    }
    return j;
}

/* ------------------------------------------------------------------ */
/* Saving                                                              */
/* ------------------------------------------------------------------ */

class Saver
{
  public:
    Saver(agent* a, std::string& err, bool drop_chunker_state) : a(a), err(err), drop_chunker_state(drop_chunker_state) {}

    bool run(json& out)
    {
        if (!check_clean_point())
        {
            return false;
        }
        collect();
        if (!err.empty())
        {
            return false;
        }

        std::sort(insts.begin(), insts.end(), [](instantiation* x, instantiation* y) { return x->i_id < y->i_id; });
        inst_index.clear();
        for (size_t i = 0; i < insts.size(); i++)
        {
            inst_index[insts[i]] = static_cast<int>(i);
        }

        /* Instantiations whose match is gone but that have not been retracted yet */
        json retraction_list = json::array();
        for (ms_change* m = a->ms_retractions; m; m = m->next)
        {
            if (!m->inst || !inst_index.count(m->inst))
            {
                return fail("A pending retraction refers to an unknown instantiation.");
            }
            retracting.insert(m->inst);
            retraction_list.push_back(inst_index.at(m->inst));
        }
        out["retractions"] = retraction_list;

        /* The order of the matches that are waiting to fire. It decides which rule fires first in the next
         * phase, and the rete cannot be made to rebuild it by itself. */
        {
            auto pending_list = [&](ms_change* head)
            {
                json l = json::array();
                for (ms_change* m = head; m; m = m->next)
                {
                    std::vector<uint64_t> key;
                    get_match_timetags(m->p_node, m->tok, m->w, key);
                    l.push_back(json::array({std::string(m->p_node->b.p.prod->name->sc->name), key}));
                }
                return l;
            };
            out["pending_i"] = pending_list(a->ms_i_assertions);
            out["pending_o"] = pending_list(a->ms_o_assertions);
        }

        out["version"] = 2;
        out["chunking_dropped"] = drop_chunker_state && a->top_goal->id->lower_goal && a->explanationBasedChunker->ebc_settings[SETTING_EBC_LEARNING_ON];
        out["scalars"] = save_scalars(a);
        out["context_changed"] = level_of(a->highest_goal_whose_context_changed);

        json goal_array = json::array();
        for (Symbol* g = a->top_goal; g; g = g->id->lower_goal)
        {
            json jg = save_goal(a, g);
            for (preference* p : *g->id->smem_info->smem_wmes)
            {
                jg["smem_wmes"].push_back(pref_index.at(p));
            }
            for (preference* p : *g->id->epmem_info->epmem_wmes)
            {
                jg["epmem_wmes"].push_back(pref_index.at(p));
            }
            goal_array.push_back(jg);
        }
        out["goals"] = goal_array;

        json wme_array = json::array();
        for (wme* w : wmes)
        {
            const bool live = rete_set.count(w) > 0;
            json jw;
            jw["t"] = w->timetag;
            jw["id"] = symbol_to_json(w->id);
            jw["a"] = symbol_to_json(w->attr);
            jw["v"] = symbol_to_json(w->value);
            jw["acc"] = w->acceptable;
            jw["zombie"] = !live;
            jw["pref"] = (live && w->preference) ? pref_index.at(w->preference) : -1;
            wme_array.push_back(jw);
        }
        out["wmes"] = wme_array;
        json rete_order = json::array();
        for (wme* w = a->all_wmes_in_rete; w; w = w->rete_next)
        {
            rete_order.push_back(w->timetag);
        }
        out["rete_order"] = rete_order;
        out["identifiers"] = identifier_records;

        json pref_array = json::array();
        for (preference* p : prefs)
        {
            json jp;
            jp["type"] = static_cast<int>(p->type);
            jp["id"] = symbol_to_json(p->id);
            jp["a"] = symbol_to_json(p->attr);
            jp["v"] = symbol_to_json(p->value);
            jp["r"] = p->referent ? symbol_to_json(p->referent) : json();
            jp["o"] = p->o_supported;
            jp["num"] = p->numeric_value;
            jp["rl_contribution"] = p->rl_contribution;
            jp["rl_rho"] = p->rl_rho;
            jp["level"] = static_cast<int>(p->level);
            jp["inst"] = inst_index.at(p->inst);
            jp["next_clone"] = p->next_clone ? pref_index.at(p->next_clone) : -1;
            jp["prev_clone"] = p->prev_clone ? pref_index.at(p->prev_clone) : -1;
            pref_array.push_back(jp);
        }
        out["prefs"] = pref_array;

        json inst_array = json::array();
        for (instantiation* inst : insts)
        {
            json ji;
            if (!save_instantiation(inst, ji))
            {
                return false;
            }
            inst_array.push_back(ji);
        }
        out["insts"] = inst_array;

        /* Production statistics and flags */
        json prod_array = json::array();
        for (int t = 0; t < NUM_PRODUCTION_TYPES; t++)
        {
            for (production* p = a->all_productions_of_type[t]; p; p = p->next)
            {
                json jp;
                jp["name"] = std::string(p->name->sc->name);
                jp["firing_count"] = p->firing_count;
                jp["interrupt"] = static_cast<int>(p->interrupt);
                jp["trace_firings"] = p->trace_firings;
                jp["rl_update_count"] = p->rl_update_count;
                jp["rl_beta"] = p->rl_delta_bar_delta_beta;
                jp["rl_h"] = p->rl_delta_bar_delta_h;
                jp["rl_ecr"] = p->rl_ecr;
                jp["rl_efr"] = p->rl_efr;
                jp["rl_gql"] = p->rl_gql;
                prod_array.push_back(jp);
            }
        }
        out["productions"] = prod_array;
        return true;
    }

  private:
    agent* a;
    std::string& err;
    bool drop_chunker_state;

    std::vector<wme*> wmes;
    std::unordered_map<wme*, int> wme_index;
    std::unordered_set<wme*> rete_set;
    std::vector<preference*> prefs;
    std::unordered_map<preference*, int> pref_index;
    std::vector<instantiation*> insts;
    std::unordered_map<instantiation*, int> inst_index;
    std::unordered_set<instantiation*> retracting;
    std::vector<Symbol*> id_order;
    std::unordered_set<Symbol*> id_seen;
    std::unordered_set<Symbol*> goals;
    json identifier_records = json::array();

    bool fail(const std::string& message)
    {
        if (err.empty())
        {
            err = message;
        }
        return false;
    }

    bool check_clean_point()
    {
        if (!a->top_goal)
        {
            return fail("The agent has no top state.");
        }
        std::string pending;
        if (a->wmes_to_add) pending += " wmes_to_add";
        if (a->wmes_to_remove) pending += " wmes_to_remove";
        if (a->changed_slots) pending += " changed_slots";
        if (a->context_slots_with_changed_accept_prefs) pending += " acceptable-preference-changes";
        /* The list head is only reset when the next preference phase starts, finished instantiations stay on it */
        for (instantiation* i = a->newly_created_instantiations; i; i = i->next)
        {
            if (i->in_newly_created)
            {
                pending += " new-instantiations";
                break;
            }
        }
        if (a->postponed_assertions) pending += " postponed-assertions";
        if (a->nil_goal_retractions) pending += " nil-goal-retractions";
        if (!pending.empty())
        {
            return fail("The agent is stopped in the middle of a phase (pending:" + pending + "). Run it to a phase boundary first.");
        }
        if (wma_enabled(a))
        {
            return fail("Working memory activation is enabled, its state cannot be saved yet.");
        }
        if (a->RL->rl_params->apoptosis->get_value() != rl_param_container::apoptosis_none)
        {
            return fail("RL apoptosis (rule decay) is enabled, its state cannot be saved yet.");
        }
        if (a->top_goal->id->lower_goal && a->explanationBasedChunker->ebc_settings[SETTING_EBC_LEARNING_ON] && !drop_chunker_state)
        {
            return fail("Chunking is enabled and the agent has substates. The chunker's identity information is not saved yet. "
                        "Turn chunking off ('chunk never') to save, or use --without-chunker-state to save anyway and load with chunking off.");
        }
        for (Symbol* g = a->top_goal; g; g = g->id->lower_goal)
        {
            goals.insert(g);
        }
        for (wme* w = a->all_wmes_in_rete; w; w = w->rete_next)
        {
            rete_set.insert(w);
            if (w->id->id->LTI_ID && a->SMem->get_settings()->spreading->get_value() == on)
            {
                return fail("Semantic memory spreading activation is on and long-term identifiers are in working memory, the spreading state cannot be saved yet.");
            }
        }
        return true;
    }

    void add_identifier(Symbol* s)
    {
        if (s && s->symbol_type == IDENTIFIER_SYMBOL_TYPE && !id_seen.count(s))
        {
            id_seen.insert(s);
            id_order.push_back(s);
        }
    }

    void add_wme(wme* w)
    {
        if (wme_index.count(w))
        {
            return;
        }
        wme_index[w] = static_cast<int>(wmes.size());
        wmes.push_back(w);
        add_identifier(w->id);
        add_identifier(w->value);
        /* A wme that is gone has no meaningful support left */
        if (w->preference && rete_set.count(w))
        {
            add_pref(w->preference);
        }
    }

    void add_pref(preference* p)
    {
        if (pref_index.count(p))
        {
            return;
        }
        if (!p->inst)
        {
            fail("A preference without instantiation cannot be saved.");
            return;
        }
        pref_index[p] = static_cast<int>(prefs.size());
        prefs.push_back(p);
        add_identifier(p->id);
        add_identifier(p->value);
        add_identifier(p->referent);
        add_instantiation(p->inst);
        /* Preferences that were copied to another level for a justification */
        if (p->next_clone)
        {
            add_pref(p->next_clone);
        }
        if (p->prev_clone)
        {
            add_pref(p->prev_clone);
        }
    }

    void add_instantiation(instantiation* inst)
    {
        if (inst_index.count(inst))
        {
            return;
        }
        if (!goals.count(inst->match_goal) || static_cast<int>(inst->match_goal->id->level) != static_cast<int>(inst->match_goal_level))
        {
            fail("An instantiation of " + std::string(inst->prod_name ? inst->prod_name->sc->name : "?") + " belongs to a state that no longer exists.");
            return;
        }
        inst_index[inst] = static_cast<int>(insts.size());
        insts.push_back(inst);
    }

    static json timetag_list(wme* head)
    {
        json l = json::array();
        for (wme* w = head; w; w = w->next)
        {
            l.push_back(w->timetag);
        }
        return l;
    }

    json pref_list(cons* list)
    {
        json l = json::array();
        for (cons* c = list; c; c = c->rest)
        {
            preference* p = static_cast<preference*>(c->first);
            add_pref(p);
            l.push_back(pref_index.at(p));
        }
        return l;
    }

    void process_identifier(Symbol* id)
    {
        json rec;
        rec["id"] = symbol_to_json(id);
        for (wme* w = id->id->input_wmes; w; w = w->next)
        {
            add_wme(w);
        }
        for (wme* w = id->id->impasse_wmes; w; w = w->next)
        {
            add_wme(w);
        }
        rec["input"] = timetag_list(id->id->input_wmes);
        rec["impasse"] = timetag_list(id->id->impasse_wmes);

        json slots = json::array();
        for (slot* s = id->id->slots; s; s = s->next)
        {
            if (s->impasse_id)
            {
                fail("A slot has an attribute impasse.");
                return;
            }
            json js;
            js["a"] = symbol_to_json(s->attr);
            for (wme* w = s->wmes; w; w = w->next)
            {
                add_wme(w);
            }
            for (wme* w = s->acceptable_preference_wmes; w; w = w->next)
            {
                add_wme(w);
            }
            js["wmes"] = timetag_list(s->wmes);
            js["acc"] = timetag_list(s->acceptable_preference_wmes);
            json pl = json::array();
            for (preference* p = s->all_preferences; p; p = p->all_of_slot_next)
            {
                add_pref(p);
                pl.push_back(pref_index.at(p));
            }
            js["prefs"] = pl;
            js["changed"] = (s->isa_context_slot && s->changed != nullptr);
            js["osk"] = pref_list(s->OSK_prefs);
            if (s->instantiation_with_temp_OSK)
            {
                add_instantiation(s->instantiation_with_temp_OSK);
                js["temp_osk_inst"] = json(static_cast<uint64_t>(s->instantiation_with_temp_OSK->i_id));
            }
            else
            {
                js["temp_osk_inst"] = json();
            }
            slots.push_back(js);
        }
        rec["slots"] = slots;
        rec["level"] = static_cast<int>(id->id->level);
        identifier_records.push_back(rec);
    }

    void process_instantiation(instantiation* inst)
    {
        for (preference* p = inst->preferences_generated; p; p = p->inst_next)
        {
            add_pref(p);
        }
        if (inst->match_goal_level == TOP_GOAL_LEVEL)
        {
            return;
        }
        /* Substates: backtracing walks through the conditions, the wmes and the preferences they matched */
        for (condition* c = inst->top_of_instantiated_conditions; c; c = c->next)
        {
            if (c->type == POSITIVE_CONDITION)
            {
                if (!c->bt.wme_)
                {
                    fail("An instantiation of " + std::string(inst->prod_name->sc->name) + " has a condition without wme.");
                    return;
                }
                add_wme(c->bt.wme_);
                if (c->bt.trace)
                {
                    add_pref(c->bt.trace);
                }
            }
        }
        for (cons* c = inst->OSK_prefs; c; c = c->rest)
        {
            add_pref(static_cast<preference*>(c->first));
        }
        for (cons* c = inst->OSK_proposal_prefs; c; c = c->rest)
        {
            add_pref(static_cast<preference*>(c->first));
        }
    }

    /* Follows everything that is reachable from the goal stack and the productions until nothing new turns up */
    void collect()
    {
        for (Symbol* g = a->top_goal; g; g = g->id->lower_goal)
        {
            add_identifier(g);
            for (preference* p : *g->id->smem_info->smem_wmes)
            {
                add_pref(p);
            }
            for (preference* p : *g->id->epmem_info->epmem_wmes)
            {
                add_pref(p);
            }
        }
        for (int t = 0; t < NUM_PRODUCTION_TYPES; t++)
        {
            for (production* p = a->all_productions_of_type[t]; p; p = p->next)
            {
                for (instantiation* inst = p->instantiations; inst; inst = inst->next)
                {
                    add_instantiation(inst);
                }
            }
        }

        size_t done_ids = 0, done_prefs = 0, done_insts = 0;
        bool progress = true;
        while (progress && err.empty())
        {
            progress = false;
            while (done_ids < id_order.size() && err.empty())
            {
                process_identifier(id_order[done_ids++]);
                progress = true;
            }
            while (done_prefs < prefs.size() && err.empty())
            {
                done_prefs++;
                progress = true;
            }
            while (done_insts < insts.size() && err.empty())
            {
                process_instantiation(insts[done_insts++]);
                progress = true;
            }
        }
        for (Symbol* g = a->top_goal; g && err.empty(); g = g->id->lower_goal)
        {
            if (g->id->gds)
            {
                for (wme* w = g->id->gds->wmes_in_gds; w; w = w->gds_next)
                {
                    add_wme(w);
                }
            }
        }
        /* The wmes added last may have introduced new identifiers */
        while (done_ids < id_order.size() && err.empty())
        {
            process_identifier(id_order[done_ids++]);
        }
    }

    json conditions_to_json(condition* list)
    {
        json l = json::array();
        for (condition* c = list; c; c = c->next)
        {
            json jc;
            jc["k"] = static_cast<int>(c->type);
            if (c->type == CONJUNCTIVE_NEGATION_CONDITION)
            {
                jc["sub"] = conditions_to_json(c->data.ncc.top);
            }
            else
            {
                jc["acc"] = c->test_for_acceptable_preference;
                jc["id"] = test_to_json(c->data.tests.id_test);
                jc["a"] = test_to_json(c->data.tests.attr_test);
                jc["v"] = test_to_json(c->data.tests.value_test);
                if (c->type == POSITIVE_CONDITION)
                {
                    /* Pointers are only looked up, never followed: those of a top level instantiation may dangle */
                    auto w = wme_index.find(c->bt.wme_);
                    auto t = pref_index.find(c->bt.trace);
                    jc["w"] = (w != wme_index.end()) ? wmes[w->second]->timetag : 0;
                    jc["level"] = static_cast<int>(c->bt.level);
                    jc["trace"] = (c->bt.trace && t != pref_index.end()) ? t->second : -1;
                }
            }
            l.push_back(jc);
        }
        return l;
    }

    bool save_instantiation(instantiation* inst, json& ji)
    {
        ji["i_id"] = inst->i_id;
        ji["prod"] = inst->prod_name ? std::string(inst->prod_name->sc->name) : std::string();
        const bool has_rule = inst->prod && inst->prod->p_node;
        ji["has_prod"] = has_rule;
        const bool justification = has_rule && inst->prod->type == JUSTIFICATION_PRODUCTION_TYPE;
        if (justification)
        {
            json jj;
            jj["naming_depth"] = inst->prod->naming_depth;
            jj["explain"] = inst->prod->explain_its_chunks;
            ji["just"] = jj;
        }
        ji["live"] = inst->in_ms;
        ji["level"] = static_cast<int>(inst->match_goal_level);
        ji["flags"] = json::array({inst->tested_quiescence, inst->tested_local_negation, inst->tested_LTM, inst->creates_deep_copy});
        json pl = json::array();
        for (preference* p = inst->preferences_generated; p; p = p->inst_next)
        {
            pl.push_back(pref_index.at(p));
        }
        ji["prefs"] = pl;
        ji["retracting"] = retracting.count(inst) > 0;

        if (inst->match_goal_level != TOP_GOAL_LEVEL || justification)
        {
            ji["conds"] = conditions_to_json(inst->top_of_instantiated_conditions);
            json osk = json::array();
            for (cons* c = inst->OSK_prefs; c; c = c->rest)
            {
                osk.push_back(pref_index.at(static_cast<preference*>(c->first)));
            }
            ji["osk"] = osk;
            json proposal = json::array();
            for (cons* c = inst->OSK_proposal_prefs; c; c = c->rest)
            {
                proposal.push_back(pref_index.at(static_cast<preference*>(c->first)));
            }
            ji["osk_proposal"] = proposal;
            if (inst->OSK_proposal_slot)
            {
                ji["osk_slot"] = json::array({symbol_to_json(inst->OSK_proposal_slot->id), symbol_to_json(inst->OSK_proposal_slot->attr)});
            }
            else
            {
                ji["osk_slot"] = json();
            }
        }

        if (inst->in_ms)
        {
            /* The wme pointers of a top level retracting instantiation may dangle, they are only compared
             * with the pointers of wmes that are still in working memory and never dereferenced. */
            json key = json::array();
            for (condition* c = inst->top_of_instantiated_conditions; c; c = c->next)
            {
                if (c->type == POSITIVE_CONDITION)
                {
                    auto it = wme_index.find(c->bt.wme_);
                    if (it != wme_index.end() && rete_set.count(c->bt.wme_))
                    {
                        key.push_back(c->bt.wme_->timetag);
                    }
                    else if (retracting.count(inst))
                    {
                        key.push_back(0);
                    }
                    else
                    {
                        return fail("An instantiation of " + ji["prod"].get<std::string>() + " depends on a wme that is no longer in working memory.");
                    }
                }
            }
            ji["key"] = key;
        }
        return true;
    }
};

/* ------------------------------------------------------------------ */
/* Loading                                                             */
/* ------------------------------------------------------------------ */

class Loader
{
  public:
    Loader(agent* a, const json& wm, std::string& err) : a(a), wm(wm), err(err), symbols(a) {}

    bool run()
    {
        try
        {
            return restore();
        }
        catch (const std::exception& e)
        {
            return fail(std::string("Malformed working memory data: ") + e.what());
        }
    }

  private:
    agent* a;
    const json& wm;
    std::string& err;
    SymbolHolder symbols;

    std::unordered_map<uint64_t, wme*> by_timetag;
    std::vector<wme*> created_wmes;
    std::vector<wme*> zombie_wmes;
    std::vector<preference*> prefs;
    std::vector<instantiation*> insts;
    std::vector<slot*> restored_slots;

    bool fail(const std::string& message)
    {
        if (err.empty())
        {
            err = message;
        }
        return false;
    }

    wme* wme_for(uint64_t timetag)
    {
        auto it = by_timetag.find(timetag);
        if (it == by_timetag.end())
        {
            throw std::runtime_error("unknown timetag " + std::to_string(timetag));
        }
        return it->second;
    }

    bool restore()
    {
        if (wm.at("version").get<int>() != 2)
        {
            return fail("Unsupported working memory format.");
        }
        const json& scalars = wm.at("scalars");
        const uint64_t saved_timetag_counter = scalars.at("current_wme_timetag").get<uint64_t>();

        if (!recreate_goal_stack())
        {
            return false;
        }
        if (!create_wmes())
        {
            return false;
        }
        link_wmes();
        if (!create_instantiations_and_prefs())
        {
            return false;
        }
        if (!attach_preferences())
        {
            return false;
        }
        restore_osk();
        clear_pending_changes();

        /* Pushes the new wmes through the rete and settles identifier levels */
        do_buffered_wm_and_ownership_changes(a);

        if (!reconcile_matches())
        {
            return false;
        }
        reorder_pending_assertions();
        restore_conditions();
        restore_gds();
        finalize_instantiations();
        restore_scalars(scalars, saved_timetag_counter);
        restore_goal_state();
        restore_productions();
        return verify();
    }

    /* --- goal stack --- */

    /* A state is created by the kernel's own code. All its identifiers and wmes get numbers from the
     * counters, so setting the counters to the values they had when the state was created makes the
     * new state identical to the saved one. */
    bool recreate_goal_stack()
    {
        const json& goals = wm.at("goals");
        for (size_t i = 1; i < goals.size(); i++)
        {
            const json& g = goals[i];

            std::map<char, uint64_t> first_number;
            for (const json& id : g.at("arch_ids"))
            {
                const char letter = static_cast<char>(toupper(id.at(1).get<std::string>().at(0)));
                const uint64_t number = id.at(2).get<uint64_t>();
                auto it = first_number.find(letter);
                if (it == first_number.end() || number < it->second)
                {
                    first_number[letter] = number;
                }
            }
            for (const auto& entry : first_number)
            {
                *a->symbolManager->get_id_counter(entry.first - 'A') = entry.second;
            }
            a->current_wme_timetag = g.at("first_timetag").get<uint64_t>();

            Symbol* attribute = symbols.make(g.at("attribute"));
            int type = g.at("impasse_type").get<int>();
            bool onc = false;
            if (type == ONC_IMPASSE_TYPE)
            {
                type = NO_CHANGE_IMPASSE_TYPE;
                onc = true;
            }
            else if (type == SNC_IMPASSE_TYPE)
            {
                type = NO_CHANGE_IMPASSE_TYPE;
            }
            create_new_context(a, attribute, static_cast<byte>(type), onc);

            Symbol* created = a->bottom_goal;
            const json& id = g.at("id");
            if (static_cast<int>(created->id->level) != g.at("level").get<int>() || created->id->name_letter != id.at(1).get<std::string>().at(0) ||
                created->id->name_number != id.at(2).get<uint64_t>())
            {
                return fail("Could not recreate state " + id.at(1).get<std::string>() + std::to_string(id.at(2).get<uint64_t>()) + ", it became " +
                            std::string(1, created->id->name_letter) + std::to_string(created->id->name_number) + ".");
            }
        }
        return true;
    }

    /* --- wmes --- */

    bool create_wmes()
    {
        /* The architecture's own wmes exist already, including those of the states that were just created */
        for (wme* w = a->all_wmes_in_rete; w; w = w->rete_next)
        {
            by_timetag[w->timetag] = w;
        }
        for (cons* c = a->wmes_to_add; c; c = c->rest)
        {
            wme* w = static_cast<wme*>(c->first);
            by_timetag[w->timetag] = w;
        }

        std::vector<const json*> to_create;
        std::vector<const json*> zombies;
        std::unordered_set<uint64_t> saved_timetags;
        for (const json& jw : wm.at("wmes"))
        {
            const uint64_t t = jw.at("t").get<uint64_t>();
            saved_timetags.insert(t);
            if (jw.at("zombie").get<bool>())
            {
                zombies.push_back(&jw);
                continue;
            }
            auto it = by_timetag.find(t);
            if (it != by_timetag.end())
            {
                wme* w = it->second;
                if (!symbol_json_equal(symbol_to_json(w->id), jw.at("id")) || !symbol_json_equal(symbol_to_json(w->attr), jw.at("a")) ||
                    !symbol_json_equal(symbol_to_json(w->value), jw.at("v")) || w->acceptable != jw.at("acc").get<bool>())
                {
                    /* The architecture's wme may have changed value while running (e.g. epmem's ^present-id) */
                    if (w->attr != a->symbolManager->soarSymbols.epmem_sym_present_id)
                    {
                        return fail("The snapshot was taken by an incompatible kernel: wme " + std::to_string(t) + " differs from the architecture's wme.");
                    }
                }
            }
            else
            {
                to_create.push_back(&jw);
            }
        }
        /* The architecture replaces some of its wmes while running (e.g. epmem's ^present-id). Those that
         * were gone when the snapshot was taken have to go here as well. */
        std::vector<wme*> obsolete;
        for (const auto& entry : by_timetag)
        {
            if (!saved_timetags.count(entry.first))
            {
                obsolete.push_back(entry.second);
            }
        }
        for (wme* w : obsolete)
        {
            by_timetag.erase(w->timetag);
            remove_architecture_wme(w);
        }

        auto create = [&](const json& jw) -> wme*
        {
            const uint64_t t = jw["t"].get<uint64_t>();
            Symbol* id = symbols.make(jw["id"]);
            Symbol* attr = symbols.make(jw["a"]);
            Symbol* value = symbols.make(jw["v"]);
            if (!id || !attr || !value || id->symbol_type != IDENTIFIER_SYMBOL_TYPE)
            {
                fail("Invalid wme " + std::to_string(t) + " in snapshot.");
                return nullptr;
            }
            a->current_wme_timetag = t;
            wme* w = make_wme(a, id, attr, value, jw["acc"].get<bool>());
            by_timetag[t] = w;
            return w;
        };

        for (const json* jw : to_create)
        {
            wme* w = create(*jw);
            if (!w)
            {
                return false;
            }
            created_wmes.push_back(w);
        }
        /* Wmes that left working memory but are still referred to by instantiations of substates */
        for (const json* jw : zombies)
        {
            wme* w = create(*jw);
            if (!w)
            {
                return false;
            }
            zombie_wmes.push_back(w);
        }
        return true;
    }

    void remove_architecture_wme(wme* w)
    {
        Symbol* id = w->id->symbol_type == IDENTIFIER_SYMBOL_TYPE ? w->id : nullptr;
        auto unlink = [&](wme*& head)
        {
            for (wme* x = head; x; x = x->next)
            {
                if (x == w)
                {
                    remove_from_dll(head, w, next, prev);
                    return true;
                }
            }
            return false;
        };
        if (!unlink(id->id->input_wmes) && !unlink(id->id->impasse_wmes))
        {
            for (slot* s = id->id->slots; s; s = s->next)
            {
                if (unlink(s->wmes) || unlink(s->acceptable_preference_wmes))
                {
                    break;
                }
            }
        }
        remove_wme_from_wm(a, w);
    }

    /* Puts the new wmes into the containers the kernel keeps them in, preserving the saved list order */
    void link_wmes()
    {
        std::unordered_set<wme*> is_new(created_wmes.begin(), created_wmes.end());

        auto link = [&](const json& timetags, wme*& head)
        {
            for (auto it = timetags.rbegin(); it != timetags.rend(); ++it)
            {
                wme* w = wme_for(it->get<uint64_t>());
                if (is_new.count(w))
                {
                    insert_at_head_of_dll(head, w, next, prev);
                }
            }
        };

        for (const json& rec : wm.at("identifiers"))
        {
            Symbol* id = symbols.make(rec.at("id"));
            link(rec.at("input"), id->id->input_wmes);
            link(rec.at("impasse"), id->id->impasse_wmes);
            for (const json& js : rec.at("slots"))
            {
                slot* s = make_slot(a, id, symbols.make(js.at("a")));
                restored_slots.push_back(s);
                link(js.at("wmes"), s->wmes);
                link(js.at("acc"), s->acceptable_preference_wmes);
            }
        }

        /* Queue the new wmes for the rete and register their links. The rete processes the queue from its
         * head, so queueing in the order of the saved all_wmes_in_rete list (newest first) makes the rete
         * see the wmes oldest first, just like it did originally. That order decides the order of the
         * tokens in its memories and with it the order matches are found in. The queue also holds the
         * wmes of the states that were created, they are sorted in as well. */
        for (wme* w : created_wmes)
        {
            add_wme_to_wm(a, w);
        }
        std::unordered_map<wme*, size_t> position;
        {
            size_t index = 0;
            for (const json& t : wm.at("rete_order"))
            {
                auto it = by_timetag.find(t.get<uint64_t>());
                if (it != by_timetag.end())
                {
                    position[it->second] = index;
                }
                index++;
            }
        }
        std::vector<wme*> queued;
        for (cons* c = a->wmes_to_add; c;)
        {
            cons* next_c = c->rest;
            queued.push_back(static_cast<wme*>(c->first));
            free_cons(a, c);
            c = next_c;
        }
        a->wmes_to_add = nullptr;
        std::stable_sort(queued.begin(), queued.end(), [&](wme* x, wme* y) { return position[x] < position[y]; });
        for (wme* w : queued)
        {
            push(a, w, a->wmes_to_add);
        }
    }

    /* --- instantiations and preferences --- */

    bool create_instantiations_and_prefs()
    {
        const json& jinsts = wm.at("insts");
        const json& jprefs = wm.at("prefs");

        if (!create_justification_productions())
        {
            return false;
        }

        for (const json& ji : jinsts)
        {
            production* prod = nullptr;
            const std::string name = ji.at("prod").get<std::string>();
            if (ji.at("has_prod").get<bool>())
            {
                Symbol* sym = a->symbolManager->find_str_constant(name.c_str());
                prod = sym ? sym->sc->production : nullptr;
                if (!prod)
                {
                    return fail("The snapshot refers to the production '" + name + "' which was not loaded.");
                }
            }
            instantiation* inst = nullptr;
            Symbol* backup_name = a->symbolManager->make_str_constant(name.c_str());
            init_instantiation(a, inst, backup_name, prod, nullptr, nullptr);
            a->symbolManager->symbol_remove_ref(&backup_name);

            const int level = ji.at("level").get<int>();
            Symbol* goal = goal_at_level(a, level);
            if (!goal)
            {
                return fail("The snapshot has an instantiation at level " + std::to_string(level) + " but no such state.");
            }
            inst->i_id = ji.at("i_id").get<uint64_t>();
            inst->match_goal = goal;
            inst->match_goal_level = static_cast<goal_stack_level>(level);
            inst->in_ms = ji.at("live").get<bool>();
            const json& flags = ji.at("flags");
            inst->tested_quiescence = flags.at(0).get<bool>();
            inst->tested_local_negation = flags.at(1).get<bool>();
            inst->tested_LTM = flags.at(2).get<bool>();
            inst->creates_deep_copy = flags.at(3).get<bool>();
            insts.push_back(inst);
        }

        for (const json& jp : jprefs)
        {
            Symbol* id = symbols.make(jp.at("id"));
            Symbol* attr = symbols.make(jp.at("a"));
            Symbol* value = symbols.make(jp.at("v"));
            Symbol* referent = jp.at("r").is_null() ? nullptr : symbols.make(jp.at("r"));
            preference* p = make_preference(a, static_cast<PreferenceType>(jp.at("type").get<int>()), id, attr, value, referent);
            a->symbolManager->symbol_add_ref(p->id);
            a->symbolManager->symbol_add_ref(p->attr);
            a->symbolManager->symbol_add_ref(p->value);
            if (p->referent)
            {
                a->symbolManager->symbol_add_ref(p->referent);
            }
            p->o_supported = jp.at("o").get<bool>();
            p->numeric_value = jp.at("num").get<double>();
            p->rl_contribution = jp.at("rl_contribution").get<bool>();
            p->rl_rho = jp.at("rl_rho").get<double>();
            p->level = static_cast<goal_stack_level>(jp.at("level").get<int>());
            p->inst = insts.at(jp.at("inst").get<size_t>());
            prefs.push_back(p);
        }

        /* Clones of a result preference at the level of its justification */
        for (size_t i = 0; i < prefs.size(); i++)
        {
            const int nc = jprefs[i].at("next_clone").get<int>();
            const int pc = jprefs[i].at("prev_clone").get<int>();
            prefs[i]->next_clone = nc >= 0 ? prefs.at(static_cast<size_t>(nc)) : nullptr;
            prefs[i]->prev_clone = pc >= 0 ? prefs.at(static_cast<size_t>(pc)) : nullptr;
        }

        /* Rebuild each instantiation's preference list in its original order */
        for (size_t i = 0; i < insts.size(); i++)
        {
            const json& pl = jinsts[i].at("prefs");
            for (auto it = pl.rbegin(); it != pl.rend(); ++it)
            {
                preference* p = prefs.at(it->get<size_t>());
                insert_at_head_of_dll(insts[i]->preferences_generated, p, inst_next, inst_prev);
            }
        }
        return true;
    }

    /* A justification is a rule that was learned while the agent ran, so it is not in the rete network that was
     * loaded. Its conditions are those of its instantiation and its actions are its result preferences. */
    bool create_justification_productions()
    {
        const json& jinsts = wm.at("insts");
        const json& jprefs = wm.at("prefs");
        for (const json& ji : jinsts)
        {
            if (!ji.contains("just"))
            {
                continue;
            }
            const std::string name = ji.at("prod").get<std::string>();
            condition* lhs = conditions_from_json(ji.at("conds"), nullptr, false);

            action* rhs = nullptr;
            action* last = nullptr;
            for (const json& index : ji.at("prefs"))
            {
                const json& jp = jprefs.at(index.get<size_t>());
                action* act = make_action(a);
                act->type = MAKE_ACTION;
                act->preference_type = static_cast<PreferenceType>(jp.at("type").get<int>());
                act->id = allocate_rhs_value_for_symbol(a, symbols.make(jp.at("id")), LITERAL_VALUE, LITERAL_VALUE);
                act->attr = allocate_rhs_value_for_symbol(a, symbols.make(jp.at("a")), LITERAL_VALUE, LITERAL_VALUE);
                act->value = allocate_rhs_value_for_symbol(a, symbols.make(jp.at("v")), LITERAL_VALUE, LITERAL_VALUE);
                if (!jp.at("r").is_null())
                {
                    act->referent = allocate_rhs_value_for_symbol(a, symbols.make(jp.at("r")), LITERAL_VALUE, LITERAL_VALUE);
                }
                if (last)
                {
                    last->next = act;
                }
                else
                {
                    rhs = act;
                }
                last = act;
            }

            Symbol* name_symbol = a->symbolManager->make_str_constant(name.c_str());
            production* prod = make_production(a, JUSTIFICATION_PRODUCTION_TYPE, name_symbol, const_cast<char*>(name.c_str()), &lhs, &rhs, false, nullptr);
            prod->naming_depth = ji.at("just").at("naming_depth").get<uint64_t>();
            prod->explain_its_chunks = ji.at("just").at("explain").get<bool>();

            production* duplicate = nullptr;
            const byte added = add_production_to_rete(a, prod, lhs, nullptr, false, duplicate);
            deallocate_condition_list(a, lhs);
            if (added == DUPLICATE_PRODUCTION || added == REFRACTED_INST_MATCHED)
            {
                return fail("Could not add the justification " + name + " to the rete.");
            }
        }
        return true;
    }

    bool attach_preferences()
    {
        /* Slot by slot, last preference first: add_preference_to_tm inserts at the head of the slot's lists */
        for (const json& rec : wm.at("identifiers"))
        {
            Symbol* id = symbols.make(rec.at("id"));
            for (const json& js : rec.at("slots"))
            {
                slot* s = make_slot(a, id, symbols.make(js.at("a")));
                const json& pl = js.at("prefs");
                for (auto it = pl.rbegin(); it != pl.rend(); ++it)
                {
                    preference* p = prefs.at(it->get<size_t>());
                    if (!add_preference_to_tm(a, p))
                    {
                        return fail("Could not restore a preference of slot (" + std::string(1, id->id->name_letter) + std::to_string(id->id->name_number) + " ^" + std::string(s->attr->to_string()) + ").");
                    }
                }
            }
        }

        /* Which preference supports which wme */
        for (const json& jw : wm.at("wmes"))
        {
            const int idx = jw.at("pref").get<int>();
            if (idx < 0)
            {
                continue;
            }
            wme* w = wme_for(jw.at("t").get<uint64_t>());
            w->preference = prefs.at(static_cast<size_t>(idx));
            slot* s = find_slot(w->id, w->attr);
            if (s && s->isa_context_slot && !w->acceptable)
            {
                /* the selected operator holds a reference on its preference */
                preference_add_ref(w->preference);
            }
        }

        /* The ^item wmes of a state are supported by an architectural preference they hold a reference on */
        for (const json& rec : wm.at("identifiers"))
        {
            Symbol* id = symbols.make(rec.at("id"));
            if (!id->id->isa_goal)
            {
                continue;
            }
            for (const json& t : rec.at("impasse"))
            {
                wme* w = wme_for(t.get<uint64_t>());
                if (w->preference)
                {
                    preference_add_ref(w->preference);
                }
            }
        }
        return true;
    }

    /* Operator selection knowledge that the chunker adds to what it backtraces through */
    void restore_osk()
    {
        const json& jinsts = wm.at("insts");
        for (size_t i = 0; i < insts.size(); i++)
        {
            if (!jinsts[i].contains("osk"))
            {
                continue;
            }
            instantiation* inst = insts[i];
            const json& osk = jinsts[i].at("osk");
            for (auto it = osk.rbegin(); it != osk.rend(); ++it)
            {
                preference* p = prefs.at(it->get<size_t>());
                push(a, p, inst->OSK_prefs);
                preference_add_ref(p);
            }
            const json& proposal = jinsts[i].at("osk_proposal");
            for (auto it = proposal.rbegin(); it != proposal.rend(); ++it)
            {
                push(a, prefs.at(it->get<size_t>()), inst->OSK_proposal_prefs);
            }
            if (!jinsts[i].at("osk_slot").is_null())
            {
                const json& js = jinsts[i].at("osk_slot");
                inst->OSK_proposal_slot = find_slot(symbols.make(js.at(0)), symbols.make(js.at(1)));
            }
        }

        std::unordered_map<uint64_t, instantiation*> by_id;
        for (instantiation* inst : insts)
        {
            by_id[inst->i_id] = inst;
        }
        for (const json& rec : wm.at("identifiers"))
        {
            Symbol* id = symbols.make(rec.at("id"));
            for (const json& js : rec.at("slots"))
            {
                slot* s = find_slot(id, symbols.make(js.at("a")));
                const json& osk = js.at("osk");
                for (auto it = osk.rbegin(); it != osk.rend(); ++it)
                {
                    preference* p = prefs.at(it->get<size_t>());
                    push(a, p, s->OSK_prefs);
                    preference_add_ref(p);
                }
                if (!js.at("temp_osk_inst").is_null())
                {
                    s->instantiation_with_temp_OSK = by_id.at(js.at("temp_osk_inst").get<uint64_t>());
                }
            }
        }
    }

    /* Everything the preferences marked as changed was restored consistently, nothing has to be decided */
    void clear_pending_changes()
    {
        while (a->changed_slots)
        {
            dl_cons* dc = a->changed_slots;
            a->changed_slots = dc->next;
            static_cast<slot*>(dc->item)->changed = NIL;
            a->memoryManager->free_with_pool(MP_dl_cons, dc);
        }
        while (a->context_slots_with_changed_accept_prefs)
        {
            dl_cons* dc = a->context_slots_with_changed_accept_prefs;
            a->context_slots_with_changed_accept_prefs = dc->next;
            slot* s = static_cast<slot*>(dc->item);
            s->acceptable_preference_changed = NIL;
            a->memoryManager->free_with_pool(MP_dl_cons, dc);
        }
        for (slot* s : restored_slots)
        {
            if (s->isa_context_slot)
            {
                s->changed = NIL;
            }
        }
        a->highest_goal_whose_context_changed = NIL;

        /* A decision that was waiting to be made when the snapshot was taken */
        a->highest_goal_whose_context_changed = goal_at_level(a, wm.at("context_changed").get<int>());
        for (const json& rec : wm.at("identifiers"))
        {
            Symbol* id = symbols.make(rec.at("id"));
            for (const json& js : rec.at("slots"))
            {
                if (js.at("changed").get<bool>())
                {
                    slot* s = find_slot(id, symbols.make(js.at("a")));
                    if (s && s->isa_context_slot)
                    {
                        s->changed = reinterpret_cast<dl_cons*>(s);
                    }
                }
            }
        }
    }

    /* --- conditions --- */

    condition* conditions_from_json(const json& list, instantiation* inst, bool with_backtrace_info = true)
    {
        condition* top = nullptr;
        condition* prev = nullptr;
        for (const json& jc : list)
        {
            const ConditionType type = static_cast<ConditionType>(jc.at("k").get<int>());
            condition* c = make_condition(a);
            c->type = type;
            if (type == CONJUNCTIVE_NEGATION_CONDITION)
            {
                condition* sub_top = conditions_from_json(jc.at("sub"), inst, with_backtrace_info);
                condition* sub_bottom = sub_top;
                while (sub_bottom && sub_bottom->next)
                {
                    sub_bottom = sub_bottom->next;
                }
                c->data.ncc.top = sub_top;
                c->data.ncc.bottom = sub_bottom;
            }
            else
            {
                c->test_for_acceptable_preference = jc.at("acc").get<bool>();
                c->data.tests.id_test = test_from_json(a, symbols, jc.at("id"));
                c->data.tests.attr_test = test_from_json(a, symbols, jc.at("a"));
                c->data.tests.value_test = test_from_json(a, symbols, jc.at("v"));
                if (type == POSITIVE_CONDITION && with_backtrace_info)
                {
                    const uint64_t t = jc.at("w").get<uint64_t>();
                    c->bt.wme_ = t ? wme_for(t) : nullptr;
                    c->bt.level = static_cast<goal_stack_level>(jc.at("level").get<int>());
                    const int trace = jc.at("trace").get<int>();
                    c->bt.trace = trace >= 0 ? prefs.at(static_cast<size_t>(trace)) : nullptr;
                }
            }
            c->prev = prev;
            c->next = nullptr;
            if (prev)
            {
                prev->next = c;
            }
            else
            {
                top = c;
            }
            prev = c;
        }
        return top;
    }

    /* Instantiations of substates that are not matches anymore get their saved conditions. For those that
     * are, the rete provides the conditions and only the backtracing information has to be put back. */
    void restore_conditions()
    {
        const json& jinsts = wm.at("insts");
        for (size_t i = 0; i < insts.size(); i++)
        {
            instantiation* inst = insts[i];
            /* A top level instantiation never keeps references to the wmes it matched, so there is nothing to
             * put back (the conditions saved for a justification only serve to rebuild its rule) */
            if (!jinsts[i].contains("conds") || inst->match_goal_level == TOP_GOAL_LEVEL)
            {
                continue;
            }
            const json& conds = jinsts[i].at("conds");
            if (inst->top_of_instantiated_conditions)
            {
                /* live: copy bt info in order */
                auto jc = conds.begin();
                for (condition* c = inst->top_of_instantiated_conditions; c; c = c->next)
                {
                    if (c->type != POSITIVE_CONDITION)
                    {
                        if (jc != conds.end())
                        {
                            ++jc;
                        }
                        continue;
                    }
                    if (jc == conds.end())
                    {
                        break;
                    }
                    c->bt.level = static_cast<goal_stack_level>(jc->at("level").get<int>());
                    const int trace = jc->at("trace").get<int>();
                    c->bt.trace = trace >= 0 ? prefs.at(static_cast<size_t>(trace)) : nullptr;
                    ++jc;
                }
            }
            else
            {
                inst->top_of_instantiated_conditions = conditions_from_json(conds, inst);
                condition* bottom = inst->top_of_instantiated_conditions;
                while (bottom && bottom->next)
                {
                    bottom = bottom->next;
                }
                inst->bottom_of_instantiated_conditions = bottom;
            }
        }
    }

    void restore_gds()
    {
        const json& goals = wm.at("goals");
        for (const json& g : goals)
        {
            if (g.at("gds").is_null())
            {
                continue;
            }
            Symbol* goal = goal_at_level(a, g.at("level").get<int>());
            create_gds_for_goal(a, goal);
            const json& list = g.at("gds");
            for (auto it = list.rbegin(); it != list.rend(); ++it)
            {
                add_wme_to_gds(a, goal->id->gds, wme_for(it->get<uint64_t>()));
            }
        }
    }

    /* --- matches --- */

    bool reconcile_matches()
    {
        const json& jinsts = wm.at("insts");

        /* production name -> saved live instantiations (indices) */
        std::map<std::string, std::vector<size_t>> live_by_production;
        for (size_t i = 0; i < insts.size(); i++)
        {
            if (insts[i]->in_ms && !jinsts[i].at("retracting").get<bool>())
            {
                live_by_production[jinsts[i].at("prod").get<std::string>()].push_back(i);
            }
        }

        std::vector<bool> matched(insts.size(), false);
        for (const auto& entry : live_by_production)
        {
            Symbol* sym = a->symbolManager->find_str_constant(entry.first.c_str());
            production* prod = sym ? sym->sc->production : nullptr;
            if (!prod || !prod->p_node)
            {
                return fail("Production " + entry.first + " is not in the rete.");
            }

            ms_change* msc = prod->p_node->b.p.tentative_assertions;
            while (msc)
            {
                ms_change* next_msc = msc->next_of_node;

                std::vector<uint64_t> key;
                get_match_timetags(prod->p_node, msc->tok, msc->w, key);

                for (size_t i : entry.second)
                {
                    if (matched[i])
                    {
                        continue;
                    }
                    std::vector<uint64_t> saved_key = jinsts[i].at("key").get<std::vector<uint64_t>>();
                    if (saved_key == key)
                    {
                        matched[i] = true;
                        instantiation* inst = insts[i];
                        inst->rete_token = msc->tok;
                        inst->rete_wme = msc->w;
                        p_node_to_conditions_and_rhs(a, prod->p_node, msc->tok, msc->w, &(inst->top_of_instantiated_conditions), &(inst->bottom_of_instantiated_conditions), nullptr, prod->type == TEMPLATE_PRODUCTION_TYPE ? WM_Trace_w_Inequalities : WM_Trace);
                        for (condition* c = inst->top_of_instantiated_conditions; c; c = c->next)
                        {
                            if (c->type == POSITIVE_CONDITION)
                            {
                                c->bt.level = c->bt.wme_->id->id->level;
                                c->bt.trace = c->bt.wme_->preference;
                            }
                        }
                        discard_assertion(a, msc);
                        break;
                    }
                }
                msc = next_msc;
            }
        }

        for (size_t i = 0; i < insts.size(); i++)
        {
            if (insts[i]->in_ms && !jinsts[i].at("retracting").get<bool>() && !matched[i])
            {
                std::string detail = " saved key " + jinsts[i].at("key").dump() + ", current matches:";
                Symbol* sym = a->symbolManager->find_str_constant(jinsts[i].at("prod").get<std::string>().c_str());
                production* prod = sym ? sym->sc->production : nullptr;
                if (prod && prod->p_node)
                {
                    for (ms_change* m = prod->p_node->b.p.tentative_assertions; m; m = m->next_of_node)
                    {
                        std::vector<uint64_t> key;
                        get_match_timetags(prod->p_node, m->tok, m->w, key);
                        detail += " " + json(key).dump();
                    }
                }
                return fail("The saved instantiation of " + jinsts[i].at("prod").get<std::string>() + " does not match working memory:" + detail);
            }
        }
        if (!restore_retractions())
        {
            return false;
        }

        /* Per-production instantiation lists, newest at the head like in a running agent */
        for (size_t i = 0; i < insts.size(); i++)
        {
            instantiation* inst = insts[i];
            if (inst->in_ms && inst->prod)
            {
                insert_at_head_of_dll(inst->prod->instantiations, inst, next, prev);
            }
        }
        return true;
    }

    /* Puts the matches that are waiting to fire in the order they had in the saved agent */
    void reorder_pending_assertions()
    {
        auto reorder = [&](ms_change*& head, const json& saved)
        {
            std::map<std::pair<std::string, std::vector<uint64_t>>, size_t> position;
            for (size_t i = 0; i < saved.size(); i++)
            {
                position[{saved[i].at(0).get<std::string>(), saved[i].at(1).get<std::vector<uint64_t>>()}] = i;
            }
            std::vector<std::pair<size_t, ms_change*>> items;
            size_t unknown = saved.size();
            for (ms_change* m = head; m; m = m->next)
            {
                std::vector<uint64_t> key;
                get_match_timetags(m->p_node, m->tok, m->w, key);
                auto it = position.find({std::string(m->p_node->b.p.prod->name->sc->name), key});
                items.push_back({it != position.end() ? it->second : unknown++, m});
            }
            std::stable_sort(items.begin(), items.end(), [](const auto& x, const auto& y) { return x.first < y.first; });

            /* Rebuild the global list and the list of every goal */
            head = nullptr;
            for (Symbol* g = a->top_goal; g; g = g->id->lower_goal)
            {
                (&head == &a->ms_o_assertions ? g->id->ms_o_assertions : g->id->ms_i_assertions) = nullptr;
            }
            for (auto it = items.rbegin(); it != items.rend(); ++it)
            {
                ms_change* m = it->second;
                m->next = m->prev = nullptr;
                m->next_in_level = m->prev_in_level = nullptr;
                insert_at_head_of_dll(head, m, next, prev);
                if (&head == &a->ms_o_assertions)
                {
                    insert_at_head_of_dll(m->goal->id->ms_o_assertions, m, next_in_level, prev_in_level);
                }
                else
                {
                    insert_at_head_of_dll(m->goal->id->ms_i_assertions, m, next_in_level, prev_in_level);
                }
            }
        };
        reorder(a->ms_i_assertions, wm.at("pending_i"));
        reorder(a->ms_o_assertions, wm.at("pending_o"));
    }

    /* Instantiations that were waiting to be retracted when the snapshot was taken */
    bool restore_retractions()
    {
        const json& jinsts = wm.at("insts");
        const json& order = wm.at("retractions");
        for (auto it = order.rbegin(); it != order.rend(); ++it)
        {
            const size_t i = it->get<size_t>();
            instantiation* inst = insts.at(i);
            if (!inst->prod || !inst->prod->p_node)
            {
                return fail("A pending retraction refers to a production that is not in the rete.");
            }

            if (inst->match_goal_level == TOP_GOAL_LEVEL)
            {
                /* The shape of the conditions is needed when a new match is compared with a pending retraction */
                p_node_to_conditions_and_rhs(a, inst->prod->p_node, nullptr, nullptr, &(inst->top_of_instantiated_conditions), &(inst->bottom_of_instantiated_conditions), nullptr, WM_Trace);
                const json& key = jinsts[i].at("key");
                size_t k = 0;
                for (condition* c = inst->top_of_instantiated_conditions; c; c = c->next)
                {
                    if (c->type == POSITIVE_CONDITION)
                    {
                        const uint64_t t = (k < key.size()) ? key[k].get<uint64_t>() : 0;
                        c->bt.wme_ = t ? wme_for(t) : nullptr;
                        c->bt.level = TOP_GOAL_LEVEL;
                        c->bt.trace = nullptr;
                        k++;
                    }
                }
            }

            ms_change* msc = nullptr;
            a->memoryManager->allocate_with_pool(MP_ms_change, &msc);
            msc->inst = inst;
            msc->p_node = inst->prod->p_node;
            msc->tok = NIL;
            msc->w = NIL;
            msc->goal = inst->match_goal;
            msc->level = inst->match_goal_level;
            insert_at_head_of_dll(inst->prod->p_node->b.p.tentative_retractions, msc, next_of_node, prev_of_node);
            insert_at_head_of_dll(a->ms_retractions, msc, next, prev);
            insert_at_head_of_dll(inst->match_goal->id->ms_retractions, msc, next_in_level, prev_in_level);
        }
        return true;
    }

    void finalize_instantiations()
    {
        /* In creation order so the goal's preference list is built like it was originally */
        const json& jinsts = wm.at("insts");
        for (size_t i = 0; i < insts.size(); i++)
        {
            instantiation* inst = insts[i];
            const bool top_level_retracting = jinsts[i].at("retracting").get<bool>() && inst->match_goal_level == TOP_GOAL_LEVEL;
            if (!top_level_retracting)
            {
                finalize_instantiation(a, inst, false, nullptr, true);
                continue;
            }

            /* The wmes of a top level retracting instantiation may be gone, so finalize_instantiation (which reads them) cannot be used */
            if (inst->prod)
            {
                production_add_ref(inst->prod);
            }
            for (condition* c = inst->top_of_instantiated_conditions; c; c = c->next)
            {
                c->inst = inst;
            }
            for (preference* p = inst->preferences_generated; p; p = p->inst_next)
            {
                insert_at_head_of_dll(inst->match_goal->id->preferences_from_goal, p, all_of_goal_next, all_of_goal_prev);
                p->on_goal_list = true;
            }
        }
    }

    /* --- counters and bookkeeping --- */

    void restore_scalars(const json& s, uint64_t saved_timetag_counter)
    {
        for (const CounterRef& c : counters(a))
        {
            if (s.contains(c.name))
            {
                *c.ptr = s.at(c.name).get<uint64_t>();
            }
        }
        a->cumulative_wm_size = s.at("cumulative_wm_size").get<double>();
        a->current_phase = static_cast<top_level_phase>(s.at("current_phase").get<int>());
        a->FIRING_TYPE = s.at("firing_type").get<int>();
        a->input_period = s.at("input_period").get<int>();
        a->input_cycle_flag = s.at("input_cycle_flag").get<bool>();
        a->active_level = static_cast<goal_stack_level>(s.at("active_level").get<int64_t>());
        a->highest_active_level = static_cast<goal_stack_level>(s.at("highest_active_level").get<int64_t>());
        a->change_level = static_cast<goal_stack_level>(s.at("change_level").get<int64_t>());
        a->next_change_level = static_cast<goal_stack_level>(s.at("next_change_level").get<int64_t>());
        a->active_goal = goal_at_level(a, s.at("active_goal").get<int>());
        a->highest_active_goal = goal_at_level(a, s.at("highest_active_goal").get<int>());
        a->WM->wma_d_cycle_count = s.at("wma_d_cycle_count").get<uint64_t>();
        a->explanationBasedChunker->set_instantiation_count(s.at("inst_id_counter").get<uint64_t>());
        a->explanationBasedChunker->set_production_count(s.at("prod_id_counter").get<uint64_t>());
        a->current_wme_timetag = saved_timetag_counter;
        for (int i = 0; i < 4; i++)
        {
            *a->explanationBasedChunker->naming_counters(i) = s.at("naming_counters").at(i).get<uint64_t>();
        }
        a->stop_soar = false;
        a->system_halted = s.value("system_halted", false);
        if (a->system_halted)
        {
            a->reason_for_stopping = "Halted.";
        }

        const json& ids = s.at("id_counters");
        for (int i = 0; i < 26; i++)
        {
            *a->symbolManager->get_id_counter(i) = ids.at(i).get<uint64_t>();
        }
        SoarLoadRNGState(s.at("rng").get<std::vector<uint32_t>>());

        if (s.at("ol_reported").get<bool>())
        {
            io_mark_output_links_reported(a);
        }
        a->RL->rl_template_count = s.at("rl_template_count").get<int>();
        a->RL->rl_stats->update_error->set_value(s.at("rl_update_error").get<double>());
        a->RL->rl_stats->total_reward->set_value(s.at("rl_total_reward").get<double>());
        a->RL->rl_stats->global_reward->set_value(s.at("rl_global_reward").get<double>());
    }

    void restore_goal_state()
    {
        for (const json& g : wm.at("goals"))
        {
            Symbol* goal = goal_at_level(a, g.at("level").get<int>());
            goal->id->did_PE = g.at("did_PE").get<bool>();
            goal->id->saved_firing_type = g.at("saved_firing_type").get<int>();
            goal->id->allow_bottom_up_chunks = g.at("allow_bottom_up_chunks").get<bool>();

            epmem_data* e = goal->id->epmem_info;
            e->last_ol_time = g.at("epmem_last_ol_time").get<uint64_t>();
            e->last_ol_count = g.at("epmem_last_ol_count").get<uint64_t>();
            e->last_cmd_time = g.at("epmem_last_cmd_time").get<uint64_t>();
            e->last_cmd_count = g.at("epmem_last_cmd_count").get<uint64_t>();
            e->last_memory = g.at("epmem_last_memory").get<uint64_t>();
            const uint64_t time_wme = g.at("arch").at("epmem_time").get<uint64_t>();
            e->epmem_time_wme = time_wme ? wme_for(time_wme) : nullptr;

            smem_data* sm = goal->id->smem_info;
            sm->last_cmd_time[0] = g.at("smem_last_cmd_time").at(0).get<uint64_t>();
            sm->last_cmd_time[1] = g.at("smem_last_cmd_time").at(1).get<uint64_t>();
            sm->last_cmd_count[0] = g.at("smem_last_cmd_count").at(0).get<uint64_t>();
            sm->last_cmd_count[1] = g.at("smem_last_cmd_count").at(1).get<uint64_t>();

            for (const json& index : g.at("smem_wmes"))
            {
                sm->smem_wmes->push_back(prefs.at(index.get<size_t>()));
            }
            for (const json& index : g.at("epmem_wmes"))
            {
                e->epmem_wmes->push_back(prefs.at(index.get<size_t>()));
            }

            const json& r = g.at("rl");
            rl_data* rl = goal->id->rl_info;
            rl->previous_q = r.at("previous_q").get<double>();
            rl->reward = r.at("reward").get<double>();
            rl->rho = r.at("rho").get<double>();
            rl->gap_age = r.at("gap_age").get<unsigned int>();
            rl->hrl_age = r.at("hrl_age").get<unsigned int>();
            for (const json& trace : r.at("eligibility_traces"))
            {
                Symbol* name = a->symbolManager->find_str_constant(trace.at(0).get<std::string>().c_str());
                if (name && name->sc->production)
                {
                    (*rl->eligibility_traces)[name->sc->production] = trace.at(1).get<double>();
                }
            }
            for (const json& rule : r.at("prev_op_rl_rules"))
            {
                Symbol* name = a->symbolManager->find_str_constant(rule.get<std::string>().c_str());
                if (name && name->sc->production)
                {
                    rl_add_ref(goal, name->sc->production);
                }
            }
        }
    }

    void restore_productions()
    {
        for (const json& jp : wm.at("productions"))
        {
            Symbol* sym = a->symbolManager->find_str_constant(jp.at("name").get<std::string>().c_str());
            production* p = sym ? sym->sc->production : nullptr;
            if (!p)
            {
                continue;
            }
            p->firing_count = jp.at("firing_count").get<uint64_t>();
            p->interrupt = static_cast<byte>(jp.at("interrupt").get<int>());
            p->trace_firings = jp.at("trace_firings").get<bool>();
            p->rl_update_count = jp.at("rl_update_count").get<double>();
            p->rl_delta_bar_delta_beta = jp.at("rl_beta").get<double>();
            p->rl_delta_bar_delta_h = jp.at("rl_h").get<double>();
            p->rl_ecr = jp.at("rl_ecr").get<double>();
            p->rl_efr = jp.at("rl_efr").get<double>();
            p->rl_gql = jp.at("rl_gql").get<double>();
        }
    }

    bool verify()
    {
        for (const json& jw : wm.at("wmes"))
        {
            wme* w = wme_for(jw.at("t").get<uint64_t>());
            const int idx = jw.at("pref").get<int>();
            if ((idx >= 0) != (w->preference != nullptr))
            {
                return fail("Internal error while restoring the support of wme " + std::to_string(w->timetag) + ".");
            }
        }
        for (const json& rec : wm.at("identifiers"))
        {
            const json& id = rec.at("id");
            Symbol* sym = a->symbolManager->find_identifier(id.at(1).get<std::string>().at(0), id.at(2).get<uint64_t>());
            if (sym && static_cast<int>(sym->id->level) != rec.at("level").get<int>())
            {
                return fail("Identifier " + id.at(1).get<std::string>() + std::to_string(id.at(2).get<uint64_t>()) + " ended up at level " + std::to_string(static_cast<int>(sym->id->level)) +
                            " instead of " + std::to_string(rec.at("level").get<int>()) + ".");
            }
        }
        return true;
    }
};

}  // namespace

bool save_working_memory(agent* thisAgent, json& out, std::string& err, bool drop_chunker_state)
{
    Saver saver(thisAgent, err, drop_chunker_state);
    try
    {
        return saver.run(out);
    }
    catch (const std::exception& e)
    {
        if (err.empty())
        {
            err = std::string("Could not serialize working memory: ") + e.what();
        }
        return false;
    }
}

bool load_working_memory(agent* thisAgent, const json& in, std::string& err)
{
    Loader loader(thisAgent, in, err);
    return loader.run();
}

}  // namespace snapshot
}  // namespace soar
