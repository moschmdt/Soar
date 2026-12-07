# AGENTS.md — Living Codebase Memory (Soar)

## Purpose

This file is the persistent memory for coding agents working in this repository.

It must be kept up to date whenever an agent learns something crucial about the codebase.

## Non-Negotiable Rule

On every task, if you discover important new information, update this file in the same change set before finishing.

Important new information includes (not exhaustive):

- Build, test, or runtime commands that actually work (or fail in a specific way)
- Project structure and ownership boundaries
- Architectural constraints and invariants
- Naming, style, or API conventions expected by maintainers
- Platform-specific behavior (macOS/Linux/Windows differences)
- Debugging workflows, useful scripts, and known pitfalls
- Any “gotcha” that could cause future regressions or wasted time

If nothing new was learned, state that explicitly in your final handoff.

## Update Protocol (Mandatory)

1. Read this file at the start of the task.
2. As you work, collect durable facts (not temporary speculation).
3. Before finishing, append or revise the relevant section(s).
4. Add a short entry to **Learning Log** with date and what changed.
5. Keep entries concise and factual.

## Confidence Labels

Use one of these tags for key facts:

- **[confirmed]** verified by running tools/commands or direct code inspection
- **[inferred]** strongly implied by code structure but not directly executed
- **[needs-validation]** likely true, but not yet validated

## Repository Snapshot (Initial)

- **Repo name:** Soar
- **Top-level build systems present:** CMake and SCons [confirmed]
- **Notable top-level dirs:** `Core/`, `SoarCLI/`, `UnitTests/`, `PerformanceTests/`, `Java/`, `Tcl/`, `scripts/`, `build/` [confirmed]
- **Existing build artifacts directory:** `build/` with `Debug/` and `Release/` subtrees [confirmed]

## Architecture Notes

Populate with stable architectural facts. Keep this focused on cross-cutting structure.

