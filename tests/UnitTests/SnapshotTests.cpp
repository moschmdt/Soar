#include <gtest/gtest.h>

#include "sml_Client.h"

#include <filesystem>
#include <fstream>
#include <memory>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;

const char *kCounterAgent = R"(
sp {propose*init
   (state <s> ^superstate nil -^count)
-->
   (<s> ^operator <o> +)
   (<o> ^name init)}

sp {apply*init
   (state <s> ^operator.name init)
-->
   (<s> ^count 0 ^things <t>)
   (<t> ^a 1 ^b 2)}

sp {propose*inc
   (state <s> ^count {<c> < 20})
-->
   (<s> ^operator <o> + =)
   (<o> ^name inc ^from <c>)}

sp {apply*inc
   (state <s> ^operator <o> ^count <c>)
   (<o> ^name inc)
-->
   (<s> ^count <c> - ^count (+ <c> 1))}

sp {elaborate*double
   (state <s> ^count <c>)
-->
   (<s> ^double (* <c> 2) ^info <i>)
   (<i> ^doubled (* <c> 2) ^label |a string|)}

sp {elaborate*things
   (state <s> ^things <t> ^count <c>)
   (<t> ^a <a>)
-->
   (<t> ^sum (+ <a> <c>))}
)";

/* Operators are picked at random, so this also checks that the random number generator is restored */
const char *kRandomAgent = R"(
sp {init
   (state <s> ^superstate nil -^started)
-->
   (<s> ^operator <o> +)
   (<o> ^name init)}

sp {apply*init
   (state <s> ^operator.name init)
-->
   (<s> ^started yes ^pos 0 ^visited <v>)
   (<v> ^count 0)}

sp {propose*left
   (state <s> ^pos <p> ^started yes)
-->
   (<s> ^operator <o> + =)
   (<o> ^name step ^dir left ^from <p>)}

sp {propose*right
   (state <s> ^pos <p> ^started yes)
-->
   (<s> ^operator <o> + =)
   (<o> ^name step ^dir right ^from <p>)}

sp {apply*left
   (state <s> ^operator <o> ^pos <p> ^visited <v>)
   (<v> ^count <c>)
   (<o> ^name step ^dir left)
-->
   (<s> ^pos <p> - ^pos (- <p> 1))
   (<v> ^count <c> - ^count (+ <c> 1) ^last left)}

sp {apply*right
   (state <s> ^operator <o> ^pos <p> ^visited <v>)
   (<v> ^count <c>)
   (<o> ^name step ^dir right)
-->
   (<s> ^pos <p> - ^pos (+ <p> 1))
   (<v> ^count <c> - ^count (+ <c> 1) ^last right)}
)";

/* Two operators compete in every decision */
const char *kChoiceAgent = R"(
sp {propose*init
   (state <s> ^superstate nil -^count)
-->
   (<s> ^operator <o> +)
   (<o> ^name init)}

sp {apply*init
   (state <s> ^operator.name init)
-->
   (<s> ^count 10)}

sp {propose*inc
   (state <s> ^count <c>)
-->
   (<s> ^operator <o> + =)
   (<o> ^name adjust ^delta 1)}

sp {propose*dec
   (state <s> ^count <c>)
-->
   (<s> ^operator <o> + =)
   (<o> ^name adjust ^delta -1)}

sp {apply*adjust
   (state <s> ^operator <o> ^count <c>)
   (<o> ^name adjust ^delta <d>)
-->
   (<s> ^count <c> - ^count (+ <c> <d>))}
)";

/* Two equal proposals end in a tie impasse. The substate returns a result, which creates a justification. */
const char *kTieAgent = R"(
sp {propose*init
   (state <s> ^superstate nil -^count)
-->
   (<s> ^operator <o> +)
   (<o> ^name init)}

sp {apply*init
   (state <s> ^operator.name init)
-->
   (<s> ^count 0)}

sp {propose*a
   (state <s> ^count {<c> < 4})
-->
   (<s> ^operator <o> +)
   (<o> ^name a)}

sp {propose*b
   (state <s> ^count {<c> < 4})
-->
   (<s> ^operator <o> +)
   (<o> ^name b)}

