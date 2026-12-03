# Operator Explanation

The **OperatorExplanationManager** records why specific operators were selected
(or rejected) each decision cycle. Data is held in an in-memory SQLite database
and can be queried at any point during or after a run.

## 1. Enable Saving Data for an Operator

Call `explain track-operator` with the operator name **before** running:

```shell
explain track-operator <name>
```

### Track all operators (exclusion-first workflow)

Use the command-line argument `--all` (short form `-a`) to track every
operator by default:

```shell
explain track-operator --all
explain track-operator -a
```

In this mode, `untrack-operator` works as an exclusion list:

```shell
explain untrack-operator <name>
```

That excludes `<name>` from tracking while all other operators remain tracked.
To re-include an excluded operator, call:

```shell
explain track-operator <name>
```

To disable all-mode and return to normal explicit tracking:

```shell
explain untrack-operator all
```

The database is initialised lazily on the first `track-operator` call, so no
setup is needed other than this command.

**Example**

```shell
explain track-operator move-north
explain track-operator stay-put
```

### View the tracking list

Call `explain track-operator` with no argument to see which operators are
currently tracked:

```shell
explain track-operator
```

### Stop tracking an operator

```shell
explain untrack-operator <name>
```

In normal mode this removes the operator from the watch list. In all-mode it
adds the operator to the exclusion list. Previously recorded decisions are not
deleted and remain queryable.

> **Timing matters.** Tracking takes effect for the _next_ decision cycle, so
> the command must be issued before `run`. Data is not captured retroactively.

---

## 2. Generate the Explanation (CLI)

### Text output

```shell
explain operator <name>
```

