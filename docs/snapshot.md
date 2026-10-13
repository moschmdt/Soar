# Agent Snapshots

`snapshot` saves a complete agent to a directory and loads it into a new agent
(usually in a new kernel). The loaded agent has the **same identifiers and
timetags** as the saved one, no rule fires again for a match that already
fired, and it keeps running like the original would have (see
[Exactness](#exactness)).

```shell
snapshot save <directory>
snapshot load <directory> [--smem-path <file>] [--epmem-path <file>]
snapshot info <directory>
```

## Saving

Save while the agent is stopped. Any phase boundary works, for example after
`run 5` or `run 1 -p`.

`snapshot save` refuses (and says why) if the agent is in a state it cannot
restore yet, so a snapshot never silently loses information. The directory must
not contain a snapshot already.

Saving connects semantic and episodic memory if they are enabled but have not
been used yet, so that their databases can be copied.

## Loading

The target agent must be **pristine**: no rules, no decision cycles, no open
semantic or episodic memory database. Load it right after creating the agent
and before sourcing anything. Any problem found before the first change is
reported without touching the agent. If a load fails half way, discard the
agent.

Client programs that use SML call `agent.SynchronizeInputLink()` (and
`SynchronizeOutputLink()`) after the load to get client side objects for the
restored links. The restored input link can then be modified like any other.

A snapshot loads only into the Soar version that wrote it. Custom RHS functions
and SML listeners are not part of a snapshot, register them before loading.

### Databases in files

If semantic or episodic memory was stored in a file when the snapshot was
taken, the loader restores into a **new** file. It uses the original path unless
you pass `--smem-path` / `--epmem-path`, and it refuses to overwrite a file that
already has content.

## What is in a snapshot

| File | Content |
|---|---|
| `manifest.json` | format version, Soar version, counts, settings and the working memory |
| `rules.rete` | the Rete network with all productions (loaded) |
| `rules.soar` | readable copy of the productions (for inspection only) |
| `settings.soar` | commands that re-apply the `chunk` and `soar` settings |
| `smem.db`, `epmem.db` | copies of the memory databases |
| `operator_explanation.db` | recorded operator decisions (`explain`) |

Restored, in this order:

1. **Rules** from the Rete network. Justifications are not part of it (they
   test identifiers); they are rebuilt from the instantiations that own them. Re-parsing rule text would reorder
   conditions and change the order matches are found in, so the network itself
   is stored.
2. **Settings**: `chunk`, `soar`, `rl`, `wm activation`, `smem`, `epmem`, the
   indifferent-selection policy and its parameters.
3. **Semantic and episodic memory** including activations, the episode counter
   and the time-stamped history.
4. **Working memory**: every wme with its identifiers and timetag, the
   preferences and instantiations behind them (including instantiations that
   are waiting to be retracted), pending decisions, the input and output link,
   and the counters that decide the next identifier and timetag.
5. **Random number generator state**, so random operator selection continues
   identically. The generator is shared by all agents of a process.
6. Soar-RL state: eligibility traces, the rules behind the previous operator,
   accumulated reward and the RL statistics.
7. Production firing counts, the operator explanation setup and its database.

Rules that fired before the snapshot stay quiet. Matches that were still
waiting to fire when it was taken fire normally afterwards.

## Not supported yet

Saving is refused, with a message, when the agent has

- **substates while chunking is on** (`chunk always`, `only`, `except`).
  Rules that were learned earlier are saved, but the chunker's identity
  information for the instantiations of open substates is not. Turn chunking
  off (`chunk never`) before saving, or save while only the top state exists.
- a state that **was just removed**: its instantiations wait to be retracted
  (`pending: nil-goal-retractions`). Run one more phase and save again.
- **working memory activation** enabled,
- RL **apoptosis** (rule decay) enabled; plain Soar-RL is supported,
- wmes from a semantic or episodic memory **retrieval** or long-term identifiers
  in working memory,
- an unfinished phase (rules waiting to be asserted, wme changes not yet
  processed).

These are checks in `Saver::check_clean_point()` and `Saver::process_identifier()`
in `Core/SoarKernel/src/snapshot/snapshot_wm.cpp`.

Not part of a snapshot either: WME singletons learned for chunking, the
`explain` chunk-explanation records, SVS, the `epmem exclusions` list, and the
`output`/`watch` settings.

## Exactness

Identifiers and timetags of everything that exists are identical after a load.
The loaded agent also continues identically in practice, with one limit: when
several rules match in the same phase, the order they fire in comes from the
internal order of the Rete's memories, and that order depends on the history of
unlinking and relinking inside the network. The loader reproduces the order of
the wmes and of the matches that were waiting to fire, which makes most agents
continue exactly. In rare cases (seen with a Soar-RL agent that creates rules
from templates) two rules of one phase fire in the other order. The agent then
does the same work, but a different one of two wmes created in that phase gets
the lower timetag.

## How it works

Kernel code is in `Core/SoarKernel/src/snapshot/`, the command in
`Core/CLI/src/cli_snapshot.cpp`.

A new agent already contains the architecture's wmes (`S1`, its `io`
structure, ...) with fixed timetags. The loader checks them against the
snapshot and removes those that the architecture had replaced by then (for
example `^present-id`).

**Substates** are created by the kernel's own goal creation code, after the
identifier and timetag counters were set to the values they had when the state
was created. The kernel hands out identifiers and timetags in a fixed order, so
this yields the same identifiers and timetags as the original.

All other wmes are created with their saved timetags and pushed through the
Rete in their original order. Preferences are attached to their slots. Each
match the Rete finds is compared (production and the timetags of the wmes its
positive conditions matched) with the saved instantiations. A saved
instantiation takes over the match; every other match stays a pending assertion.
Nothing is fired during a load.

**Instantiations of substates** keep their full condition lists, including the
wmes and preferences they refer to after those left working memory. The
chunker backtraces through these when a result is returned and builds a
justification, so they have to be exact. The conditions of top level
instantiations hold no references and are not saved.

**Justifications** are rules that only exist while their result is supported.
They cannot be stored in a Rete network (they test identifiers), so the loader
rebuilds each one from the conditions and result preferences of its
instantiation.

## Testing

`tests/UnitTests/SnapshotTests.cpp` saves an agent after every phase boundary,
loads it into a new kernel and checks that both agents have identical working
memory (identifiers and timetags) for the following phases, including an agent
with substates and justifications. It also covers random selection, the input
and output link, both memories, Soar-RL, halting and the refusals.

The demo agents in `Agents/` (a git submodule) make a good larger check:
source one, run it for N phases, `snapshot save`, load into a new kernel and
compare the next phases. With `chunk never` all of them round-trip except at
the moments listed above.

```shell
build/Debug/tests/test_snapshot_gtest
```