sp {apply*count
   (state <s> ^operator <o> ^count <c>)
   (<o> ^name {<n> << a b >>})
-->
   (<s> ^count <c> - ^count (+ <c> 1))}

sp {tie*elaborate
   (state <s> ^impasse tie ^superstate <ss>)
   (<ss> ^count <c>)
-->
   (<s> ^seen-count <c>)}

sp {tie*resolve
   (state <s> ^impasse tie ^superstate <ss> ^item <i>)
   (<i> ^name a)
-->
   (<ss> ^operator <i> >)}
)";

/* Soar-RL: operators get numeric preferences from rules whose values are learned from the reward link */
const char *kRlAgent = R"(
rl --set learning on
rl --set discount-rate 0.9
rl --set learning-rate 0.3
decide indifferent-selection --epsilon-greedy
decide indifferent-selection --epsilon 0.3
decide srand 11

sp {propose*init
   (state <s> ^superstate nil -^count)
-->
   (<s> ^operator <o> +)
   (<o> ^name init)}

sp {apply*init
   (state <s> ^operator.name init)
-->
   (<s> ^count 0)}

sp {propose*left
   (state <s> ^count {<c> < 40})
-->
   (<s> ^operator <o> +)
   (<o> ^name left)}

sp {propose*right
   (state <s> ^count {<c> < 40})
-->
   (<s> ^operator <o> +)
   (<o> ^name right)}

sp {rl*left
   (state <s> ^operator <o> +)
   (<o> ^name left)
-->
   (<s> ^operator <o> = 0.0)}

sp {rl*right
   (state <s> ^operator <o> +)
   (<o> ^name right)
-->
   (<s> ^operator <o> = 0.0)}

sp {apply*step
   (state <s> ^operator <o> ^count <c>)
   (<o> ^name {<n> << left right >>})
-->
   (<s> ^count <c> - ^count (+ <c> 1))}

sp {reward*left
   (state <s> ^operator.name left ^reward-link <r>)
-->
   (<r> ^reward <rew>)
   (<rew> ^value 1)}

sp {reward*right
   (state <s> ^operator.name right ^reward-link <r>)
-->
   (<r> ^reward <rew>)
   (<rew> ^value -1)}
)";

/* Asks semantic memory for an object and, once episodes exist, episodic memory for the first one */
const char *kMemoryAgent = R"(
sp {ask*smem
   (state <s> ^smem.command <c>)
-->
   (<c> ^query <q>)
   (<q> ^name alice)}

sp {ask*epmem
   (state <s> ^epmem.present-id {<t> > 3} ^epmem.command <c>)
-->
   (<c> ^retrieve 2)}

sp {propose*count
   (state <s> ^superstate nil)
-->
   (<s> ^operator <o> +)
   (<o> ^name tick)}
)";

/* Reads the input link and answers on the output link */
const char *kIoAgent = R"(
sp {read*input
   (state <s> ^io.input-link <in>)
   (<in> ^x <x> ^box <b>)
   (<b> ^size <sz>)
-->
   (<s> ^seen-x <x> ^box-size <sz>)}

sp {propose*go
   (state <s> ^seen-x <x> -^done)
-->
   (<s> ^operator <o> +)
   (<o> ^name go)}

sp {apply*go
   (state <s> ^operator.name go ^io.output-link <out>)
-->
   (<s> ^done true)
   (<out> ^command <c>)
   (<c> ^name move ^dist 3)}
)";

class Session {
public:
  Session() {
    kernel = sml::Kernel::CreateKernelInCurrentThread(
        true, sml::Kernel::kUseAnyPort);
    EXPECT_NE(kernel, nullptr);
    agent = kernel->CreateAgent("snapshot-test");
    EXPECT_NE(agent, nullptr);
  }

  ~Session() {
    if (kernel) {
      kernel->Shutdown();
      delete kernel;
    }
  }

  /* Runs a command and returns its result. Errors are reported through ok(). */
  std::string run(const std::string &command) {
    std::string result = agent->ExecuteCommandLine(command.c_str());
    last_ok = agent->GetLastCommandLineResult();
    last_error = last_ok ? std::string() : result;
    return result;
  }

