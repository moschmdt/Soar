# Asking an Agent a Question

`explain question` answers a natural-language question with evidence from the agent: working memory elements (WMEs), operator decisions with their candidates and preferences, rules and their firing counts, and run statistics. `soar-mcp` offers the same through the Model Context Protocol (MCP). An LLM client can then ask the agent questions and answer from what the agent actually holds, not from what the LLM assumes.

## How the matching works

1. The question is split into words. Question and filler words ("what", "is", "the", "wie", "ist", …) are dropped; contractions such as "haven't" are expanded first. What remains are the **concepts**.
2. Each concept is compared with the **terms** of the agent's VisualSoar datamap: attribute names, their hyphenated parts (`fill-jug` gives `fill` and `jug`), enumeration values and the words of datamap comments. The **alignment score** is the cosine similarity of the character trigrams of the two words, after common inflection endings are removed ("jugs" matches `jug` with 1.0). For each concept, the best-scoring terms at or above the threshold become **mappings**.
3. Each mapping points to the datamap paths its term occurs at (`jug.contents`, `operator.fill-jug.contents`, …). An enumeration value filters the path's last WME (`operator.name = fill`).
4. The paths are followed in working memory, from the top state or from every state. The result contains every WME on the way, plus the `^name` and constant-valued WMEs of the objects reached, so that identifiers such as `B3` stay resolvable. Each WME carries the score `p` of the mapping that reached it.

Besides these **path** WMEs, the result holds four more kinds of evidence. `--wm-only` leaves them out.

- **provenance**: the acceptable preferences behind a path WME on a state, and the rules that made them.
- **operator**: for each operator whose name a question word matched ("filled" matches `fill`):
  - from the operator explanation log (`explain track-operator`): the latest decision it won and the latest one it took part in, with candidates, matched conditions and recorded preferences, plus how often it won and in which cycles first and last;
  - its current preferences in every state;
  - the rules named after it, proposing it or preferring it, with their firing counts.