Prints the recorded decision cycles in which `<name>` was either the winner
or a losing candidate, by default only the most recent ones (see
[Which decisions are shown](#which-decisions-are-shown)). For each decision you see:

- The decision cycle number, goal level, and state ID
- Whether the operator won or an impasse occurred
- Every candidate that was proposed: its WME ID, proposing rule, and the LHS
  conditions that matched
- The reason each losing candidate was eliminated (reject, prohibit, dominated,
  not-best, …)
- Every selection preference in the operator slot at that time: all types
  except acceptable (those are the candidates), with the value of each
  numeric-indifferent preference. Each operator is named with its identifier,
  `pour (O4)`, as in the candidate lines, because several candidates can share
  a name. `(OSK)` marks the preferences chunking backtraces through; the kernel
  collects those only in substates. An elimination reason (`dominated:
  better(op-a > op-b)`) is stored when the decision is recorded and has the
  names only.

**Example session**

```shell
srand 1
explain track-operator --all
sp {propose*a (state <s> ^superstate nil) --> (<s> ^operator <o> + =) (<o> ^name op-a)}
sp {propose*b (state <s> ^superstate nil) --> (<s> ^operator <o> + =) (<o> ^name op-b)}
sp {propose*c (state <s> ^superstate nil) --> (<s> ^operator <o> +) (<o> ^name op-c)}
sp {prefer*a*over*b (state <s> ^operator <a> + ^operator <b> +) (<a> ^name op-a) (<b> ^name op-b)
    --> (<s> ^operator <a> > <b>)}
sp {numeric*c (state <s> ^operator <o> +) (<o> ^name op-c) --> (<s> ^operator <o> = 0.25)}
sp {numeric*a (state <s> ^operator <o> +) (<o> ^name op-a) --> (<s> ^operator <o> = 0.5)}
run 1 -d
explain operator op-a
```

**Sample output**

```shell
Operator 'op-a': 1 decision in cycle 1, selected in 1, last selected at cycle 1.
Showing all 1 (cycle 1).

=== Decision at cycle 1  [level 1, state S1] ===
  WINNER: op-a (O3)  [propose*a]

  [WINNER]  op-a (O3)  proposed by: propose*a
            LHS matched:
              (S1 ^superstate nil)

  [LOSER]   op-c (O1)  proposed by: propose*c
            eliminated: selection (indifferent or tie-breaking)
            LHS matched:
              (S1 ^superstate nil)

  [LOSER]   op-b (O2)  proposed by: propose*b
            eliminated: dominated: better(op-a > op-b) [prefer*a*over*b]
            LHS matched:
              (S1 ^superstate nil)

  Selection preferences:
    numeric-indifferent(op-c (O1), 0.250000)  [numeric*c]
    better(op-a (O3), op-b (O2))  [prefer*a*over*b]
    numeric-indifferent(op-a (O3), 0.500000)  [numeric*a]
    unary-indifferent(op-b (O2))  [propose*b]
    unary-indifferent(op-a (O3))  [propose*a]
```

If the operator was tracked but no decisions were recorded (e.g. the agent
never proposed it), the output is:

```shell
No decisions recorded for operator 'move-north'.
  Make sure 'explain track-operator move-north' was called before running.
```

If `track-operator` was never called at all (the database was never
initialised), the output is:

```shell
No explanation data recorded yet.  Use 'explain track-operator move-north' first.
```

---

### Which decisions are shown

A long run records thousands of decisions, so `explain operator` shows a
window of them and starts with a summary of the rest:

```shell
explain operator <name> [--json] [--last <n>] [--start <cycle>] [--stop <cycle>]
```

| Option | Meaning |
| --- | --- |
| `--last <n>` (`-n`) | the `n` most recent recorded decisions, whatever their size; `0` shows all |
| `--start <cycle>` (`-b`) | only decisions from this decision cycle on |
| `--stop <cycle>` (`-e`) | only decisions up to this decision cycle |

Without `--last`, the window holds at most 50 decisions and at most 40,000
characters of them, in the requested format (JSON is longer than text, so it
shows fewer). A decision with many candidates takes several thousand
characters. The most recent cycle is always shown, even if it alone is larger.
The summary says when the size cut the window short, and the paging commands
then have no `--last`, so the next page is limited the same way. With
`--start` or `--stop` and no `--last`, the limit applies too.

`--last` applies within `--start`/`--stop`, so `--stop <c>` pages back: it
shows the last 50 decisions up to cycle `c`. A window never splits a cycle, so
it can hold a few more than `n` decisions when one cycle has several (one per
goal level). The options are only valid with `explain operator`.

The summary comes first, before the decisions, and names the exact command for
each part that is not shown:

```text
Operator 'op-a': 70 decisions in cycles 2-71, selected in 38, last selected at cycle 69.
Showing the last 3 (cycles 69-71).
Earlier: 67 decisions in cycles 2-68, selected in 37, last selected at cycle 68. In the 500 cycles before cycle 69: 67 decisions, selected in 37. Next: explain operator op-a --stop 68 --last 3 (--last 0 shows all)
```

With `--start` and `--stop`, it also names the decisions before and after the
range:

```text
Operator 'op-a': 70 decisions in cycles 2-71, selected in 38, last selected at cycle 69.
In cycles 10-12: showing the last 1 (cycle 12).
Earlier: 2 decisions in cycles 10-11, selected in 1, last selected at cycle 10. In the 500 cycles before cycle 12: 10 decisions, selected in 7. Next: explain operator op-a --start 10 --stop 11 --last 1 (--last 0 shows all)
Before cycle 10: 8 decisions in cycles 2-9, selected in 6, last selected at cycle 9. Show them: explain operator op-a --stop 9 --last 1
After cycle 12: 59 decisions in cycles 13-71, selected in 31, last selected at cycle 69. Show them: explain operator op-a --start 13 --last 1
```

"Selected" counts the decisions the operator won. The 500 cycles before the
window count all recorded decisions of the operator, also those before
`--start`, so that a reader can tell whether to page back at all.

---

### JSON output

Append `--json` (short form: `-j`) to get machine-readable output:

```shell
explain operator <name> --json
explain operator <name> -j
```

The JSON object always has a `decisions` array. When data is present each
element describes one decision cycle. Beside it, `operator` names the
operator and the summary has the same parts as in the text form:

| Field | Content |
| --- | --- |
| `recorded` | all recorded decisions: `decisions`, `selected`, `first_cycle`, `last_cycle`, `last_selected_cycle` |
| `window` | `last`, `max_chars` (null with a given `--last`), `cut_by_size`, `start`, `stop` (null without a bound), `shown`, and the `first_cycle` and `last_cycle` shown |
| `earlier` | the decisions in the range before the shown ones, as in `recorded`, plus `prior_cycles` (500), `prior_decisions`, `prior_selected` and `next`, the command for the next page; only when there are any |
| `before_start`, `later` | the decisions before `--start` and after `--stop`, as in `recorded`, plus `next`; only when there are any |

The decisions of the session above:

```json
{
  "decisions": [
    {
      "candidates": [
        {
          "conditions": [
            {
              "attr": "superstate",
              "id": "S1",
              "negated": false,
              "value": "nil"
            }
          ],
          "is_winner": true,
          "name": "op-a",
          "op_id": "O3",
          "proposal_rule": "propose*a"
        },
        {
          "conditions": [
            {
              "attr": "superstate",
              "id": "S1",
              "negated": false,
              "value": "nil"
            }
          ],
          "elimination": "selection (indifferent or tie-breaking)",
          "is_winner": false,
          "name": "op-c",
          "op_id": "O1",
          "proposal_rule": "propose*c"
        },
        {
          "conditions": [
            {
              "attr": "superstate",
              "id": "S1",
              "negated": false,
              "value": "nil"
            }
          ],
          "elimination": "dominated: better(op-a > op-b) [prefer*a*over*b]",
          "is_winner": false,
          "name": "op-b",
          "op_id": "O2",
          "proposal_rule": "propose*b"
        }
      ],
      "cycle": 1,
      "level": 1,
      "preferences": [
        {
          "numeric_value": 0.25,
          "osk": false,
          "rule": "numeric*c",
          "type": "numeric-indifferent",
          "value_id": "O1",
          "value_name": "op-c"
        },
        {
          "osk": false,
          "referent_id": "O2",
          "referent_name": "op-b",
          "rule": "prefer*a*over*b",
          "type": "better",
          "value_id": "O3",
          "value_name": "op-a"
        },
        {
          "numeric_value": 0.5,
          "osk": false,
          "rule": "numeric*a",
          "type": "numeric-indifferent",
          "value_id": "O3",
          "value_name": "op-a"
        },
        {
          "osk": false,
          "rule": "propose*b",
          "type": "unary-indifferent",
          "value_id": "O2",
          "value_name": "op-b"
        },
        {
          "osk": false,
          "rule": "propose*a",
          "type": "unary-indifferent",
          "value_id": "O3",
          "value_name": "op-a"
        }
      ],
      "state_id": "S1",
      "winner": {
        "name": "op-a",
        "op_id": "O3",
        "rule": "propose*a"
      }
    }
  ]
}
```

A preference has `referent_id`/`referent_name` only for binary types (better,
worse, binary indifferent) and `numeric_value` only for numeric-indifferent
preferences. `osk` is true for the preferences chunking backtraces through.

The same data is in the `decision_preferences` table of the explanation
database (columns `pref_type`, `value_id`, `value_name`, `referent_id`,
`referent_name`, `producing_rule`, `numeric_value`, `osk`), which a snapshot
saves as `operator_explanation.db`. Snapshots written before `numeric_value`
and `osk` existed are upgraded on load; their rows are all OSK preferences,
because only those were recorded then.

When no decisions exist but tracking was active, `decisions` is an empty array:

```json
{ "operator": "move-north", "decisions": [] }
```

When the database was never initialised (no operator was ever tracked), the
response includes an `error` field:

```json
{ "decisions": [], "error": "No explanation data recorded yet." }
```

---

## Notes

- All data is **in-memory only** and is lost when the agent is destroyed or
  `init-soar` is called. There is no persistence across sessions.
- Tracking survives `init-soar` — the watch list is not cleared on
  re-initialisation.
- Multiple operators can be tracked simultaneously.
- Decisions are recorded for a cycle if **any** tracked operator appears as
  either the winner or a losing candidate in that cycle.