- [confirmed] `Core/` contains primary subsystem implementations and shared components.
- [confirmed] `SoarCLI/` contains CLI-specific sources and build scripts.
- [confirmed] `UnitTests/` contains test sources and build definitions.
- [confirmed] `Kernel::CreateRemoteConnection(...)` in `Core/ClientSML/src/sml_ClientKernel.*` uses `Connection::CreateRemoteConnection(...)` to connect over sockets to an already-running kernel process.
- [confirmed] `RemoteConnection::SendMsg`/`ReceiveMessages` in `Core/ConnectionSML/src/sml_RemoteConnection.cpp` serialize SML messages as XML strings (`GenerateXMLString`, `SendString`, `ReceiveString`, `ParseXMLFromString`).
- [confirmed] `DataSender::SendString`/`ReceiveString` in `Core/ConnectionSML/src/sock_DataSender.cpp` frame each XML message as `4-byte network-order length` + `raw XML bytes`.
- [confirmed] The authoritative set of client->kernel XML query commands is the `m_CommandMap` initialized in `KernelSML::BuildCommandMap()` at `Core/KernelSML/src/sml_KernelSMLHandlers.cpp`.
- [confirmed] Operator explanation tracking supports all-mode and exclusions: `explain track-operator --all` (or `-a`) enables tracking for all operators, `explain untrack-operator <name>` excludes a specific operator while in all-mode, and `explain track-operator <name>` re-includes an excluded operator.
- [confirmed] In `OperatorExplanationManager::record_decision`, all-mode (`track_all_operators`) must bypass the `tracked_names.empty()` early-return guard; otherwise `explain track-operator --all` accepts input but records zero decision rows. Correct guard: return only when `!stmts || (!track_all_operators && tracked_names.empty())`.
- [confirmed] `slot->OSK_prefs` is filled only when `add_OSK` holds in `run_preference_semantics()` (`decide.cpp`): chunk `add-osk` on, not a consistency check, and the slot's state is below the top goal level. Top-state operator slots never have OSK preferences, so anything that records only OSK prefs records nothing for top-state decisions. `record_decision` therefore walks `s->all_preferences` (via `all_of_slot_next`) and only flags OSK membership.
- [confirmed] A numeric-indifferent preference carries its value in `pref->referent` (an int or float constant); read it with `get_symbol_value(referent, double&)` from `symbol.h`. `pref->numeric_value` on candidates is the combined value computed during selection, not the single preference's value.
- [confirmed] `explain question` (`Core/SoarKernel/src/explain_question/`, CLI in `cli_explain.*`) matches question words to the datamap stored with SML `set_datamap` (`AgentSML::GetDatamapJSON()`) and walks `thisAgent->all_wmes_in_rete`. It renders symbols with `to_string(true)`, which is what `print` uses, and marks acceptable-preference WMEs with " +". It is a C++ port of the Python prototype `src/soar_explain` of the explainable-soar-agents superproject, which checked it for identical output (`test/kernel_parity.py`) and was removed on 2026-10-23; changes to the matching no longer have a Python twin.
- [confirmed] Besides path WMEs, `explain question` returns provenance, operator, rule and context evidence in the gold-trace element format (`via` says which). It reads the operator explanation log through `OperatorExplanationManager::select(sql, args)`, a read-only query that returns rows as JSON and is empty without tracking. Proposal rules, halting rules and outcome rules are found by inspecting `production::action_list`: `MAKE_ACTION` with `ACCEPTABLE_PREFERENCE_TYPE` on attribute `operator`; `FUNCALL_ACTION` whose `rhs_value_to_funcall_list(a->value)->first` is the `rhs_function` named `halt`; `MAKE_ACTION` on `reward`, `success`, `failure` or `numeric-value`. `--wm-only` restores the path-only result, which the parity checks compare with the Python reference.
- [confirmed] `explain operator <name>` shows a window of the recorded decisions (`OperatorDecisionWindow` in `operator_explanation.h`): by default the last 50 that also fit into 40,000 characters of the requested format (`OperatorDecisionWindow::max_chars`, at least the most recent cycle); a given `--last` counts decisions only (0 for all). Windows are limited by `--start`/`--stop` cycles and never split a cycle. The text preference lines name operators with their identifiers (`better(op-a (O3), op-b (O2))`); the superproject's `src/soar_eval/evidence.py` parses these lines, so change both together. Text and JSON both start with a summary of all recorded decisions, the earlier ones (with the uses in the 500 cycles before the window), those before `--start` and after `--stop`, each with the exact command that shows it. `print_decisions`/`print_decisions_json` share `recorded_decisions` and `select_decisions` (anonymous namespace in `operator_explanation.cpp`). `explain question` reads the log through `select()` and is not affected.
- [confirmed] Instantiations at the top goal level hold no references to the WMEs of their conditions: `instantiation.cpp` adds them only for subgoal matches unless `DO_TOP_LEVEL_COND_REF_CTS` is defined. So `cond->bt.wme_` of a top-level instantiation can point to a freed WME; the symbols in the condition's tests are safe to read (`OperatorExplanationManager::record_conditions`).
- [confirmed] In the gtests, `sml::Agent::HadError()` does not report a failed CLI command: use `Agent::GetLastCommandLineResult()` (false on failure). `GetLastErrorDescription()` can return a null pointer, which a `<<` into a gtest message turns into a `std::string` exception.
- [confirmed] `soar -s <file> "<cmd>" "<cmd>"` joins all trailing arguments into one command line, so several commands after `-s` fail with 'Too many arguments'; put them into the sourced file instead.
- [confirmed] `nlohmann::json::operator[]` on a const object with a missing key is undefined behaviour. It crashed `test_soar_mcp_gtest` only when run from `build/Release/tests` (under ctest), never from the source directory. Read optional fields with `.value(key, default)` or check `.contains()` first. In `explain question` results only WMEs (and episode WMEs) have `attr` and `value`; decisions, statistics, rules and aggregates do not. The crash is intermittent: it hit about 1 in 3 full ctest runs, and a segfault there takes about 10 s while systemd-coredump writes the core, which `coredumpctl` then holds.
- [confirmed] `SoarMCP/` (CMake option `MCP`, off by default) builds `soar-mcp`, an MCP stdio server whose logic lives in the static library `soar_mcp_server`, so that `test_soar_mcp_gtest` can drive it over string streams. It talks to the agent only through `Agent::ExecuteCommandLine("explain question --json ...")`; CLI failures show in `Agent::GetLastCommandLineResult()`.

## Build & Test Knowledge

Record only commands validated in this repository context.

### CMake