  bool ok() const { return last_ok; }

  /* Loads rules given as text */
  void source(const std::string &rules) {
    static int counter = 0;
    const fs::path file = fs::temp_directory_path() /
                          ("soar-snapshot-rules-" + std::to_string(++counter) + ".soar");
    {
      std::ofstream out(file);
      out << rules;
    }
    run("source " + file.string());
    EXPECT_TRUE(ok()) << last_error;
    std::error_code ec;
    fs::remove(file, ec);
  }

  /* All wmes of the top state's tree with their timetags, one per line */
  std::string wm_dump() {
    return run("print --depth 20 --internal S1");
  }

  sml::Kernel *kernel = nullptr;
  sml::Agent *agent = nullptr;
  bool last_ok = true;
  std::string last_error;

};

/* Sorted set of "(timetag: id ^attr value)" lines so two dumps can be compared */
std::set<std::string> wmes_of(const std::string &dump) {
  std::set<std::string> wmes;
  std::regex wme_regex(R"(\((\d+): (\w+) \^(\S+) ([^)]*)\))");
  for (std::sregex_iterator it(dump.begin(), dump.end(), wme_regex), end;
       it != end; ++it) {
    wmes.insert(it->str());
  }
  return wmes;
}

class SnapshotTest : public ::testing::Test {
protected:
  void SetUp() override {
    directory = fs::temp_directory_path() /
                ("soar-snapshot-test-" +
                 std::string(::testing::UnitTest::GetInstance()
                                 ->current_test_info()
                                 ->name()));
    fs::remove_all(directory);
    fs::create_directories(directory);
  }

  void TearDown() override {
    std::error_code ec;
    fs::remove_all(directory, ec);
  }

  std::string path(const std::string &name) const {
    return (directory / name).string();
  }

  /* Runs the rules for 'phases' phases and saves a snapshot */
  void save_after(const char *rules, int phases, const std::string &name) {
    Session s;
    s.source(rules);
    s.run("run " + std::to_string(phases) + " -p");
    s.run("snapshot save " + path(name));
    ASSERT_TRUE(s.ok()) << s.last_error;
  }

  fs::path directory;
};

TEST_F(SnapshotTest, RestoredWorkingMemoryKeepsIdentifiersAndTimetags) {
  std::set<std::string> expected;
  {
    Session s;
    s.source(kCounterAgent);
    s.run("run 7 -d");
    expected = wmes_of(s.wm_dump());
    s.run("snapshot save " + path("snap"));
    ASSERT_TRUE(s.ok()) << s.last_error;
  }
  ASSERT_GT(expected.size(), 20u);

  Session loaded;
  loaded.run("snapshot load " + path("snap"));
  ASSERT_TRUE(loaded.ok()) << loaded.last_error;
  EXPECT_EQ(wmes_of(loaded.wm_dump()), expected);
}

/* Every phase boundary has to be restorable, whether a decision, retractions or assertions are pending or not */
/* The datamap a client stored travels with the snapshot, as it was given; without one the agent keeps its own */
TEST_F(SnapshotTest, TheStoredDatamapIsRestored) {
  const std::string datamap = R"({"datamap": {"rootId": "0", "vertices": []}, "version": "6", "layout": []})";
  {
    Session s;
    s.source(kCounterAgent);
    ASSERT_TRUE(s.agent->SetDatamap(datamap.c_str()));
    s.run("snapshot save " + path("with"));
    ASSERT_TRUE(s.ok()) << s.last_error;
  }
  EXPECT_TRUE(fs::exists(directory / "with" / "datamap.vsa.json"));
  save_after(kCounterAgent, 3, "without");
  EXPECT_FALSE(fs::exists(directory / "without" / "datamap.vsa.json"));

  {  /* one kernel at a time: Soar_Instance is shared */
    Session loaded;
    loaded.run("snapshot load " + path("with"));
    ASSERT_TRUE(loaded.ok()) << loaded.last_error;
    EXPECT_EQ(std::string(loaded.agent->GetDatamap()), datamap);
  }
  Session other;
  ASSERT_TRUE(other.agent->SetDatamap(datamap.c_str()));
  other.run("snapshot load " + path("without"));
  ASSERT_TRUE(other.ok()) << other.last_error;
  EXPECT_EQ(std::string(other.agent->GetDatamap()), datamap);
}

