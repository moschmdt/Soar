# Asking an Agent a Question

`explain question` answers a natural-language question with evidence from the agent: working memory elements (WMEs), operator decisions with their candidates and preferences, rules and their firing counts, run statistics, earlier episodes and facts from semantic memory. `soar-mcp` offers the same through the Model Context Protocol (MCP). An LLM client can then ask the agent questions and answer from what the agent actually holds, not from what the LLM assumes.

## How the matching works

1. The question is split into words. Question and filler words ("what", "is", "the", "wie", "ist", …) are dropped; contractions such as "haven't" are expanded first. What remains are the **concepts**.
2. Each concept is compared with the **terms** of the agent's VisualSoar datamap: attribute names, their hyphenated parts (`fill-jug` gives `fill` and `jug`), enumeration values and the words of datamap comments. The **alignment score** is the cosine similarity of the character trigrams of the two words, after common inflection endings are removed ("jugs" matches `jug` with 1.0). For each concept, the best-scoring terms at or above the threshold become **mappings**.
3. Each mapping points to the datamap paths its term occurs at (`jug.contents`, `operator.fill-jug.contents`, …). An enumeration value filters the path's last WME (`operator.name = fill`).
4. The paths are followed in working memory, from the top state or from every state. The result contains every WME on the way, plus the `^name` and constant-valued WMEs of the objects reached, so that identifiers such as `B3` stay resolvable. Each WME carries the score `p` of the mapping that reached it.

Besides these **path** WMEs, the result holds six more kinds of evidence. `--wm-only` leaves them out.

- **provenance**: the acceptable preferences behind a path WME on a state, and the rules that made them.
- **operator**: for each operator whose name a question word matched ("filled" matches `fill`):
  - from the operator explanation log (`explain track-operator`): the latest decision it won and the latest one it took part in, with candidates, matched conditions and recorded preferences, plus how often it won and in which cycles first and last;
  - its current preferences in every state;
  - the rules named after it, proposing it or preferring it, with their firing counts.
- **rule**: rules whose name a question word matches ("goal" matches `water-jug*detect*goal*achieved`), with their firing counts. A word that occurs in more than 10 rule names says nothing about the question and is skipped.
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

## Linking with embeddings (any language)

