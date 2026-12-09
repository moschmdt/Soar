# Asking an Agent a Question

`explain question` answers a natural-language question with evidence from the agent: working memory elements (WMEs), operator decisions with their candidates and preferences, rules and their firing counts, run statistics, earlier episodes and facts from semantic memory. `soar-mcp` offers the same through the Model Context Protocol (MCP). An LLM client can then ask the agent questions and answer from what the agent actually holds, not from what the LLM assumes.

## How the linking works

The question is linked to the datamap with a multilingual sentence-embedding model, [BAAI/bge-m3](https://huggingface.co/BAAI/bge-m3), run with ONNX Runtime. It needs no stopword list or word-form rules, so it works for every language the model knows (100+), against the English datamap. The question is never translated.

1. The whole **question** is one text, as it arrives: no word is dropped, and nothing is split.
2. Each datamap item becomes **documents**: its path (`operator fill jug`), each comment (`empty: jug is empty`) and each enumeration value named after its attribute (`name fill`). The question and the documents are embedded (CLS pooling, unit length).
3. The score of a datamap target is the cosine of the question with the best of the target's documents. The `--top-k` best targets (default 5) become the **mappings**. A mapping that comes from an enumeration value filters the path's last WME (`operator.name = fill`). Targets below `--threshold` (default 0.35) are dropped, so there can be fewer than `--top-k`, or none. The cosines are not probabilities and are not comparable across languages: German questions score lower against an English datamap, so a higher threshold costs them first.
4. The paths are followed in working memory, from the top state or from every state. The result contains every WME on the way, plus the `^name` and constant-valued WMEs of the objects reached, so that identifiers such as `B3` stay resolvable. Each WME carries the score `p` of the mapping that reached it.

Besides these **path** WMEs, the result holds six more kinds of evidence. `--wm-only` leaves them out.

- **provenance**: the acceptable preferences behind a path WME on a state, and the rules that made them.
- **operator**: for each operator whose name the question is linked to (a mapping to `operator.name = fill`):
  - from the operator explanation log (`explain track-operator`): the latest decision it won and the latest one it took part in, with candidates, matched conditions and recorded preferences, plus how often it won and in which cycles first and last;
  - its current preferences in every state;
  - the rules named after it, proposing it or preferring it, with their firing counts.
- **rule**: the rules whose names the question resembles most, with their firing counts. A rule name is a document (`water-jug*propose*fill` is `water jug propose fill`, without number-only parts), and the three best that reach the threshold are returned. A document shared by more than 10 rules, such as the generated rules of an RL agent, says nothing specific and is skipped.
- **epmem**: when what the question names changed. For each datamap path of the query, from the latest episode backwards, the three latest changes of what the path reaches: the WMEs that went and came, each with its episode, plus the constant-valued WMEs of the objects involved. It needs `epmem --set learning on` and looks back over at most 1000 episodes.
- **smem**: facts the question resembles. The datamap does not describe semantic memory, so each long-term identifier is a document of its own, made of its attributes and constant values. The three that score best against the question and reach the threshold are returned with all they hold.
- **context**: the current deliberation, included for every question:
  - the top state's WMEs and where they come from;
  - the goal (the top state's `^desired` structure);
  - the goal stack with its impasses, tied items and operators, and what those operators work on;
  - every state's operator preferences, and its latest recorded decision with the winner's rule;
  - the impasses of the top state;
  - the rules that propose operators, halt the agent, give RL rewards or evaluate a look-ahead (`^success`, `^failure`, `^numeric-value`);
  - decision counts and run statistics.

Every element has the format of the gold traces in the explainable-soar-agents test set: a `type`, the fields that identify it, and the values the agent holds. It also has `via` (`path`, `provenance`, `operator`, `rule`, `epmem`, `smem` or `context`) and `p`, which is `null` for context. An element appears once, under the first kind that found it.

All of this is deterministic. One question reads working memory once, so all paths see the same decision cycle.

Reading the memories changes nothing in the agent: no retrieval, no new episode, no change of activation. `explain question` uses neither the `^epmem` nor the `^smem` link.

An element of an episode is `{"type": "episode-wme", "episode": 148, "id": "id3", "attr": "contents", "value": "0", "path": [...]}`, as `epmem --print 148` shows it. Episode `n` holds the state after decision cycle `n`. Its identifiers are EpMem's own nodes, not working memory's: `id3` for `<id3>`. An acceptable, which EpMem prints as `^operator* <id5>`, is the attribute `operator` with the value `id5 +`. An element of semantic memory is `{"type": "smem-wme", "lti": "@1", "attr": "digit", "value": "0"}`, as `smem --history @1` shows it.

## The model

The model directory holds `model.onnx` with `model.onnx_data` and `tokenizer.json`, directly or in an `onnx` subdirectory (the `onnx` directory of the Hugging Face repository; 2.3 GB in fp32). Pass it with `--model <dir>` or the environment variable `SOAR_EMBEDDING_MODEL`. Soar must be built with ONNX Runtime (CMake option `ONNXRUNTIME`, see `CLAUDE.md`). Without it, or without the model, `explain question` reports an error and returns nothing.

- The model is loaded on the first question and kept for the life of the process: about 1.5 s and 1.2 GB of memory. The documents of a datamap and of the rule names are embedded once; the first question on an agent takes up to 9 s on 8 threads, later ones 0.1 to 0.3 s.
- The tokenizer is implemented in `embedding_linker.cpp` and gives the same token ids as the Hugging Face tokenizer on 6,389 test texts, including Unicode normalization (ligatures, full-width forms, decomposed umlauts). The text `<s>` in a question is ordinary text, not a control token.
- **Precomputed vectors.** A model directory that holds `embeddings.jsonl` instead of an ONNX model, one `{"text": ..., "vector": [...]}` per line, makes the kernel use those vectors (normalized on loading) for the question and every document, in any build, also one without ONNX Runtime. Everything after the vectors runs unchanged, so another embedding model can be compared on the same pipeline. A text without a vector is an error that names every such text as a JSON array (the question first, then the documents), so that a caller can compute them and ask again; nothing is scored with a vector it lacks. The superproject's `scripts/precompute_embeddings.py` fills such a directory. With bge-m3's vectors computed in Python, it gives the kernel's own links, scores and evidence on all 204 questions of the superproject's development items, with and without the threshold.
- The number of ONNX threads (`SOAR_EMBEDDING_THREADS`, default half of the cores, at most 8) changes only speed: on 60 targets of two questions, scores rounded to four decimals and their order were identical with 1 and 8 threads.

## The command

```text
explain question [--json] [--datamap <file>] [--threshold <x>] [--top-k <n>]
                 [--scope top|all] [--wm-only] [--model <dir>] <question ...>
```

| Option | Default | Meaning |
| --- | --- | --- |
| `--json`, `-j` | off | print the result as JSON |
| `--datamap <file>`, `-d` | | read this `.vsa.json` and keep it for later questions |
| `--threshold <x>`, `-t` | 0.35 | minimum score of a link, to datamap targets, rules and semantic memory |
| `--top-k <n>`, `-k` | 5 | number of best datamap targets |
| `--scope <top\|all>`, `-s` | top | follow the paths from the top state only, or from every state |
| `--wm-only`, `-w` | off | only the path WMEs, no other evidence |
| `--model <dir>`, `-m` | `$SOAR_EMBEDDING_MODEL` | the model directory |

The datamap is the agent's VisualSoar project file (`.vsa.json`, format version 6), stored in the agent by `load datamap <file>` or `source <file.vsa.json>` (`source` and `load file` store a file whose name ends in `.vsa.json` as the datamap instead of reading it as rules, also through ClientSML's `Agent::LoadProductions()`), by the SML command `set_datamap` (`Agent::SetDatamap()` in ClientSML) or by `--datamap`. `load datamap` or `source` can stand in the agent's own source, next to its rules: inside a sourced file a relative path is relative to that file, so a robot's kernel holds the datamap from its start without a client that sends it. A file that is not a datamap is refused and leaves the stored one as it was. The rest of the line is the question. Characters the command line treats specially (`; # " | { } \`) cannot be part of it; clients replace them with spaces. None of the test set's questions contains one.

```text
soar% explain question --datamap water-jug.vsa.json How much water is in the jugs?
Question: How much water is in the jugs?
Mappings:
  jug contents (attribute, 0.7934): jug.contents
  name water jug (value, 0.7548): name=water-jug
  jug empty (attribute, 0.7167): jug.empty
  jug volume (attribute, 0.687): jug.volume
  jug (attribute, 0.6702): jug
Rule names:
  water jug apply fill (0.7119): 1 rules
  water jug elaborate empty (0.7054): 1 rules
  water jug propose fill (0.6965): 1 rules
Working memory (9):
  (17: S1 ^name water-jug)  p=0.7934
  (18: S1 ^jug J1)  p=0.7934
  (19: S1 ^jug I4)  p=0.7934
  (1607: J1 ^contents 0)  p=0.7934
  (1614: I4 ^contents 3)  p=0.7934
  ...
```

With `--json`, the result is one object:

| Field | Content |
| --- | --- |
| `question` | the input |
| `mappings` | `datamap_term` (the document), `score`, `kind` (`attribute`, `value` or `comment`) and `targets`: the `[path, value]` pairs the document stands for |
| `query` | the paths followed, each with its `value` filter (or `null`) and `score` |
| `rule_mappings` | `rule_term` (the document), `score` and the `rules` whose names it stands for |
| `smem_mappings` | the `lti`, the `document` the question was compared with, and the `score` |
| `decision_log` | whether the operator explanation log exists (`explain track-operator`) |
| `results` | the evidence elements described above. A WME has `id`, `attr`, `value` (as `print` shows it; acceptable preferences end in a space and `+`) and `timetag`; a path WME also has the `path` that reached it |

## soar-mcp

`soar-mcp` is an MCP server for one agent over stdio (newline-delimited JSON-RPC 2.0). It is built with the CMake option `MCP` (off by default), and needs ONNX Runtime as `explain question` does:

```shell
cmake --preset Release-static -DMCP=ON -DONNXRUNTIME=ON && cmake --build --preset Release-static
build/Release/SoarMCP/soar-mcp --help
```

It either uses the agent of a running kernel or starts its own kernel with a snapshot:

```shell
soar-mcp --connect localhost:12121 [--agent <name>] [--datamap agent.vsa.json]   # e.g. a kernel run by soar_ros; without
                                                                                  # --datamap, the one the agent loaded
soar-mcp --snapshot <dir> [--datamap agent.vsa.json]                             # a saved snapshot (snapshot save); without
                                                                                  # --datamap, the one the snapshot saved
soar-mcp --render-datamap agent.vsa.json                                         # print the datamap as a client gets it, and exit
soar-mcp --datamap-entries agent.vsa.json                                        # its attribute lines as JSON, and exit
```

A snapshot keeps the datamap stored in the agent (`datamap.vsa.json`, see [snapshot.md](snapshot.md)), so `--snapshot` needs `--datamap` only for a snapshot saved without one, and refuses to start without either.

`--render-datamap` prints the datamap part of the instructions below and exits, without a kernel; it exits with 1 if the file holds no datamap. An evaluation can give an LLM the same text without the server, so that runs with and without `ask_agent` get the same prompt. `--datamap-entries` prints the attribute lines of the same rendering as a JSON array, one object per line in its order: `state` ("top", or a substate's name as its section heading gives it, such as `pour > Impasse__Operator_Tie`), `path` (the attributes from the state joined with `.`, each with the label the rendering gives an attribute that occurs more than once, such as `operator (fill).fill-jug`) and `type` (the line after the colon, without its comment). The superproject resolves cited datamap lines against it.

`--model <dir>` names the model directory; without it, the kernel uses its `SOAR_EMBEDDING_MODEL`. `--threshold`, `--top-k` and `--scope` are passed on to `explain question`.

In snapshot mode the kernel opens no listening port, so it does not take the port of another kernel on the same machine.

It offers one read-only tool, `ask_agent(question)`, which runs `explain question --json` in the kernel with the question word for word, in whatever language it comes. It never translates the question and asks the client for nothing (no sampling).

Its result is the JSON of `explain question --json`, twice: as `structuredContent` for a program, and as the text an LLM reads, compact on one line (until 2026-12-07 indented, which made it about 40% longer). On the superproject's 102 development items in two languages, the text has a median of 29,201 characters and at most 147,211. A shorter text in Soar's notation, one line per object, is an option for later (task E7 in the superproject's `docs/pre-implementation-tasks.md`).

When a client connects, the `instructions` of its `initialize` result carry the agent's datamap, read from the kernel with `get_datamap`, so that the client's LLM knows what the agent can represent before it asks (an MCP host may put them into the system prompt). After a paragraph on how to use `ask_agent` comes the whole datamap (`datamap_context()` in `SoarMCP/mcp_server.cpp`), without the project's file layout and vertex IDs:

- One section per state: the top state (the datamap's `rootId`), then each substate the project describes, in the order of its layout. A layout node of type `HIGH_LEVEL_OPERATOR`, `HIGH_LEVEL_IMPASSE_OPERATOR` or `HIGH_LEVEL_FILE_OPERATOR` names the root of its substate's datamap in `dmId`; no path from `rootId` leads there. A section is named by the path of such nodes that leads to it, such as `move-block > pick-up` or `Impasse__Operator_Tie > evaluate-operator`.
- Each line is an attribute with its type: `identifier`, `integer` (with its bounds, if the project gives them: `integer 0..9`, `integer from 0`), `float`, `string`, or `enumeration` with its values, separated by commas (a value may be a quoted symbol such as `|+|`), followed by the attribute's comment after `#`. The attributes of an identifier follow it, indented by two spaces, sorted by name.
- An identifier with attributes is listed once, where a breadth-first walk, state by state, finds it first. Every other line that leads to it ends in `like ^<path>`, with `in the top state` or `in the substate <name>` if that place is in another section. An edge to the root of a state says which state: `this state`, `the top state` or `the state of <name>`. Listing each identifier once keeps the text linear in the datamap's edges: the paths through shared identifiers and back to a superstate would multiply.
- An attribute that an identifier has more than once (most often `^operator`) is told apart in a path by the value of its `^name`, if it has a single one that differs from the others', else by its position: `like ^operator (fill)`.

For `water-jug-look-ahead` (the comment shortened):

```text
The agent's datamap, from its VisualSoar project: what its states can hold, not what they hold now; the values come only from the tools. One section per state: [...] Comments follow '#'.

Top state:
^desired: identifier
  ^jug: identifier, like ^jug
^failure: identifier, like ^desired
^jug: identifier
  ^contents: integer
  ^empty: integer
  ^volume: integer
^name: enumeration water-jug
^operator: identifier
  ^into: identifier, like ^jug
  ^jug: identifier, like ^jug
  ^name: enumeration pour
...
^quiescence: enumeration t  # Kernel-provided quiescence flag on substates (...)
^success: identifier, like ^desired
^superstate: enumeration nil
^superstate-set: identifier, this state
^tried-tied-operator: identifier
^type: enumeration state

Substate Impasse__Operator_Tie:
^attribute: enumeration operator
^impasse: enumeration tie
^item: identifier, like ^operator (pour) in the top state
^item: identifier, like ^operator (fill) in the top state
^item: identifier, like ^operator (empty) in the top state
^superstate: identifier, the top state
^superstate-set: identifier, the top state
```

For the seven test agents of the explainable-soar-agents repository this is 1 to 10 states, 23 to 283 attribute lines and 1,383 to 11,323 characters with the paragraph that explains the format, from project files of 7 to 72 kB (`scripts/agent_stats.py` there), so about a seventh of the file's tokens. The text shows the datamap as the project has it: where the project links two attributes to one vertex, because a rule gives one the value of the other (`^success <d>` for the `^desired <d>` in water-jug-look-ahead), the second says `like` the first.

`explain question` itself follows only the paths from the top state, to depth 4 (`Datamap::parse()`), so the LLM sees more of the datamap than the linker searches.

Without a stored datamap the instructions hold only the first paragraph.

The tool result holds `question`, `mappings`, `rule_mappings`, `smem_mappings`, `query`, `decision_log` and `results`. It comes as structured content, and as the same JSON in a text block for clients without structured content support.

The server needs no LLM of its own and never runs the agent. It sends nothing to the kernel except `explain question`. In `--connect` mode the question runs whenever the kernel processes the request; that can be between two phases of a running agent.

## Limitations

- `explain question` needs a build with ONNX Runtime and the model; without them it answers no question. A lexical linker that compared character trigrams of the question's content words, with stopword lists for English and German, was removed: it found no link in most German questions, and like other matching by spelling it fails whenever the question's words differ from the datamap's.
- Datamap comments are documents of their own, so describing an attribute in its comment widens what it is found by.
- The default threshold filters little. A question about something the agent does not have usually still gets paths, so an empty result is no reliable sign that the agent cannot answer. The scores are not probabilities: on the superproject's development items, the best target of a question scores 0.39 to 0.90 in English and 0.34 to 0.76 in German.
- The embedding model is a 2.3 GB file and about 1.2 GB of memory. A quantized model or a smaller one would need its own evaluation.
- Decisions are only known while operators are tracked (`explain track-operator --all`).
- The context makes the result large: on the explainable-soar-agents test agents about 150 elements, roughly 20,000 characters of JSON, per question. It is what lets questions without a matching word ("Why haven't you started yet?") be answered, so `--wm-only` is the way to compare without it.
- Episodes are found along the query's datamap paths, so a question that links no path finds none. A path through `^operator` often finds nothing, because the selected operator is frequently not in an episode: acceptables are stored, and in several test agents the selected one never is.
- Semantic memory is compared as a whole object at a time with the question. A fact reached only through another one (`^next @4`) is not followed.
- The `@n` of a long-term identifier that `smem --add` creates depends on the order of pointers in Soar's `ltm_set`, when one clause creates several. It stayed the same in 30 runs of `arithmetic-smem`, but is not guaranteed, so regenerated snapshots should be checked against gold traces that name one.
