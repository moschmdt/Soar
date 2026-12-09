# Agent Snapshots

`snapshot` saves a complete agent to a directory and loads it into a new agent
(usually in a new kernel). The loaded agent has the **same identifiers and
timetags** as the saved one, no rule fires again for a match that already
fired, and it keeps running like the original would have (see
[Differences from the original](#differences-from-the-original-after-a-load)).

```shell
snapshot save <directory> [--without-chunker-state]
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
| `datamap.vsa.json` | the datamap stored in the agent (`load datamap`, SML `set_datamap`), if any; a load stores it again, and the manifest names it under `datamap` |

Retrieval results that are in working memory (long-term identifiers, the
instantiations that created them and the lists the architecture removes them
with) are restored like any other working memory. Episodic memory restarts
recording from the restored working memory, as it does whenever a database is
opened again.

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

## Limitations

### Save is refused

`snapshot save` refuses and says why when the agent is in one of these states,
so a snapshot never silently loses anything. Run the agent one phase further or
change the setting, then save again.

| State | Message mentions | What to do |
|---|---|---|
| Substates while chunking is on (`chunk always`, `only`, `except`) | `Chunking is enabled and the agent has substates` | `chunk never` before saving, save while only the top state exists, or `--without-chunker-state` (see below) |
| Not at a phase boundary: wme changes not yet processed, rules waiting to be asserted, or a state that was just removed whose instantiations are still to be retracted (`pending: wmes_to_add`, `nil-goal-retractions`, ...) | `stopped in the middle of a phase` | run one more phase, then save |
| Working memory activation is enabled | `Working memory activation is enabled` | `wm activation --set activation off` |
| RL apoptosis (rule decay) is enabled | `RL apoptosis` | `rl --set apoptosis none`. Plain Soar-RL is supported. |
| Semantic memory spreading activation is on and long-term identifiers are in working memory | `spreading activation is on` | `smem --set spreading off` |
| The directory already contains a snapshot | `already contains a snapshot` | choose another directory |

A refused save leaves nothing behind.

### `--without-chunker-state`

The chunker keeps identity information on every condition and preference of an
instantiation in a substate. That information is not saved. With chunking on and
a substate open, `snapshot save <dir> --without-chunker-state` saves everything
else and records that chunking has to be switched off. `snapshot load` then runs
`chunk never` and prints a note. Rules that were learned before the snapshot are
kept. Turn chunking on again once the states that were open are gone; doing it
earlier can make the chunker backtrace through instantiations that have no
identity information.

### Load

- The target agent must be pristine (see above) and the snapshot must come from
  the same Soar version.
- A load that fails after it started changing the agent (a damaged snapshot, a
  rule file that does not match) leaves it half initialized. Discard the agent.
- Custom RHS functions have to be registered before the load, a rule that uses
  one cannot be loaded without it. SML listeners and clients are not part of a
  snapshot; a client calls `SynchronizeInputLink()` / `SynchronizeOutputLink()`.
- Databases stored in files are restored into a new file and never overwrite an
  existing one. A relative path in the snapshot is relative to the working
  directory of the loading process.
- The random number generator is shared by all agents of a process. A load sets
  its state, which also changes the sequence of other agents in that process.

### Differences from the original after a load

- **Rule firing order.** When several rules match in the same phase, the order
  they fire in comes from the internal order of the Rete's memories. That order
  depends on the history of unlinking and relinking inside the network. The
  loader reproduces the order of the wmes and of the matches that were waiting
  to fire, which makes most agents continue exactly. In rare cases (seen with a
  Soar-RL agent that creates rules from templates) two rules of one phase fire
  in the other order. The agent does the same work, but a different one of two
  wmes created in that phase gets the lower timetag, and per-phase counts such
  as inner elaboration cycles can differ.
- **Episodic memory** records the restored working memory as new episodes from
  the next cycle on, as it does whenever a database is opened again. Intervals
  that were open at the snapshot are split there. Retrievals give the same
  results.
- **Timers and memory usage** (kernel timers, SQLite memory statistics) start
  from zero.
- The order of the production list (`print` order) is the order the Rete
  network was written in, not the order the rules were defined in.

### Not part of a snapshot

- WME singletons that chunking learned (`chunk singleton ...`) and the
  per-state flags of `chunk only` / `chunk except`.
- The `explain` chunk-explanation records.
- SVS.
- `epmem --set exclusions`.
- Trace and output settings (`watch`, `output`, `pwatch` levels) and the
  command history.
- Anything outside the agent: other agents, the kernel, environment state.

These checks are in `check_clean_point()` in
`Core/SoarKernel/src/snapshot/snapshot_wm.cpp`.

### Tested

Developed and tested with the CMake build on Linux (GCC, Debug, also with
AddressSanitizer). The SCons build, Windows and macOS were not tried; the SCons
include path for the new directory was added but not built. The agents in
`Agents/` round-trip with `chunk never` at every stop point tried, except at
the moments in the first table.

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