- [confirmed] A configured build tree exists under `build/Debug/`.
- [needs-validation] Preferred VS Code workflow for CMake tasks should use CMake Tools integration for build/test execution.
- [confirmed] Top-level `CMakeLists.txt` builds a unified `soar_lib` from `ClientSML`, `ConnectionSML`, `ElementXML`, `KernelSML`, and `SoarKernel` sources.
- [confirmed] CI workflow `.github/workflows/cmake-multi-platform.yml` selects CMake presets by matrix as `${build_type}-${shared|test}`; current matrix hits `Debug-test`, `Debug-shared`, `Release-test`, and `Release-shared`.
- [confirmed] `BUILD_PERFORMANCE_TESTS` must be explicitly set per preset to keep performance tests out of CI, because top-level `CMakeLists.txt` adds `PerformanceTests/` when the variable is undefined.
- [confirmed] CPack package contents are driven by install rules: executable install coverage now includes `soar` (`SoarCLI/CMakeLists.txt`), `test_soar`/`test_external_lib` (`UnitTests/CMakeLists.txt`), and `PerformanceTests` when that target is built (`PerformanceTests/CMakeLists.txt`).
- [confirmed] GitHub Actions workflow `.github/workflows/cmake-multi-platform.yml` now gates release publishing via a `release-gate` job and publishes CPack `.tar.gz`/`.deb` artifacts to GitHub Releases on `release` events and on tag pushes whose commit is an ancestor of the repository default branch.

- [confirmed] The `Release-static` preset builds the gtest targets too (`BUILD_TESTS=ON`), and `ctest --preset Release-static` runs all suites (seven with `-DMCP=ON`); no Debug Conan install is needed for testing.
- [confirmed] `cmake --preset Release-static -DMCP=ON` adds `soar-mcp` (`build/Release/SoarMCP/soar-mcp`) and `test_soar_mcp_gtest`. The option stays in the build directory's cache for later builds.
- [confirmed] ONNX Runtime is optional and not a Conan dependency. `cmake --preset Release-static -DONNXRUNTIME=ON` includes `cmake/OnnxRuntime.cmake`, which downloads the NuGet package `Microsoft.ML.OnnxRuntime` 1.24.4 (125 MB), checks its SHA-256, unpacks only the headers, the library of the platform, `LICENSE` and `ThirdPartyNotices.txt` into `build/<type>/onnxruntime-1.24.4/` (44 MB), and imports the library as the shared target `onnxruntime::onnxruntime`. `soar_lib` links it PRIVATE (define `SOAR_ONNXRUNTIME`), and `test_onnxruntime_gtest` is built. A stamp file skips the download on later configures. `ONNXRUNTIME_URL` (a list, tried in order) takes a mirror or a local `.nupkg`.
- [confirmed] The ConanCenter recipe `onnxruntime/1.24.4` no longer works: it downloads the source from `github.com/microsoft/onnxruntime`, which returns 404 since 2026-11-17 (the release downloads too), and ConanCenter's source backup needs a login. NuGet still serves the packages. Its `libonnxruntime.so` has the SONAME `libonnxruntime.so.1` and no dependencies beyond glibc and libstdc++, so the module copies it under that name; `libonnxruntime_providers_shared.so` is not needed for the CPU provider. The package also holds osx-arm64 and win-x64 libraries; the module accepts only Linux on x86_64 and aarch64 so far.
- [confirmed] The executables get the build directory's `onnxruntime-1.24.4/lib` in their build RUNPATH automatically; `cmake --install` puts `libonnxruntime.so.1` into `lib/` and gives the installed executables the RUNPATH `$ORIGIN/../lib` (the module appends to `CMAKE_INSTALL_RPATH`, so it is included before any target is defined). The `soar` binary is 6.8 MB with ONNX Runtime (it was 42 MB with the static Conan build). With `MCP` and `ONNXRUNTIME` on, `ctest --preset Release-static` runs nine suites.
- [confirmed] `explain question --model <dir>` (or `SOAR_EMBEDDING_MODEL`) links the question to the datamap with BAAI/bge-m3 through ONNX Runtime; it is the only linker since 2026-12-04, so without the ONNXRUNTIME build option or the model `explain question` answers nothing (`Core/SoarKernel/src/explain_question/embedding_linker.{h,cpp}`, matching in `explain_question.cpp`). It embeds the whole question as one text and compares it with every document (datamap, rule names, long-term identifiers); there are no spans and no `--span` option since 2026-12-01. `UnigramTokenizer` reads the model's `tokenizer.json` and gives the Hugging Face token ids on 6,389 texts (`tests/UnitTests/data/bge_m3_tokenizer_cases.json` holds 674 of them); the Precompiled normalizer is a Darts-clone double array that is ported as the longest-prefix lookup of SentencePiece. Without the ONNXRUNTIME build option, `SentenceEmbedder::open` reports an error; the tokenizer still compiles and is tested.
- [confirmed] Embedding scores are not calibrated (cosines of unrelated short texts are 0.4 to 0.5; the whole question scores 0.27 to 0.90 against its best datamap documents, German lower than English), so the linker selects by rank (`--top-k`, default 5 targets; `rule_top_k` 3 rules) and filters only with a low threshold. Rule names become documents without number-only parts; documents shared by more than `max_rules_per_term` rules are skipped, because BW-RL has 5,120 generated rules that differ only by a number (embedding all of them took 98 s).
- [confirmed] The SML client of the superproject's tooling needs a long timeout for the first embedding question of an agent (model load 1.5 s plus up to 9 s of rule documents).
- [confirmed] Tests that need the 2.3 GB model skip unless `SOAR_EMBEDDING_MODEL` points to the model directory and the build has ONNX Runtime: `GivesTheIdsOfTheReferenceTokenizer`, `GivesTheCosinesOfTheReferenceSetup`, every test of the fixtures `ExplainQuestionLinkedTest` and `ExplainQuestionMemoryTest` (16 of 20 in `test_explain_question_gtest`) and `SoarMcpTest.AskReturnsWmes`. `ctest` passes the variable on from its environment. A gtest fixture that calls `GTEST_SKIP()` in `SetUp` still runs `TearDown`, so `TearDown` must not touch what `SetUp` skipped creating, and a derived fixture checks `IsSkipped()` after the base `SetUp`.