TEST_F(SnapshotTest, RestoredAgentContinuesExactlyLikeTheOriginal) {
  for (int phases = 1; phases <= 16; phases++) {
    const std::string name = "snap" + std::to_string(phases);
    std::vector<std::set<std::string>> original;
    {
      Session s;
      s.source(kCounterAgent);
      s.run("run " + std::to_string(phases) + " -p");
      s.run("snapshot save " + path(name));
      ASSERT_TRUE(s.ok()) << "phase " << phases << ": " << s.last_error;
      for (int i = 0; i < 6; i++) {
        s.run("run 1 -p");
        original.push_back(wmes_of(s.wm_dump()));
      }
    }

    Session loaded;
    loaded.run("snapshot load " + path(name));
    ASSERT_TRUE(loaded.ok()) << "phase " << phases << ": " << loaded.last_error;
    for (int i = 0; i < 6; i++) {
      loaded.run("run 1 -p");
      EXPECT_EQ(wmes_of(loaded.wm_dump()), original[i])
          << "diverged " << (i + 1) << " phases after restoring a snapshot taken after phase " << phases;
    }
  }
}

TEST_F(SnapshotTest, RandomNumberGeneratorStateIsRestored) {
  for (int decisions = 1; decisions <= 5; decisions++) {
    const std::string name = "random" + std::to_string(decisions);
    std::vector<std::set<std::string>> original;
    {
      Session s;
      s.source(kRandomAgent);
      s.run("srand 7");
      s.run("run " + std::to_string(decisions) + " -d");
      s.run("snapshot save " + path(name));
      ASSERT_TRUE(s.ok()) << s.last_error;
      for (int i = 0; i < 6; i++) {
        s.run("run 1 -d");
        original.push_back(wmes_of(s.wm_dump()));
      }
    }
    Session loaded;
    loaded.run("snapshot load " + path(name));
    ASSERT_TRUE(loaded.ok()) << loaded.last_error;
    for (int i = 0; i < 6; i++) {
      loaded.run("run 1 -d");
      EXPECT_EQ(wmes_of(loaded.wm_dump()), original[i])
          << "decision " << (i + 1) << " after loading a snapshot of decision " << decisions;
    }
  }
}

TEST_F(SnapshotTest, RulesAreNotFiredAgainForMatchesThatAlreadyFired) {
  /* After the decision phase the apply rules are still pending, every other match has fired already */
  auto production_firings = [](Session &s) {
    std::string stats = s.run("stats");
    std::smatch m;
    EXPECT_TRUE(std::regex_search(stats, m, std::regex(R"((\d+) production firings)")));
    return std::stoull(m[1]);
  };

  for (int phases : {4, 9, 14}) {
    const std::string name = "snap" + std::to_string(phases);
    std::string expected_next_phase;
    uint64_t firings_at_snapshot = 0;
    {
      Session s;
      s.source(kCounterAgent);
      s.run("run " + std::to_string(phases) + " -p");
      s.run("snapshot save " + path(name));
      ASSERT_TRUE(s.ok()) << s.last_error;
      firings_at_snapshot = production_firings(s);
      expected_next_phase = s.run("run 1 -p");
    }

    Session loaded;
    loaded.run("snapshot load " + path(name));
    ASSERT_TRUE(loaded.ok()) << loaded.last_error;
    EXPECT_EQ(production_firings(loaded), firings_at_snapshot);
    /* the next phase fires exactly the rules it fired in the original agent */
    EXPECT_EQ(loaded.run("run 1 -p"), expected_next_phase) << "after phase " << phases;
  }
}

