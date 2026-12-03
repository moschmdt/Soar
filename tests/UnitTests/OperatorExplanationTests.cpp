#include <gtest/gtest.h>

#include "sml_Client.h"

#include <nlohmann/json.hpp>

#include <regex>

namespace {

class OperatorExplanationTest : public ::testing::Test {
protected:
  void SetUp() override {
    kernel = sml::Kernel::CreateKernelInCurrentThread(true,
                                                      sml::Kernel::kUseAnyPort);
    ASSERT_NE(kernel, nullptr);

    agent = kernel->CreateAgent("operator-test");
    ASSERT_NE(agent, nullptr);
  }

  void TearDown() override {
    if (kernel) {
      kernel->Shutdown();
      delete kernel;
    }
  }

  /* Helper: run a command and check there was no CLI-level error */
  void RunOK(const char *cmd) {
    agent->ExecuteCommandLine(cmd);
    EXPECT_FALSE(agent->HadError())
        << "Command '" << cmd
        << "' failed: " << agent->GetLastErrorDescription();
  }

  sml::Kernel *kernel = nullptr;
  sml::Agent *agent = nullptr;
};

/* Test 1: list-tracked with no operators reports the empty case */
TEST_F(OperatorExplanationTest, ListTrackedWhenEmpty) {
  std::string result = agent->ExecuteCommandLine("explain track-operator");
  EXPECT_FALSE(agent->HadError());
  EXPECT_NE(result.find("No operators"), std::string::npos)
      << "Expected 'No operators' in: " << result;
}

/* Test 2: track-operator records the name and reports it */
TEST_F(OperatorExplanationTest, TrackOperatorReportsName) {
  std::string result =
      agent->ExecuteCommandLine("explain track-operator move-north");
  EXPECT_FALSE(agent->HadError());
  EXPECT_NE(result.find("move-north"), std::string::npos)
      << "Expected operator name in output: " << result;
  EXPECT_NE(result.find("tracking"), std::string::npos)
      << "Expected 'tracking' in output: " << result;
}

/* Test 3: after tracking, list-tracked shows the operator name */
TEST_F(OperatorExplanationTest, ListTrackedShowsTrackedName) {
  RunOK("explain track-operator move-north");
  std::string result = agent->ExecuteCommandLine("explain track-operator");
  EXPECT_FALSE(agent->HadError());
  EXPECT_NE(result.find("move-north"), std::string::npos)
      << "Tracked name should appear in list: " << result;
}

/* Test 4: untrack a tracked operator */
TEST_F(OperatorExplanationTest, UntrackTrackedOperator) {
  RunOK("explain track-operator move-north");
  std::string result =
      agent->ExecuteCommandLine("explain untrack-operator move-north");
  EXPECT_FALSE(agent->HadError());
  EXPECT_NE(result.find("move-north"), std::string::npos)
      << "Expected operator name in untrack output: " << result;
}

/* Test 5: untrack an operator that was never tracked */
TEST_F(OperatorExplanationTest, UntrackNonexistentOperator) {
  std::string result =
      agent->ExecuteCommandLine("explain untrack-operator nonexistent");
  EXPECT_FALSE(agent->HadError());
  EXPECT_NE(result.find("not"), std::string::npos)
      << "Expected 'not being tracked' message: " << result;
}

/* Test 6: explain operator with no prior tracking reports the DB is empty */
TEST_F(OperatorExplanationTest, ExplainBeforeTracking) {
  std::string result = agent->ExecuteCommandLine("explain operator move-north");
  EXPECT_FALSE(agent->HadError());
  EXPECT_NE(result.find("No explanation"), std::string::npos)
      << "Expected 'No explanation data' message: " << result;
}

/* Test 7: explain operator after tracking but before running reports no data */
TEST_F(OperatorExplanationTest, ExplainAfterTrackingBeforeRun) {
  RunOK("explain track-operator move-north");
  std::string result = agent->ExecuteCommandLine("explain operator move-north");
  EXPECT_FALSE(agent->HadError());
  EXPECT_NE(result.find("No decisions"), std::string::npos)
      << "Expected 'No decisions recorded' message: " << result;
}

/* Test 8: explain operator --json with no decisions produces valid JSON */
TEST_F(OperatorExplanationTest, JSONOutputEmptyDecisions) {
  RunOK("explain track-operator move-north");
  std::string result =
      agent->ExecuteCommandLine("explain operator move-north --json");
  EXPECT_FALSE(agent->HadError()) << agent->GetLastErrorDescription();
  ASSERT_FALSE(result.empty());
  EXPECT_EQ(result[0], '{') << "JSON must start with '{', got: " << result;
  EXPECT_NE(result.find("\"decisions\""), std::string::npos)
      << "JSON must contain 'decisions' key: " << result;
  EXPECT_NE(result.find("\"error\""), std::string::npos)
      << "JSON must contain 'error' key when no data: " << result;
  /* Last character should be '}' */
  EXPECT_EQ(result.back(), '}') << "JSON must end with '}', got: " << result;
}

/* Test 9: explain operator without --json does NOT produce JSON */
TEST_F(OperatorExplanationTest, TextOutputIsNotJSON) {
  RunOK("explain track-operator move-north");
  std::string result = agent->ExecuteCommandLine("explain operator move-north");
  EXPECT_FALSE(agent->HadError());
  /* Text output should not start with '{' */
  if (!result.empty()) {
    EXPECT_NE(result[0], '{') << "Text output should not be JSON: " << result;
  }
}

/* Test 10: track multiple operators, list shows all */
TEST_F(OperatorExplanationTest, TrackMultipleOperators) {
  RunOK("explain track-operator move-north");
  RunOK("explain track-operator stay-put");
  std::string result = agent->ExecuteCommandLine("explain track-operator");
  EXPECT_FALSE(agent->HadError());
  EXPECT_NE(result.find("move-north"), std::string::npos)
      << "Expected move-north in list: " << result;
  EXPECT_NE(result.find("stay-put"), std::string::npos)
      << "Expected stay-put in list: " << result;
}

/* Test 11: track all operators with command-line argument */
TEST_F(OperatorExplanationTest, TrackAllOperatorsWithFlag) {
  std::string result =
      agent->ExecuteCommandLine("explain track-operator --all");
  EXPECT_FALSE(agent->HadError()) << agent->GetLastErrorDescription();
  EXPECT_NE(result.find("all operator"), std::string::npos)
      << "Expected track-all confirmation: " << result;

  std::string list = agent->ExecuteCommandLine("explain track-operator");
  EXPECT_FALSE(agent->HadError());
  EXPECT_NE(list.find("all operators"), std::string::npos)
      << "Expected list to report track-all mode: " << list;
}

/* Test 12: untrack in all-mode excludes by name */
TEST_F(OperatorExplanationTest, UntrackActsAsExclusionInAllMode) {
  RunOK("explain track-operator --all");

  std::string result =
      agent->ExecuteCommandLine("explain untrack-operator move-north");
  EXPECT_FALSE(agent->HadError());
  EXPECT_NE(result.find("Excluded operator"), std::string::npos)
      << "Expected exclusion message: " << result;

  std::string list = agent->ExecuteCommandLine("explain track-operator");
  EXPECT_FALSE(agent->HadError());
  EXPECT_NE(list.find("move-north"), std::string::npos)
      << "Expected excluded operator in all-mode list: " << list;
}

/* Test 13: track name in all-mode re-includes excluded operator */
TEST_F(OperatorExplanationTest, TrackInAllModeReincludesOperator) {
  RunOK("explain track-operator --all");
  RunOK("explain untrack-operator move-north");
  RunOK("explain track-operator move-north");

  std::string list = agent->ExecuteCommandLine("explain track-operator");
  EXPECT_FALSE(agent->HadError());
  EXPECT_EQ(list.find("move-north"), std::string::npos)
      << "Operator should be removed from exclusion list after re-track: "
      << list;
}

/* Three top-state operators: op-a better than op-b, numeric values on op-a
   and op-c, unary indifferents on op-a and op-b. */
static const char *kTopStatePreferenceRules[] = {
    "sp {propose*a (state <s> ^superstate nil) --> "
    "(<s> ^operator <o> + =) (<o> ^name op-a)}",
    "sp {propose*b (state <s> ^superstate nil) --> "
    "(<s> ^operator <o> + =) (<o> ^name op-b)}",
    "sp {propose*c (state <s> ^superstate nil) --> "
    "(<s> ^operator <o> +) (<o> ^name op-c)}",
    "sp {prefer*a*over*b (state <s> ^operator <a> + ^operator <b> +) "
    "(<a> ^name op-a) (<b> ^name op-b) --> (<s> ^operator <a> > <b>)}",
    "sp {numeric*a (state <s> ^operator <o> +) (<o> ^name op-a) --> "
    "(<s> ^operator <o> = 0.5)}",
    "sp {numeric*c (state <s> ^operator <o> +) (<o> ^name op-c) --> "
    "(<s> ^operator <o> = 0.25)}",
};

/* Test 14: every selection preference of a top-state decision is recorded,
   not only the OSK ones (top-state slots have no OSK preferences) */
TEST_F(OperatorExplanationTest, RecordsAllSelectionPreferences) {
  RunOK("explain track-operator --all");
  for (const char *rule : kTopStatePreferenceRules) {
    RunOK(rule);
  }
  RunOK("run 1 -d");

  std::string result =
      agent->ExecuteCommandLine("explain operator op-a --json");
  EXPECT_FALSE(agent->HadError()) << agent->GetLastErrorDescription();
  EXPECT_NE(result.find("\"referent_name\":\"op-b\",\"rule\":"
                        "\"prefer*a*over*b\",\"type\":\"better\""),
            std::string::npos)
      << "Expected the better preference: " << result;
  EXPECT_NE(result.find("{\"numeric_value\":0.25,\"osk\":false,\"rule\":"
                        "\"numeric*c\",\"type\":\"numeric-indifferent\""),
            std::string::npos)
      << "Expected op-c's numeric value: " << result;
  EXPECT_NE(result.find("{\"numeric_value\":0.5,"), std::string::npos)
      << "Expected op-a's numeric value: " << result;
  EXPECT_NE(result.find("\"type\":\"unary-indifferent\""), std::string::npos)
      << "Expected the unary indifferents: " << result;
  /* Acceptables are the candidates and are not repeated as preferences */
  EXPECT_EQ(result.find("\"type\":\"acceptable\""), std::string::npos)
      << result;
  EXPECT_EQ(result.find("\"osk\":true"), std::string::npos)
      << "Top-state preferences are never OSK: " << result;

  /* The preference lines name each operator with its identifier, the same
     one as in its candidate line */
  std::string text = agent->ExecuteCommandLine("explain operator op-a");
  auto id_of = [&text](const std::string &name) {
    std::smatch m;
    std::regex candidate("\\[(WINNER|LOSER)\\] +" + name + " \\((O[0-9]+)\\)");
    return std::regex_search(text, m, candidate) ? m[2].str() : std::string();
  };
  std::string a = id_of("op-a"), b = id_of("op-b"), c = id_of("op-c");
  ASSERT_FALSE(a.empty() || b.empty() || c.empty()) << text;
  EXPECT_NE(text.find("better(op-a (" + a + "), op-b (" + b +
                      "))  [prefer*a*over*b]"),
            std::string::npos)
      << text;
  EXPECT_NE(
      text.find("numeric-indifferent(op-c (" + c + "), 0.250000)  [numeric*c]"),
      std::string::npos)
      << text;
}

/* Test 15: in a substate, the preferences chunking uses are flagged OSK */
TEST_F(OperatorExplanationTest, FlagsOSKPreferencesInSubstate) {
  RunOK("explain track-operator --all");
  RunOK("sp {top*propose (state <s> ^superstate nil) --> "
        "(<s> ^operator <o> +) (<o> ^name top-op)}");
  RunOK("sp {sub*propose*x (state <s> ^superstate.operator.name top-op) --> "
        "(<s> ^operator <o> +) (<o> ^name sub-x)}");
  RunOK("sp {sub*propose*y (state <s> ^superstate.operator.name top-op) --> "
        "(<s> ^operator <o> +) (<o> ^name sub-y)}");
  RunOK("sp {sub*best*x (state <s> ^operator <o> +) (<o> ^name sub-x) --> "
        "(<s> ^operator <o> >)}");
  RunOK("run 3 -d");

  std::string result =
      agent->ExecuteCommandLine("explain operator sub-x --json");
  EXPECT_FALSE(agent->HadError()) << agent->GetLastErrorDescription();
  EXPECT_NE(result.find("{\"osk\":true,\"rule\":\"sub*best*x\",\"type\":"
                        "\"best\""),
            std::string::npos)
      << "Expected the best preference flagged OSK: " << result;

  std::string text = agent->ExecuteCommandLine("explain operator sub-x");
  EXPECT_TRUE(std::regex_search(
      text, std::regex("best\\(sub-x \\(O[0-9]+\\)\\)  \\[sub\\*best\\*x\\]  "
                       "\\(OSK\\)")))
      << text;
}

/* The recorded conditions come from the instantiation, not from the WME it
   matched: at the top level that WME can be gone while the proposal is still in
   the operator slot. Here :o-support keeps both proposals after the apply rule
   has removed the ^x they matched, which used to crash the recording. */
TEST_F(OperatorExplanationTest,
       RecordsConditionsOfAProposalThatOutlivesItsWME) {
  RunOK("srand 1");
  RunOK("explain track-operator --all");
  RunOK("sp {propose*init (state <s> ^superstate nil -^x -^done) --> "
        "(<s> ^operator <o> + >) (<o> ^name init)}");
  RunOK("sp {apply*init (state <s> ^operator.name init) --> (<s> ^x before)}");
  RunOK("sp {propose*a :o-support (state <s> ^x before) --> "
        "(<s> ^operator <o> + =) (<o> ^name op-a)}");
  RunOK("sp {propose*b :o-support (state <s> ^x before) --> "
        "(<s> ^operator <o> + =) (<o> ^name op-b)}");
  RunOK("sp {apply*remove (state <s> ^operator.name << op-a op-b >> ^x <x>) "
        "--> (<s> ^x <x> - ^done yes ^y after)}");
  RunOK("run 4 -d");

  std::string out = agent->ExecuteCommandLine("explain operator op-a --json");
  ASSERT_TRUE(agent->GetLastCommandLineResult()) << out;
  nlohmann::json r = nlohmann::json::parse(out);
  ASSERT_GE(r["decisions"].size(), 2u) << out;
  /* the last decision comes after ^x was removed */
  for (const nlohmann::json &c : r["decisions"].back()["candidates"]) {
    if (c.value("name", "") != "op-a" && c.value("name", "") != "op-b") {
      continue;
    }
    ASSERT_EQ(c["conditions"].size(), 1u) << out;
    EXPECT_EQ(c["conditions"][0]["id"], "S1") << out;
    EXPECT_EQ(c["conditions"][0]["attr"], "x") << out;
    EXPECT_EQ(c["conditions"][0]["value"], "before") << out;
  }
}

/* An elaboration that undoes its own condition loops until max-elaborations,
   so the decision is made while retractions are still pending */
TEST_F(OperatorExplanationTest, SurvivesADecisionWithPendingRetractions) {
  RunOK("srand 1");
  RunOK("explain track-operator --all");
  RunOK("sp {init*count (state <s> ^superstate nil -^count) --> "
        "(<s> ^count 0)}");
  RunOK("sp {propose*a (state <s> ^count <c>) --> "
        "(<s> ^operator <o> + =) (<o> ^name op-a ^count <c>)}");
  RunOK("sp {propose*b (state <s> ^count <c>) --> "
        "(<s> ^operator <o> + =) (<o> ^name op-b ^count <c>)}");
  RunOK("sp {apply (state <s> ^operator <o> ^count <c>) (<o> ^count <c>) --> "
        "(<s> ^count <c> - ^count (+ <c> 1))}");
  RunOK("run 20 -d");

  std::string out = agent->ExecuteCommandLine("explain operator op-a --json");
  ASSERT_TRUE(agent->GetLastCommandLineResult()) << out;
  for (const nlohmann::json &d : nlohmann::json::parse(out)["decisions"]) {
    for (const nlohmann::json &c : d["candidates"]) {
      for (const nlohmann::json &w : c["conditions"]) {
        EXPECT_TRUE(w["attr"] == "count" || w["attr"] == "superstate") << out;
      }
    }
  }
}

/* An agent that decides between op-a and op-b on every cycle after the
   first, so that both are recorded 70 times in 71 cycles: a long log for the
   window of explain operator. The counter starts through an operator. */
static const char *kCountingRules[] = {
    "sp {propose*init (state <s> ^superstate nil -^count) --> "
    "(<s> ^operator <o> + !) (<o> ^name init)}",
    "sp {apply*init (state <s> ^operator.name init) --> (<s> ^count 0)}",
    "sp {propose*a (state <s> ^count <c>) --> "
    "(<s> ^operator <o> + =) (<o> ^name op-a ^count <c>)}",
    "sp {propose*b (state <s> ^count <c>) --> "
    "(<s> ^operator <o> + =) (<o> ^name op-b ^count <c>)}",
    "sp {apply (state <s> ^operator <o> ^count <c>) (<o> ^count <c>) --> "
    "(<s> ^count <c> - ^count (+ <c> 1))}",
};

class OperatorWindowTest : public OperatorExplanationTest {
protected:
  void SetUp() override {
    OperatorExplanationTest::SetUp();
    RunOK("srand 1");
    RunOK("explain track-operator --all");
    for (const char *rule : kCountingRules) {
      RunOK(rule);
    }
    RunOK("run 71 -d");
  }