### Protocol probing

- [confirmed] A standalone raw-socket probe script exists at `scripts/sml_socket_probe.py` that tests remote protocol connectivity using commands `version` and `get_agent_list`, with optional `cmdline`.
- [confirmed] On macOS, running `install/bin/soar -l -p 12121` allows successful raw-socket probe execution (`python3 scripts/sml_socket_probe.py --host 127.0.0.1 --port 12121`) with valid `version` and `get_agent_list` responses.
- [confirmed] Remote `cmdline` calls via probe were validated against agent `soar` for commands `step`, `print <s>`, and `run 1`, returning expected raw CLI text responses.
- [confirmed] Machine-readable protocol artifacts exist at `docs/sml-xml-command-catalog.schema.json` and `docs/sml-xml-command-catalog.json`, derived from `KernelSML::BuildCommandMap()` and handler argument inspection.

### SCons

- [confirmed] SCons scripts are present (`SConstruct`, per-module `SConscript` files).

## Conventions & Guardrails

- Keep changes minimal and scoped to the user request.
- Fix root causes when feasible; avoid cosmetic churn.
- Do not change unrelated files opportunistically.
- Preserve existing style in each touched component.

## Known Pitfalls

Add concrete pitfalls here as they are discovered.

- [needs-validation] Multiple build systems (CMake + SCons) may diverge in generated outputs/configuration.
- [confirmed] The API supports both embedded and remote modes; using `CreateKernelInNewThread/CreateKernelInCurrentThread` embeds kernel code in-process, while `CreateRemoteConnection` communicates via socket/XML to an external kernel process. Confusing these modes can lead to incorrect deployment assumptions.
- [confirmed] Remote SML socket transport uses length-prefixed XML frames (not newline-delimited XML); adapters must implement exact framing to avoid desynchronization.
- [confirmed] `SoarCLI` flags are easy to misuse: `-n` disables ANSI color (it does not set port), and without `-l` the kernel runs in current-thread mode where remote requests may not be serviced while idle, causing socket client timeouts.
- [confirmed] In CI release jobs, `cpack --preset Release-test|Release-shared` can include `UnitTests` binaries because they are now installed; `PerformanceTests` binaries are still excluded in CI because CI-used configure presets set `BUILD_PERFORMANCE_TESTS=OFF`.
- [confirmed] `UnitTests/CMakeLists.txt` globs all `SoarUnitTests/*.cpp` into `test_soar`; any gtest-only source in that folder must be explicitly removed from `TEST_SOURCES` or `test_soar` will compile it without gtest include/link settings.
- [confirmed] The kernel is a unity build: `Core/SoarKernel/SoarKernel.cxx` `#include`s every kernel `.cpp`. A new kernel source must be added there and its directory to the `HEADERS` glob and `target_include_directories` in the top-level `CMakeLists.txt`. All kernel files share one translation unit, so keep helper names in a named or anonymous namespace (e.g. `soar::explain`) to avoid collisions.
- [confirmed] The build uses C++20, where `concept` is a keyword; it cannot be a variable name.
- [confirmed] The CLI tokenizer (`Core/shared/tokenizer.h`) treats `; # " | { } \` and newlines specially, and the option parser reads any word starting with `-` as an option. Free text passed to `ExecuteCommandLine` (e.g. a user's question) must have these removed; see `soar::mcp::cli_words()`.
- [confirmed] An embedded kernel can print to stdout when debug output is on (`Output_Manager::stdout_mode`). A process whose stdout carries a protocol (MCP over stdio) runs `output console off` after creating the agent. `CreateKernelInCurrentThread(false, Kernel::kSuppressListener)` opens no listening port.
- [confirmed] Snapshots check only the Soar version string, so a snapshot from an older build of the same version loads its SQLite databases as they were. A schema change to a restored database (e.g. the operator explanation DB) needs an upgrade step before the statements are prepared; `OperatorExplanationManager::upgrade_schema()` in `init_db()` is the pattern (`pragma_table_info` check, then `ALTER TABLE ... ADD COLUMN`).

## Open Questions

Track unresolved but important uncertainties.

- Which build system is canonical for CI and release artifacts?
- What is the preferred full local test command for maintainers?

## Learning Log

Append one bullet per task when new crucial knowledge is learned.

- 2026-03-03: Initialized AGENTS memory file with mandatory update protocol and baseline repository facts. [confirmed]
- 2026-03-03: Confirmed SML remote mode uses XML-over-socket transport and that deployment requirements differ between embedded (`CreateKernelIn*`) and remote (`CreateRemoteConnection`) client modes; added CMake unified-library note. [confirmed]
- 2026-03-03: Confirmed SML socket framing detail for remote mode (`uint32` big-endian length prefix before XML payload), relevant for custom non-SWIG clients. [confirmed]
- 2026-03-03: Added protocol analysis doc at `scons/scons-local-4.4.0/SCons/Tool/docbook/docs/sml-xml-remote-protocol.md` and a runnable external probe script `scripts/sml_socket_probe.py` for non-library remote testing. [confirmed]
- 2026-03-03: Validated probe timeout cause and fix for `SoarCLI`: launch with `-l -p <port>`; `-n` is color toggle, not port argument. Verified successful probe response on `127.0.0.1:12121`. [confirmed]
- 2026-03-03: Fixed probe `get_agent_list` parsing to read `<name>` character data (now returns `agents=['soar']`) and validated remote `cmdline` execution for `step`, `print <s>`, and `run 1`. [confirmed]
- 2026-03-03: Confirmed `KernelSML::BuildCommandMap()` is the protocol source of truth for supported client->kernel SML `command` names (more reliable than constant declarations alone). [confirmed]
- 2026-03-03: Added machine-readable SML command catalog schema + instance under `docs/` to support downstream agent/tool generation workflows. [confirmed]
- 2026-03-10: Updated CI-used CMake presets (`Debug-test`, `Debug-shared`, `Release-test`, `Release-shared`) to explicitly set `BUILD_PERFORMANCE_TESTS=OFF`; added install rules for `test_soar`, `test_external_lib`, and `PerformanceTests` so CPack can include those executables when built. [confirmed]
- 2026-03-10: While adding `FindByAttribute` miss logging, confirmed this workspace does not currently expose `spdlog/spdlog.h` to `Core/ClientSML/src/sml_ClientIdentifier.cpp`; implemented conditional `__has_include` guard for spdlog-based logging with safe fallback. [confirmed]
- 2026-03-10: Fixed gtest build break by excluding `UnitTests/SoarUnitTests/IdentifierExceptionTests.cpp` from `test_soar` glob sources and building it only via dedicated `test_identifier_exceptions_gtest` target; verified by CMake build + passing CTest `test_identifier_exceptions_gtest`. [confirmed]
- 2026-03-10: After removing `FindByAttribute` throw, validated gtest log assertion pattern by routing default spdlog logger to `ostream_sink_mt` in `tests/UnitTests/IdentifierExceptionTests.cpp` and checking message text; verified with CMake build + passing CTest `test_identifier_exceptions_gtest`. [confirmed]
- 2026-04-16: Added `print_decisions_json()` to `OperatorExplanationManager` using `nlohmann_json/3.12.0` (already in conanfile.py); wired `find_package(nlohmann_json)` + link in top-level CMakeLists.txt. Added `--json` flag to `explain operator <name>` CLI command via new `pArg3` parameter in `DoExplain`. Added GTest unit test target `test_operator_explanation_gtest` in `tests/CMakeLists.txt` with 10 tests covering track, untrack, text output, JSON output, and empty-DB paths. [confirmed]
- 2026-03-10: Implemented `OperatorExplanationManager` feature — a new subsystem that records why operators were selected, stored in an in-memory SQLite database. CLI commands: `explain track-operator <name>`, `explain untrack-operator <name>`, `explain operator <name>`. Hook is in `decide_context_slot()` in `decide.cpp`. [confirmed]
- 2026-03-10: **SQLite STATIC vs TRANSIENT lifetime bug**: `soar_module::sqlite_statement::bind_text()` uses `SQLITE_STATIC` — SQLite keeps the raw `char*` pointer without copying. Binding local `std::string::c_str()` then executing is safe **only** if the string outlives the next `sqlite3_bind_*` or `sqlite3_reset` call on the same parameter. When local strings are destroyed after `execute(op_reinit)` but the same statement object is reused next cycle, the pointers become dangling. **Fix**: Added `bind_text_transient()` to `soar_db.h` using `SQLITE_TRANSIENT` (SQLite copies the string immediately). Always use `bind_text_transient()` for any local/short-lived string data. [confirmed]
- 2026-03-10: **`bind_text_transient` nullptr guard**: Calling `sqlite3_bind_text(..., nullptr, -1, SQLITE_TRANSIENT)` causes SQLite to call `strlen(nullptr)` → segfault because the length -1 triggers NTS mode. `bind_text_transient` must guard for `nullptr` and call `sqlite3_bind_null` instead. [confirmed]
- 2026-03-10: **`printa_sf` format specifiers**: `outputManager->printa_sf()` uses its own format engine, NOT `printf`. Key specifiers: `%s` = `char*`, `%y` = `Symbol*`, `%d` = `int64_t`, `%u` = `uint64_t`, `%f` = `double`, `%l` = `condition*`, `%t` = `test`, `%a` = `action*`. Never use `%lld`/`%llu`/`%ld`/`%p` etc. — `%l` is consumed as a condition pointer. [confirmed]
- 2026-03-10: **Soar preference syntax**: In Soar rules, `>` = best, `<` = worst, `>` + value = better(binary), `<` + value = worse(binary), `=` = unary-indifferent, `!` = require, `-` = reject, `~` = prohibit. The word "best" is not a preference specifier; it creates a symbolic constant. [confirmed]
- 2026-03-10: **Impasse type constants** (from `Core/SoarKernel/src/shared/constants.h`): `NONE_IMPASSE_TYPE=0`, `CONSTRAINT_FAILURE_IMPASSE_TYPE=1`, `CONFLICT_IMPASSE_TYPE=2`, `TIE_IMPASSE_TYPE=3`, `NO_CHANGE_IMPASSE_TYPE=4`. [confirmed]
- 2026-03-10: **SoarCLI `-c` flag is syntax-check only**: `-c <file>` parses the file for syntax errors and exits; it does NOT execute the file as a Soar script. Use `-s <file>` to source and execute a Soar script. [confirmed]
- 2026-04-16: Added operator explanation all-mode tracking CLI path: `explain track-operator --all` / `-a`, with exclusion semantics via `explain untrack-operator <name>` and re-include via `explain track-operator <name>`; validated with CMake build + passing CTest `test_operator_explanation_gtest`. [confirmed]
- 2026-04-16: Fixed all-mode recording regression by updating `record_decision` guard to allow capture when `track_all_operators=true` and `tracked_names` is empty; validated via scripted `water-jug-simple` run showing recorded decision output for `initialize-water-jug` after `explain track-operator -a`, and rebuilt `install` target. [confirmed]
- 2026-10-22: Operator explanation now records every selection preference of a decision (all types except acceptable, which are the candidates) instead of only `OSK_prefs`, which are empty at the top state. New `decision_preferences` columns `numeric_value` (numeric-indifferent value) and `osk` (in the slot's OSK prefs); text and JSON output show both. `upgrade_schema()` adds the columns to databases restored from older snapshots (old rows get `osk = 1`). Validated with two new gtests, `ctest --preset Release-static` (5/5), and loading a pre-change water-jug-look-ahead snapshot and running on. [confirmed]
- 2026-10-22: Added `explain question` (kernel module `explain_question/`, CLI options `--json --datamap --language --threshold --top-k --scope`) and the optional MCP server `soar-mcp` (`SoarMCP/`, CMake option `MCP`): stdio JSON-RPC with the read-only tool `ask_agent`, translation through MCP sampling, risk-gated MCP elicitation, and a question classifier loaded from a CSV file. User documentation is `docs/explain-question.md`. Validated with `test_explain_question_gtest` and `test_soar_mcp_gtest` (`ctest` 7/7), plus output identical to the Python reference on 304 retrievals (kernel) and 152 questions (soar-mcp) of the superproject's test set. SCons was not updated, since it is deprecated. [confirmed]
- 2026-10-22: `explain question` gained provenance, operator, rule-name and context evidence; `--wm-only` keeps the previous result. Added `OperatorExplanationManager::select()`. Validated with new gtests (`ctest` 7/7). On the superproject's test set, every returned element matches the snapshot when checked by its independent Python resolver, and the gold-trace key recall rose from 0.15 to 0.96 (English) and from 0.05 to 0.85 (German). [confirmed]
- 2026-10-23: Added the optional ONNX Runtime dependency (Conan option `with_onnxruntime`, CMake option `ONNXRUNTIME`) for embedding-based question linking (BAAI/bge-m3) in `explain question`. `test_onnxruntime_gtest` checks the version and runs an embedded 99-byte Add model; `ctest` 8/8. The superproject removed the Python prototype of `explain question`.
- 2026-10-23: Added the embedding linker for `explain question` (option `--linker embedding`, `--model`, `--span`; `soar-mcp` passes them on). On the superproject's test set it raises the key recall of German questions over all evidence from 0.851 to 0.923 (English 0.958 to 0.947) at the same evidence size; see `docs/linking-evaluation.md` there. `ctest` 9/9 with the model.
- 2026-11-04: Removed the risk score, the question classifier (`SoarMCP/question_classifier.*`) and the MCP elicitation from `soar-mcp`, with the options `--questions`, `--criticality` and `--risk-threshold`, because risk ratings became a separate research idea. The category served only the criticality, and the elicitation was only triggered by the risk. The last commit with them is `e18d3245b`. Kernel behaviour is unchanged. `Server::request` stays for the translation bridge (MCP sampling).
- 2026-11-04: `explain question` gained evidence from episodic memory (`via` `epmem`, element `episode-wme`) through the new `epmem_read_episode()`, which shares `epmem --print`'s reconstruction without printing. `epmem --print n` is valid for 1 to the current time - 1 and shows the state after cycle n; node ids `<idN>` are not working-memory ids, and acceptables print as `^attr*`. `epmem --stats` is not constant across a read: `Memory Usage` and `Memory Highwater` are SQLite's allocator counters, so compare the other lines to show that nothing was written.
- 2026-11-04: `explain question` gained evidence from semantic memory (`via` `smem`, element `smem-wme`) through the new `SMem_Manager::read_lti_ids()` and `read_lti()`, which only read. `smem --print` does not exist; use `smem --history @n`, and `smem --query`. `smem --add` numbers the new identifiers of a clause while iterating `ltm_set`, which is keyed on pointers, so the `@n` can vary with the heap: in a gtest fixture two equal facts swapped places in half of the runs, while `arithmetic-smem` stayed the same in 30 CLI runs. Tests must not rely on which of several new identifiers gets which number.
- 2026-11-04: The embedding linker of `explain question` now has a threshold (`--threshold`, default 0.5; lexical stays 0.7), which also applies to its rules and semantic memory. `Options::threshold` below 0 means the linker's default, so callers must not pass 0.7 by reflex: the Python tooling and `soar-mcp` only pass it when it is set. `--threshold 0` gives the old top-k behaviour, which `test/link_eval.py` needs to rank all targets. bge-m3 scores German spans lower than English ones against an English datamap, so a single threshold costs German first.
- 2026-12-01: The embedding linker of `explain question` embeds the whole question instead of every span of 1 to 3 words; `--span` (CLI and `soar-mcp`) is gone. In the superproject's linker experiments (`docs/linking-experiments.md` there) this raised key recall on the development items from 0.865 to 0.907 (English) and 0.830 to 0.874 (German) at threshold 0, mostly through episodes, and nothing else did better. The default threshold is now 0.35 (`DEFAULT_THRESHOLD_EMBEDDING`), chosen again by the same rule, because whole-question cosines are lower than span cosines. `--links` and `--documents`, added for those experiments, were reverted (`533d5648d`). `test_explain_question_gtest` 26/26 with the model. [confirmed]
- 2026-12-01: ONNX Runtime now comes from Microsoft's prebuilt NuGet package (`cmake/OnnxRuntime.cmake`, CMake option `ONNXRUNTIME`), not from Conan, because the GitHub repository that the Conan recipe downloads from returns 404. The Conan option `with_onnxruntime` is gone, with the Boost and date defaults and the `force=True` on `nlohmann_json` that only ONNX Runtime needed. `IsTheConanVersion` became `IsThePinnedVersion` (version from CMake). bge-m3 embeddings of 205 texts through `SentenceEmbedder` with this library differ from Python `onnxruntime` 1.31.1 by at most 2.4e-7. `ctest --preset Release-static` 9/9 with the model. [confirmed]
- 2026-12-03: `explain operator` shows a window of the recorded decisions instead of all of them, because a long run records thousands (an LLM through soar-code-extension got outputs of 210,000 characters): `--last <n>` (default 50, 0 for all), `--start`/`--stop <cycle>`, and a summary first with the counts of the decisions not shown and the commands for them (text, and JSON fields `recorded`, `window`, `earlier`, `before_start`, `later`). New `CommandLineInterface::DoExplainOperator`. Found on the way: `record_conditions` crashes on a top-level proposal whose matched WME was freed (see Architecture Notes). `test_operator_explanation_gtest` 20/20, `ctest --preset Release-static` 9/9. [confirmed]
- 2026-12-03: The preference lines of `explain operator` name each operator with its identifier, because candidates of one name could not be told apart. The window limits the number of decisions, not the size: on the superproject's `arithmetic` snapshot the default 50 decisions are 216,000 characters of text (303,000 of JSON), and `--last 10` is 45,000 (63,000). [confirmed]
- 2026-12-03: Without `--last`, `explain operator` also limits the shown decisions to 40,000 characters. soar-code-extension wraps and escapes the output (about +3% for text, +19% for JSON), which keeps its tool results under the superproject's 50,000. [confirmed]
- 2026-12-03: Fixed a segfault of `explain track-operator`: `record_conditions` read `cond->bt.wme_`, which instantiations at the top goal level do not reference (so it can be freed while their preference is still in the slot: `:o-support` proposals, or a decision made after max-elaborations). It now reads the symbols of the instantiated condition's equality tests. Never read `bt.wme_` of a top-level instantiation (`snapshot_wm.cpp` only compares the pointer). The branch for negated conjunctions was dead (the rete gives their parts no WME) and is gone. [confirmed]
- 2026-12-04: Removed the lexical linker of `explain question` (stopword lists, character trigrams, `--linker`, `--language`, `detect_language()` and the other text helpers, `Datamap::terms`, `match()`) and the translate bridge of `soar-mcp` (`--bridge`, `--datamap-language`, MCP sampling), in the superproject's decision 22: it found no link in most German questions. The embedding linker is the only one: `DEFAULT_THRESHOLD` 0.35 and `DEFAULT_TOP_K` 5 replace the per-linker defaults, and the JSON result no longer has `language`, `concepts`, `linker` or a `question_term` in its mappings (soar-mcp's result also lost `translated` and `question_en`). Arm A's evidence is unchanged: the superproject's `scripts/retrieval_eval.py` gives the same rows on all 204 development questions (102 items, English and German) as before, apart from the times. The tests that ask questions moved to the embedding linker and skip without the model; `test_explain_question_gtest` 20/20 and `test_soar_mcp_gtest` 5/5 with it. [confirmed]
- 2026-12-07: `test_soar_mcp_gtest` (`AskReturnsWmes`) segfaulted in about 1 of 3 full ctest runs. The server's reply was correct (found in the core with `coredumpctl dump` and `strings`); the test read `w["attr"]` of every result on a const json, and context elements have no `attr`. The test and `ExplainQuestionTests.cpp` (`Find`, `HasWme`) now use `.value()`. 15 full ctest runs passed since. [confirmed]