TEST_F(SnapshotTest, InputAndOutputLinkSurviveAndClientCanResynchronize) {
  std::set<std::string> expected;
  {
    Session s;
    s.source(kIoAgent);
    sml::Identifier *input = s.agent->GetInputLink();
    ASSERT_NE(input, nullptr);
    input->CreateIntWME("x", 5);
    sml::Identifier *box = input->CreateIdWME("box");
    box->CreateIntWME("size", 42);
    ASSERT_TRUE(s.agent->Commit());
    s.run("run 1 -d");
    s.run("run 3 -p");
    ASSERT_GE(s.agent->GetNumberCommands(), 1);
    expected = wmes_of(s.wm_dump());
    s.run("snapshot save " + path("snap"));
    ASSERT_TRUE(s.ok()) << s.last_error;
  }

  Session loaded;
  loaded.run("snapshot load " + path("snap"));
  ASSERT_TRUE(loaded.ok()) << loaded.last_error;
  EXPECT_EQ(wmes_of(loaded.wm_dump()), expected);

  /* A client that connects afterwards reads the restored links */
  ASSERT_TRUE(loaded.agent->SynchronizeInputLink());
  sml::Identifier *input = loaded.agent->GetInputLink();
  ASSERT_NE(input, nullptr);
  EXPECT_EQ(std::string(input->GetParameterValue("x")), "5");
  sml::WMElement *box = input->FindByAttribute("box", 0);
  ASSERT_NE(box, nullptr);
  ASSERT_TRUE(box->IsIdentifier());
  EXPECT_EQ(std::string(box->ConvertToIdentifier()->GetParameterValue("size")), "42");

  /* and can keep modifying it */
  sml::WMElement *x = input->FindByAttribute("x", 0);
  ASSERT_NE(x, nullptr);
  ASSERT_NE(x->ConvertToIntElement(), nullptr);
  loaded.agent->Update(x->ConvertToIntElement(), 6);
  ASSERT_TRUE(loaded.agent->Commit());
  /* the snapshot was taken after an input phase, so the change is picked up in the next decision cycle */
  loaded.run("run 2 -d");
  const std::string after = loaded.wm_dump();
  EXPECT_NE(after.find("^x 6"), std::string::npos) << after;
}

TEST_F(SnapshotTest, SemanticAndEpisodicMemoryAreRestored) {
  {
    Session s;
    s.source(kCounterAgent);
    s.run("smem --enable");
    s.run("smem --add { (<a> ^name alice ^age 5) (<b> ^name bob ^friend <a>) }");
    s.run("epmem --enable");
    s.run("run 6 -d");
    s.run("snapshot save " + path("snap"));
    ASSERT_TRUE(s.ok()) << s.last_error;
  }
  Session loaded;
  loaded.run("snapshot load " + path("snap"));
  ASSERT_TRUE(loaded.ok()) << loaded.last_error;

  std::string query = loaded.run("smem --query { (<q> ^name alice) }");
  EXPECT_NE(query.find("^age 5"), std::string::npos) << query;

  std::string epmem = loaded.run("epmem --stats");
  EXPECT_NE(epmem.find("Time:"), std::string::npos);
  std::smatch m;
  ASSERT_TRUE(std::regex_search(epmem, m, std::regex(R"(Time:\s+(\d+))")));
  EXPECT_GE(std::stoi(m[1]), 6);
}

/* Results of retrievals stay in working memory until the next command: long-term identifiers, the
 * architectural instantiations that created them and the lists the architecture clears them with */