`--linker embedding` replaces steps 1 and 2 with a multilingual sentence-embedding model, [BAAI/bge-m3](https://huggingface.co/BAAI/bge-m3), run with ONNX Runtime. It needs no stopword list or word-form rules, so it works for every language the model knows (100+), against the English datamap.

1. The question is split into words, and every run of 1 to 3 consecutive words (`--span`) is a **span**. No word is dropped.
2. Each datamap item becomes **documents**: its path (`operator fill jug`), each comment (`empty: jug is empty`) and each enumeration value named after its attribute (`name fill`). Spans and documents are embedded (CLS pooling, unit length).
3. The score of a datamap target is the largest cosine of any span with any of its documents. The `--top-k` best targets (default 5) become the mappings; a mapping that comes from an enumeration value filters the path's last WME as before. Targets below `--threshold` (default 0.5) are dropped, so there can be fewer than `--top-k`, or none. The cosines are not probabilities and are not comparable across languages: German questions score lower against an English datamap, so a higher threshold costs them first.
4. Rules are linked the same way. Their names are documents (`water-jug*propose*fill` is `water jug propose fill`, without number-only parts), and the `rule_top_k` best (3) that reach the threshold are returned with their firing counts. A document shared by more than 10 rules, such as the generated rules of an RL agent, is skipped.
5. The paths are followed in working memory and the other evidence is collected as before.

The model directory holds `model.onnx` with `model.onnx_data` and `tokenizer.json`, directly or in an `onnx` subdirectory (the `onnx` directory of the Hugging Face repository; 2.3 GB in fp32). Pass it with `--model <dir>` or the environment variable `SOAR_EMBEDDING_MODEL`. Soar must be built with ONNX Runtime (Conan option `with_onnxruntime`, see `CLAUDE.md`).

- The model is loaded on the first question and kept for the life of the process: about 1.5 s and 1.2 GB of memory. The documents of a datamap and of the rule names are embedded once; the first question on an agent takes up to 9 s on 8 threads, later ones 0.1 to 0.3 s (lexical: 0.05 s).
- The tokenizer is implemented in `embedding_linker.cpp` and gives the same token ids as the Hugging Face tokenizer on 6,389 test texts, including Unicode normalization (ligatures, full-width forms, decomposed umlauts). The text `<s>` in a question is ordinary text, not a control token.
- The number of ONNX threads (`SOAR_EMBEDDING_THREADS`, default half of the cores, at most 8) changes only speed: on 60 targets of two questions, scores rounded to four decimals and their order were identical with 1 and 8 threads.

## The command

```text
explain question [--json] [--datamap <file>] [--language en|de] [--threshold <x>]
                 [--top-k <n>] [--scope top|all] [--wm-only]
                 [--linker lexical|embedding] [--model <dir>] [--span <n>]
                 [--links <file>] [--documents] <question ...>
```

| Option | Default | Meaning |
| --- | --- | --- |
| `--json`, `-j` | off | print the result as JSON |
| `--datamap <file>`, `-d` | | read this `.vsa.json` and keep it for later questions |
| `--language <en\|de>`, `-l` | detected | the language of the question's stopwords and inflection endings |
| `--threshold <x>`, `-t` | 0.7 lexical, 0.5 embedding | minimum score of a link. The two linkers' scores are on different scales. With the embedding linker it also applies to rules and semantic memory |
| `--top-k <n>`, `-k` | 1 / 5 | lexical: number of best score levels kept per concept; terms with the same score share a level. Embedding: number of best targets |
| `--scope <top\|all>`, `-s` | top | follow the paths from the top state only, or from every state |
| `--wm-only`, `-w` | off | only the path WMEs, no other evidence |
| `--linker <lexical\|embedding>`, `-r` | lexical | how the question is linked to the datamap (see above) |
| `--model <dir>`, `-m` | `$SOAR_EMBEDDING_MODEL` | embedding: the model directory |
| `--span <n>`, `-n` | 3 | embedding: longest span of words |
| `--links <file>`, `-i` | | use the links in this JSON file instead of linking (the linker `external`, see below) |
| `--documents`, `-o` | off | add `documents` to the JSON result: the question's spans and every text the embedding linker compares them with |

`--links` and `--documents` are for evaluating other linkers outside the kernel: a client reads the documents, scores them with any model and hands back its choice, and everything after the linking runs as for the built-in linkers. The links file is `{"targets": [{"path": [...], "value": null, "score": 0.8}], "rules": [{"document": "propose fill", "score": 0.6}], "smem": [{"lti": "@3", "score": 0.5}]}`; `question_term` and `datamap_term` are optional. The links are used as given, without threshold or top-k, in their order. A rule document or long-term identifier that does not exist links nothing. `documents` has `spans`, `datamap` (`text`, `kind`, `targets` as `[path, value]`), `rules` (`text`, `rules`; documents shared by more than 10 rules are left out, as in the linker) and `smem` (`lti`, `text`). The superproject's `test/linker_experiments.py` uses both.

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
| `smem_mappings` | `question_term`, `score` and the `lti` found by it, with the document it was compared with |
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

The tool result holds `question`, `language`, `translated`, `question_en`, `concepts`, `mappings`, `rule_mappings`, `smem_mappings`, `query`, `decision_log` and `results`. It comes as structured content, and as the same JSON in a text block for clients without structured content support.

The server needs no LLM of its own and never runs the agent. It sends nothing to the kernel except `explain question`. In `--connect` mode the question runs whenever the kernel processes the request; that can be between two phases of a running agent.

## Limitations

- The lexical matching compares words. A question whose words do not appear in the datamap ("What are you trying to achieve?" for `^desired`) finds nothing. Datamap comments are matched, so describing an attribute in its comment widens what it is found by.
- The lexical linker's stopword lists and inflection endings cover English and German. Other languages are matched without stopwords. The embedding linker has no such lists.
- The embedding linker's default threshold filters little. A question about something the agent does not have usually still gets paths, so an empty result is no reliable sign that the agent cannot answer. The scores (0.5 to 0.7 for weak matches, above 0.9 for clear ones) are not probabilities.
- The embedding model is a 2.3 GB file and about 1.2 GB of memory. A quantized model or a smaller one would need its own evaluation.
- Decisions are only known while operators are tracked (`explain track-operator --all`).
- The context makes the result large: on the explainable-soar-agents test agents about 150 elements, roughly 20,000 characters of JSON, per question. It is what lets questions without a matching word ("Why haven't you started yet?") be answered, so `--wm-only` is the way to compare without it.
- Episodes are found along the query's datamap paths, so a question whose words reach no path finds none. A path through `^operator` often finds nothing, because the selected operator is frequently not in an episode: acceptables are stored, and in several test agents the selected one never is.
- Semantic memory is compared as a whole object at a time, and only with the words of the question. A fact reached only through another one (`^next @4`) is not followed. With the embedding linker the three best that reach the threshold are returned.
- The `@n` of a long-term identifier that `smem --add` creates depends on the order of pointers in Soar's `ltm_set`, when one clause creates several. It stayed the same in 30 runs of `arithmetic-smem`, but is not guaranteed, so regenerated snapshots should be checked against gold traces that name one.