- **rule**: rules whose name a question word matches ("goal" matches `water-jug*detect*goal*achieved`), with their firing counts. A word that occurs in more than 10 rule names says nothing about the question and is skipped.
- **context**: the current deliberation, included for every question:
  - the top state's WMEs and where they come from;
  - the goal (the top state's `^desired` structure);
  - the goal stack with its impasses, tied items and operators, and what those operators work on;
  - every state's operator preferences, and its latest recorded decision with the winner's rule;
  - the impasses of the top state;
  - the rules that propose operators, halt the agent, give RL rewards or evaluate a look-ahead (`^success`, `^failure`, `^numeric-value`);
  - decision counts and run statistics.

Every element has the format of the gold traces in the explainable-soar-agents test set: a `type`, the fields that identify it, and the values the agent holds. It also has `via` (`path`, `provenance`, `operator`, `rule` or `context`) and `p`, which is `null` for context. An element appears once, under the first kind that found it.

All of this is deterministic. One question reads working memory once, so all paths see the same decision cycle.

## The command

```text
explain question [--json] [--datamap <file>] [--language en|de] [--threshold <x>]
                 [--top-k <n>] [--scope top|all] [--wm-only] <question ...>
```

| Option | Default | Meaning |
| --- | --- | --- |
| `--json`, `-j` | off | print the result as JSON |
| `--datamap <file>`, `-d` | | read this `.vsa.json` and keep it for later questions |
| `--language <en\|de>`, `-l` | detected | the language of the question's stopwords and inflection endings |
| `--threshold <x>`, `-t` | 0.7 | minimum alignment score of a mapping |
| `--top-k <n>`, `-k` | 1 | number of best score levels kept per concept; terms with the same score share a level |
| `--scope <top\|all>`, `-s` | top | follow the paths from the top state only, or from every state |
| `--wm-only`, `-w` | off | only the path WMEs, no other evidence |

The datamap comes from the SML command `set_datamap` (`Agent::SetDatamap()` in ClientSML), which stores a project's `.vsa.json` in the kernel, or from `--datamap`. The rest of the line is the question. Characters the command line treats specially (`; # " | { } \`) cannot be part of it; clients replace them with spaces, which the matcher ignores anyway.

```text
soar% explain question --datamap water-jug.vsa.json How much water is in the jugs?
Concepts (en): water jugs
Mappings:
  jugs -> jug (attribute, 1): jug operator.empty-jug operator.fill-jug
  jugs -> jug (value, 1): name=water-jug operator.name=initialize-water-jug
  water -> water (value, 1): name=water-jug operator.name=initialize-water-jug
Working memory (20):
  (17: S1 ^name water-jug)  p=1
  (18: S1 ^jug J1)  p=1
  (19: S1 ^jug I4)  p=1
  (20: I4 ^volume 3)  p=1
  (22: J1 ^volume 5)  p=1
  (1607: J1 ^contents 0)  p=1
  ...
```

With `--json`, the result is one object:

| Field | Content |
| --- | --- |
| `question`, `language`, `concepts` | the input, the language used, and the concepts |
| `mappings` | `question_term`, `datamap_term`, `score`, `kind` (`attribute`, `value` or `comment`) and `targets`: the `[path, value]` pairs the term points to |
| `query` | the paths followed, each with its `value` filter (or `null`) and `score` |
| `rule_mappings` | `question_term`, `rule_term`, `score` and the `rules` whose names contain the term |
| `decision_log` | whether the operator explanation log exists (`explain track-operator`) |
| `results` | the evidence elements described above. A WME has `id`, `attr`, `value` (as `print` shows it; acceptable preferences end in a space and `+`) and `timetag`; a path WME also has the `path` that reached it |

## soar-mcp

`soar-mcp` is an MCP server for one agent over stdio (newline-delimited JSON-RPC 2.0). It is built with the CMake option `MCP` (off by default):

```shell
cmake --preset Release-static -DMCP=ON && cmake --build --preset Release-static
build/Release/SoarMCP/soar-mcp --help
```

It either uses the agent of a running kernel or starts its own kernel with a snapshot:

```shell
soar-mcp --connect localhost:12121 [--agent <name>] [--datamap agent.vsa.json]   # e.g. a kernel run by soar_ros
soar-mcp --snapshot <dir> --datamap agent.vsa.json                               # a saved snapshot (snapshot save)
```

In snapshot mode the kernel opens no listening port, so it does not take the port of another kernel on the same machine.

It offers one read-only tool, `ask_agent(question)`:

1. It detects the question's language. With `--bridge translate`, if that language differs from the datamap's (`--datamap-language`, default `en`) and the client supports **sampling**, it asks the client's LLM for a translation.
2. It runs `explain question --json` in the kernel.
3. It classifies the question and computes its risk. With `--questions <file>` it learns the categories from a labelled question set: a `;`-separated CSV with the columns `Question`, `Group` (the category, several separated by commas) and `Q_Importance` (1–5). A question gets the category of its 7 most similar questions. A category's criticality is its mean importance mapped to [0, 1]; `--criticality <file.json>` replaces it with expert ratings. Without either, every question counts as fully critical.

   The risk is the criticality times the matching uncertainty `1 - p`, in the worst case (the least certain mapping) and on average. A question without any mapping has the full criticality as its risk.
4. If the worst-case risk reaches `--risk-threshold` (default 0.5) and the client supports **elicitation**, it asks the user which of the matched paths was meant. Only the chosen path's WMEs and their provenance are kept; a declined or cancelled request keeps none of them. Operator, rule and context evidence does not depend on the choice and stays.

The tool result holds `question`, `language`, `translated`, `question_en`, `concepts`, `category`, `category_confidence`, `criticality`, `risk` (`worst`, `average`), `mappings`, `rule_mappings`, `query`, `decision_log`, `results` and `elicitation`. It comes as structured content, and as the same JSON in a text block for clients without structured content support.

The server needs no LLM of its own and never runs the agent. It sends nothing to the kernel except `explain question`. In `--connect` mode the question runs whenever the kernel processes the request; that can be between two phases of a running agent.

## Limitations

- The matching is lexical. A question whose words do not appear in the datamap ("What are you trying to achieve?" for `^desired`) finds nothing. Datamap comments are matched, so describing an attribute in its comment widens what it is found by.
- The stopword lists and inflection endings cover English and German. Other languages are matched without stopwords.
- Decisions are only known while operators are tracked (`explain track-operator --all`).
- The context makes the result large: on the explainable-soar-agents test agents about 150 elements, roughly 20,000 characters of JSON, per question. It is what lets questions without a matching word ("Why haven't you started yet?") be answered, so `--wm-only` is the way to compare without it.
- Episodic memory is not searched yet.