TEST_F(SnapshotTest, RetrievalResultsInWorkingMemoryAreRestored) {
  auto state = [](Session &s) {
    s.run("run 1 -p");
    /* the memory usage of sqlite depends on the process, everything else has to match */
    std::string text = s.wm_dump() + s.run("smem --stats") + s.run("epmem --stats");
    return std::regex_replace(text, std::regex(R"(Memory (Usage|Highwater):[^\n]*\n)"), "");
  };
  bool saw_lti = false;
  bool saw_episode = false;
  int saved = 0;
  for (int phases = 1; phases <= 30; phases++) {
    const std::string name = "mem" + std::to_string(phases);
    std::vector<std::string> original;
    {
      Session s;
      s.run("smem --enable");
      s.run("smem --add { (<a> ^name alice ^age 5 ^friend <b>) (<b> ^name bob) }");
      s.run("epmem --enable");
      s.source(kMemoryAgent);
      s.run("run " + std::to_string(phases) + " -p");
      s.run("snapshot save " + path(name));
      if (!s.ok()) {
        ASSERT_NE(s.last_error.find("middle of a phase"), std::string::npos) << "phase " << phases << ": " << s.last_error;
        continue;
      }
      saved++;
      for (int i = 0; i < 6; i++) {
        original.push_back(state(s));
        saw_lti |= original.back().find("^retrieved") != std::string::npos;
        saw_episode |= original.back().find("^retrieved") != std::string::npos &&
                       original.back().find("memory-id") != std::string::npos;
      }
    }
    Session loaded;
    loaded.run("snapshot load " + path(name));
    ASSERT_TRUE(loaded.ok()) << "phase " << phases << ": " << loaded.last_error;
    for (int i = 0; i < 6; i++) {
      EXPECT_EQ(state(loaded), original[i]) << "diverged " << (i + 1) << " phases after a snapshot taken after phase " << phases;
    }
  }
  EXPECT_GT(saved, 15);
  EXPECT_TRUE(saw_lti) << "no long-term identifier was ever in working memory";
  EXPECT_TRUE(saw_episode) << "no episode was ever retrieved";
}

TEST_F(SnapshotTest, SettingsAreRestored) {
  {
    Session s;
    s.source(kCounterAgent);
    s.run("soar max-elaborations 77");
    s.run("chunk max-chunks 12");
    s.run("rl --set discount-rate 0.5");
    s.run("snapshot save " + path("snap"));
    ASSERT_TRUE(s.ok()) << s.last_error;
  }
  Session loaded;
  loaded.run("snapshot load " + path("snap"));
  ASSERT_TRUE(loaded.ok()) << loaded.last_error;
  EXPECT_NE(loaded.run("soar max-elaborations").find("77"), std::string::npos);
  EXPECT_NE(loaded.run("chunk max-chunks").find("12"), std::string::npos);
  EXPECT_NE(loaded.run("rl --get discount-rate").find("0.5"), std::string::npos);
}

TEST_F(SnapshotTest, IndifferentSelectionAndOperatorExplanationAreRestored) {
  std::string explanation, selection, numeric_mode;
  {
    Session s;
    s.source(kChoiceAgent);
    s.run("decide indifferent-selection --epsilon-greedy");
    s.run("decide numeric-indifferent-mode --avg");
    s.run("explain track-operator adjust");
    s.run("run 5 -d");
    explanation = s.run("explain operator adjust");
    selection = s.run("decide indifferent-selection");
    numeric_mode = s.run("decide numeric-indifferent-mode");
    ASSERT_NE(explanation.find("Decision at cycle"), std::string::npos) << explanation;
    s.run("snapshot save " + path("snap"));
    ASSERT_TRUE(s.ok()) << s.last_error;
  }
  Session loaded;
  loaded.run("snapshot load " + path("snap"));
  ASSERT_TRUE(loaded.ok()) << loaded.last_error;
  EXPECT_EQ(loaded.run("explain operator adjust"), explanation);
  EXPECT_EQ(loaded.run("decide indifferent-selection"), selection);
  EXPECT_EQ(loaded.run("decide numeric-indifferent-mode"), numeric_mode);
  EXPECT_NE(loaded.run("explain track-operator").find("adjust"), std::string::npos);
}

TEST_F(SnapshotTest, ReinforcementLearningContinuesWithTheSameValues) {
  auto rl_state = [](Session &s) {
    s.run("run 1 -p");
    return s.run("print --rl") + s.run("rl --stats") + s.wm_dump();
  };
  for (int phases : {5, 12, 23}) {
    const std::string name = "rl" + std::to_string(phases);
    std::vector<std::string> original;
    {
      Session s;
      s.source(kRlAgent);
      s.run("run " + std::to_string(phases) + " -p");
      s.run("snapshot save " + path(name));
      ASSERT_TRUE(s.ok()) << s.last_error;
      for (int i = 0; i < 8; i++) {
        original.push_back(rl_state(s));
      }
    }
    ASSERT_NE(original.back().find("rl*left"), std::string::npos);

    Session loaded;
    loaded.run("snapshot load " + path(name));
    ASSERT_TRUE(loaded.ok()) << loaded.last_error;
    for (int i = 0; i < 8; i++) {
      EXPECT_EQ(rl_state(loaded), original[i])
          << "phase " << (i + 1) << " after loading a snapshot of phase " << phases;
    }
  }
}

