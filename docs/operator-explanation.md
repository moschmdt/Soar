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

Prints a human-readable summary of every recorded decision cycle in which
`<name>` was either the winner or a losing candidate. For each decision you see:

- The decision cycle number, goal level, and state ID
- Whether the operator won or an impasse occurred
- Every candidate that was proposed: its WME ID, proposing rule, and the LHS
  conditions that matched
- The reason each losing candidate was eliminated (reject, prohibit, dominated,
  not-best, …)
- Every selection preference in the operator slot at that time: all types
  except acceptable (those are the candidates), with the value of each
  numeric-indifferent preference. `(OSK)` marks the preferences chunking
  backtraces through; the kernel collects those only in substates.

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
    numeric-indifferent(op-c, 0.250000)  [numeric*c]
    better(op-a, op-b)  [prefer*a*over*b]
    numeric-indifferent(op-a, 0.500000)  [numeric*a]
    unary-indifferent(op-b)  [propose*b]
    unary-indifferent(op-a)  [propose*a]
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

### JSON output

Append `--json` (short form: `-j`) to get machine-readable output:

```shell
explain operator <name> --json
explain operator <name> -j
```

The JSON object always has a `decisions` array. When data is present each
element describes one decision cycle. For the session above:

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