  nlohmann::json Explain(const std::string &cmd) {
    std::string out = agent->ExecuteCommandLine(cmd.c_str());
    EXPECT_TRUE(agent->GetLastCommandLineResult()) << cmd << ": " << out;
    return nlohmann::json::parse(out);
  }
};

/* Test 16: by default the last 50 decisions, and how to see the earlier ones */
TEST_F(OperatorWindowTest, ShowsTheLast50AndHowToPageBack) {
  nlohmann::json r = Explain("explain operator op-a --json");
  ASSERT_EQ(r["recorded"]["decisions"], 70) << r.dump();
  ASSERT_EQ(r["decisions"].size(), 50u);
  EXPECT_EQ(r["window"]["first_cycle"], r["decisions"][0]["cycle"]);
  EXPECT_EQ(r["window"]["last_cycle"], r["decisions"][49]["cycle"]);
  int64_t from = r["window"]["first_cycle"];

  const nlohmann::json &earlier = r["earlier"];
  EXPECT_EQ(earlier["decisions"], 20);
  EXPECT_EQ(earlier["last_cycle"], from - 1);
  EXPECT_EQ(earlier["prior_cycles"], 500);
  EXPECT_EQ(earlier["prior_decisions"], 20) << "all within 500 cycles";
  EXPECT_EQ(earlier["prior_selected"], earlier["selected"]);
  EXPECT_EQ(earlier["next"], "explain operator op-a --stop " +
                                 std::to_string(from - 1) + " --json");

  /* following the hint shows the other 20, and nothing is left before them */
  nlohmann::json back = Explain(earlier["next"]);
  EXPECT_EQ(back["decisions"].size(), 20u);
  EXPECT_EQ(back["decisions"][19]["cycle"], from - 1);
  EXPECT_FALSE(back.contains("earlier")) << back.dump();
  EXPECT_EQ(back["later"]["decisions"], 50);

  /* every decision is op-a's or op-b's */
  nlohmann::json b = Explain("explain operator op-b --json");
  EXPECT_EQ(r["recorded"]["selected"].get<int>() +
                b["recorded"]["selected"].get<int>(),
            70);
}

/* Test 17: --last 0 shows all, --last n the last n */
TEST_F(OperatorWindowTest, LastSetsTheWindow) {
  nlohmann::json all = Explain("explain operator op-a --last 0 --json");
  EXPECT_EQ(all["decisions"].size(), 70u);
  EXPECT_FALSE(all.contains("earlier"));
  nlohmann::json few = Explain("explain operator op-a --last 5 --json");
  EXPECT_EQ(few["decisions"].size(), 5u);
  EXPECT_EQ(few["earlier"]["decisions"], 65);
  EXPECT_NE(few["earlier"]["next"].get<std::string>().find("--last 5"),
            std::string::npos)
      << "the next page keeps the window size: " << few.dump();
}

/* Test 18: --start and --stop limit the cycles; the summary names the rest */
TEST_F(OperatorWindowTest, StartAndStopLimitTheCycles) {
  nlohmann::json r =
      Explain("explain operator op-a --start 10 --stop 19 --json");
  ASSERT_EQ(r["decisions"].size(), 10u) << r.dump();
  for (const auto &d : r["decisions"]) {
    EXPECT_GE(d["cycle"].get<int>(), 10);
    EXPECT_LE(d["cycle"].get<int>(), 19);
  }
  EXPECT_EQ(r["window"]["start"], 10);
  EXPECT_EQ(r["window"]["stop"], 19);
  EXPECT_EQ(r["before_start"]["last_cycle"], 9);
  EXPECT_EQ(r["before_start"]["next"], "explain operator op-a --stop 9 --json");
  EXPECT_EQ(r["later"]["first_cycle"], 20);
  EXPECT_EQ(r["later"]["next"], "explain operator op-a --start 20 --json");
  EXPECT_EQ(r["before_start"]["decisions"].get<int>() +
                r["later"]["decisions"].get<int>() + 10,
            70);
}

/* Test 19: the text form starts with the summary, before the decisions */
TEST_F(OperatorWindowTest, TextStartsWithTheSummary) {
  std::string text = agent->ExecuteCommandLine("explain operator op-a");
  EXPECT_EQ(text.rfind("Operator 'op-a': 70 decisions in cycles ", 0), 0u)
      << text.substr(0, 300);
  size_t next = text.find("Next: explain operator op-a --stop ");
  size_t first = text.find("=== Decision at cycle");
  EXPECT_NE(next, std::string::npos) << text.substr(0, 600);
  EXPECT_LT(next, first) << "the hint comes before the decisions";
  EXPECT_NE(text.find("In the 500 cycles before cycle"), std::string::npos);
  size_t count = 0;
  for (size_t at = text.find("=== Decision at cycle"); at != std::string::npos;
       at = text.find("=== Decision at cycle", at + 1)) {
    count++;
  }
  EXPECT_EQ(count, 50u);

  std::string range =
      agent->ExecuteCommandLine("explain operator op-a --start 10 --stop 19");
  EXPECT_NE(range.find("In cycles 10-19: showing all 10"), std::string::npos)
      << range.substr(0, 600);
  EXPECT_NE(range.find("Show them: explain operator op-a --stop 9"),
            std::string::npos);
  EXPECT_NE(range.find("Show them: explain operator op-a --start 20"),
            std::string::npos);
}

/* Fifteen more candidates make each decision of the counting agent so large
   that fewer than 50 fit into the default size */
class OperatorSizeLimitTest : public OperatorWindowTest {
protected:
  void SetUp() override {
    OperatorExplanationTest::SetUp();
    RunOK("srand 1");
    RunOK("explain track-operator --all");
    for (const char *rule : kCountingRules) {
      RunOK(rule);
    }
    for (int i = 0; i < 15; i++) {
      std::string n = std::to_string(i);
      RunOK(("sp {propose*extra" + n + " (state <s> ^count <c>) --> " +
             "(<s> ^operator <o> + =) (<o> ^name op-extra" + n +
             " ^count <c>)}")
                .c_str());
    }
    RunOK("run 71 -d");
  }
};

TEST_F(OperatorSizeLimitTest, TheDefaultWindowFitsTheSizeLimit) {
  nlohmann::json r = Explain("explain operator op-a --json");
  EXPECT_EQ(r["window"]["max_chars"], 40000);
  EXPECT_EQ(r["window"]["cut_by_size"], true);
  ASSERT_GT(r["decisions"].size(), 1u);
  ASSERT_LT(r["decisions"].size(), 50u);
  size_t used = 0;
  for (const auto &d : r["decisions"]) {
    used += d.dump().size();
  }
  EXPECT_LE(used, 40000u);
  EXPECT_GT(used + r["decisions"][0].dump().size(), 38000u)
      << "as many as fit, not fewer";

  /* the next page has the same limit and continues without a gap */
  std::string next = r["earlier"]["next"];
  EXPECT_EQ(next.find("--last"), std::string::npos) << next;
  nlohmann::json before = Explain(next);
  EXPECT_EQ(before["window"]["cut_by_size"], true);
  EXPECT_EQ(before["decisions"].back()["cycle"].get<int>(),
            r["window"]["first_cycle"].get<int>() - 1);
  EXPECT_EQ(before["later"]["decisions"], r["decisions"].size());

  std::string text = agent->ExecuteCommandLine("explain operator op-a");
  EXPECT_NE(text.find("as many as fit in 40000 characters"), std::string::npos)
      << text.substr(0, 600);
  EXPECT_LT(text.size(), 41000u);
}

TEST_F(OperatorSizeLimitTest, AGivenLastHasNoSizeLimit) {
  nlohmann::json r = Explain("explain operator op-a --last 50 --json");
  EXPECT_EQ(r["decisions"].size(), 50u);
  EXPECT_TRUE(r["window"]["max_chars"].is_null());
  EXPECT_EQ(r["window"]["cut_by_size"], false);
  EXPECT_NE(r["earlier"]["next"].get<std::string>().find("--last 50"),
            std::string::npos)
      << r["earlier"].dump();
}

/* One decision among 400 candidates is larger than the limit by itself */
TEST_F(OperatorExplanationTest, TheMostRecentDecisionIsShownEvenIfTooLarge) {
  RunOK("srand 1");
  RunOK("explain track-operator --all");
  std::string items = "sp {items (state <s> ^superstate nil) --> (<s> ^item";
  for (int i = 0; i < 400; i++) {
    items += " " + std::to_string(i);
  }
  RunOK((items + ")}").c_str());
  RunOK("sp {propose*item (state <s> ^item <i>) --> "
        "(<s> ^operator <o> + =) (<o> ^name op-item ^item <i>)}");
  RunOK("run 3 -d");

  std::string out =
      agent->ExecuteCommandLine("explain operator op-item --json");
  nlohmann::json r = nlohmann::json::parse(out);
  EXPECT_EQ(r["decisions"].size(), 1u);
  EXPECT_GT(r["decisions"][0].dump().size(), 40000u);
  EXPECT_EQ(r["window"]["cut_by_size"], true);
}

/* Test 20: the window's options are checked, and only explain operator takes
 * them */
TEST_F(OperatorExplanationTest, WindowOptionsAreChecked) {
  agent->ExecuteCommandLine("explain operator op-a --last -1");
  EXPECT_FALSE(agent->GetLastCommandLineResult());
  agent->ExecuteCommandLine("explain operator op-a --start 9 --stop 3");
  EXPECT_FALSE(agent->GetLastCommandLineResult());
  agent->ExecuteCommandLine("explain track-operator op-a --last 5");
  EXPECT_FALSE(agent->GetLastCommandLineResult());
  agent->ExecuteCommandLine("explain operator op-a --last 5 --start 1");
  EXPECT_TRUE(agent->GetLastCommandLineResult());
}

} // namespace