TEST_F(SnapshotTest, HaltedAgentStaysHalted) {
  std::string next_run;
  {
    Session s;
    s.source("sp {hello (state <s> ^type state) --> (write |Hello|) (halt)}");
    s.run("run 3 -p");
    s.run("snapshot save " + path("snap"));
    ASSERT_TRUE(s.ok()) << s.last_error;
    next_run = s.run("run 1 -p");
    EXPECT_NE(next_run.find("halted"), std::string::npos) << next_run;
  }
  Session loaded;
  loaded.run("snapshot load " + path("snap"));
  ASSERT_TRUE(loaded.ok()) << loaded.last_error;
  EXPECT_EQ(loaded.run("run 1 -p"), next_run);
}

TEST_F(SnapshotTest, LoadingIntoAnAgentThatHasRunIsRefused) {
  save_after(kCounterAgent, 5, "snap");
  Session s;
  s.source(kCounterAgent);
  s.run("run 2 -d");
  s.run("snapshot load " + path("snap"));
  EXPECT_FALSE(s.ok());
  EXPECT_NE(s.last_error.find("new agent"), std::string::npos) << s.last_error;
}

TEST_F(SnapshotTest, LoadingIntoAnAgentWithRulesIsRefused) {
  save_after(kCounterAgent, 5, "snap");
  Session s;
  s.source("sp {x (state <s> ^a b) --> (<s> ^c d)}");
  s.run("snapshot load " + path("snap"));
  EXPECT_FALSE(s.ok());
  EXPECT_NE(s.last_error.find("productions"), std::string::npos) << s.last_error;
}

/* Everything below the top state: the goal stack, the instantiations of substates (also those that are
 * gone, the chunker backtraces through them) and the justification the result creates */
TEST_F(SnapshotTest, SubstatesAndJustificationsAreRestored) {
  auto state = [](Session &s) {
    s.run("run 1 -p");
    std::string all;
    for (const char *id : {"s1", "s2", "s3"}) {
      all += s.run(std::string("print --depth 12 --internal ") + id);
    }
    return all + s.run("print --justifications");
  };
  bool saw_substate = false;
  bool saw_justification = false;
  int saved = 0;
  for (int phases = 1; phases <= 40; phases++) {
    const std::string name = "sub" + std::to_string(phases);
    std::vector<std::string> original;
    {
      Session s;
      s.source(kTieAgent);
      s.run("chunk never");
      s.run("decide srand 3");
      s.run("run " + std::to_string(phases) + " -p");
      s.run("snapshot save " + path(name));
      if (!s.ok()) {
        /* right after a state was removed its instantiations wait to be retracted, not saved yet */
        ASSERT_NE(s.last_error.find("nil-goal-retractions"), std::string::npos) << "phase " << phases << ": " << s.last_error;
        continue;
      }
      saved++;
      for (int i = 0; i < 6; i++) {
        original.push_back(state(s));
        saw_substate |= original.back().find("S2 ^superstate S1") != std::string::npos;
        saw_justification |= original.back().find("justify") != std::string::npos;
      }
    }
    Session loaded;
    loaded.run("snapshot load " + path(name));
    ASSERT_TRUE(loaded.ok()) << "phase " << phases << ": " << loaded.last_error;
    for (int i = 0; i < 6; i++) {
      EXPECT_EQ(state(loaded), original[i])
          << "diverged " << (i + 1) << " phases after a snapshot taken after phase " << phases;
    }
  }
  EXPECT_GT(saved, 25);
  EXPECT_TRUE(saw_substate) << "the test agent never created a substate";
  EXPECT_TRUE(saw_justification) << "the test agent never created a justification";
}

TEST_F(SnapshotTest, SubstatesWithChunkingAreRefusedAndLeaveNothingBehind) {
  bool refused = false;
  for (int phases = 1; phases <= 30 && !refused; phases++) {
    Session s;
    s.source(kTieAgent);
    s.run("chunk always");
    s.run("run " + std::to_string(phases) + " -p");
    s.run("snapshot save " + path("snap"));
    if (!s.ok() && s.last_error.find("Chunking is enabled") != std::string::npos) {
      refused = true;
      EXPECT_FALSE(fs::exists(path("snap")));
    } else if (s.ok()) {
      fs::remove_all(path("snap"));
    }
  }
  EXPECT_TRUE(refused);
}

TEST_F(SnapshotTest, SubstatesWithChunkingCanBeSavedWithoutChunkerState) {
  int phases = 1;
  std::string plain_error;
  for (; phases <= 30; phases++) {
    Session s;
    s.source(kTieAgent);
    s.run("chunk always");
    s.run("run " + std::to_string(phases) + " -p");
    s.run("snapshot save " + path("probe"));
    if (!s.ok()) {
      plain_error = s.last_error;
      break;
    }
    fs::remove_all(path("probe"));
  }
  ASSERT_LE(phases, 30) << "the agent never had a substate while chunking";
  EXPECT_NE(plain_error.find("--without-chunker-state"), std::string::npos) << plain_error;

  std::string expected;
  {
    Session s;
    s.source(kTieAgent);
    s.run("chunk always");
    s.run("run " + std::to_string(phases) + " -p");
    s.run("snapshot save " + path("snap") + " --without-chunker-state");
    ASSERT_TRUE(s.ok()) << s.last_error;
    s.run("chunk never");
    for (int i = 0; i < 8; i++) {
      s.run("run 1 -p");
    }
    expected = s.wm_dump();
  }
  Session loaded;
  std::string message = loaded.run("snapshot load " + path("snap"));
  ASSERT_TRUE(loaded.ok()) << loaded.last_error;
  EXPECT_NE(message.find("chunking was on"), std::string::npos) << message;
  EXPECT_NE(loaded.run("chunk").find("never"), std::string::npos);
  for (int i = 0; i < 8; i++) {
    loaded.run("run 1 -p");
  }
  EXPECT_EQ(loaded.wm_dump(), expected);
}

TEST_F(SnapshotTest, SavingOverAnExistingSnapshotIsRefused) {
  save_after(kCounterAgent, 5, "snap");
  Session s;
  s.source(kCounterAgent);
  s.run("snapshot save " + path("snap"));
  EXPECT_FALSE(s.ok());
}

TEST_F(SnapshotTest, LoadingFromAMissingDirectoryFails) {
  Session s;
  s.run("snapshot load " + path("does-not-exist"));
  EXPECT_FALSE(s.ok());
}

TEST_F(SnapshotTest, InfoPrintsTheManifest) {
  save_after(kCounterAgent, 5, "snap");
  Session s;
  std::string info = s.run("snapshot info " + path("snap"));
  EXPECT_TRUE(s.ok());
  EXPECT_NE(info.find("soar-snapshot"), std::string::npos);
  EXPECT_NE(info.find("working_memory"), std::string::npos);
}

TEST_F(SnapshotTest, FileBasedSemanticMemoryNeedsANewPath) {
  const std::string original_db = path("original.sqlite");
  {
    Session s;
    s.run("smem --set database file");
    s.run("smem --set path " + original_db);
    s.run("smem --enable");
    s.run("smem --add { (<a> ^name carol) }");
    s.run("snapshot save " + path("snap"));
    ASSERT_TRUE(s.ok()) << s.last_error;
  }
  {
    Session s;
    s.run("snapshot load " + path("snap"));
    EXPECT_FALSE(s.ok()) << "must not overwrite the original database";
  }
  Session s;
  s.run("snapshot load " + path("snap") + " --smem-path " + path("copy.sqlite"));
  ASSERT_TRUE(s.ok()) << s.last_error;
  EXPECT_NE(s.run("smem --query { (<q> ^name carol) }").find("carol"), std::string::npos);
  EXPECT_TRUE(fs::exists(path("copy.sqlite")));
}

} // namespace
