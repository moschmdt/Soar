#include <gtest/gtest.h>

#include "sml_Client.h"

namespace {

/* Covers the `print -e "(id ^attr value)"` pattern matcher in
 * Core/CLI/src/cli_print.cpp: bare "*" is still a wildcard, plain literal
 * tokens still match exactly, and non-wildcard string-constant tokens are
 * now compiled as real regexes instead of failing to resolve to any
 * existing symbol.
 *
 * Patterns here deliberately avoid "|" (vbar quoting): Lexer::get_lexeme_from_string,
 * which print_symbol uses to classify its argument before ever reaching the
 * wme-pattern parser, treats any pair of "|" in the whole argument as
 * Soar's own symbol-quoting syntax and reroutes to production-name lookup
 * instead of pattern matching -- a pre-existing quirk unrelated to this
 * regex change. Every pattern below stays within the lexer's bare
 * constituent characters ($%&*+-/:<=>?_@ plus alnum) so it is classified
 * as a wme pattern. */
class PrintPatternRegexTest : public ::testing::Test {
protected:
  void SetUp() override {
    kernel =
        sml::Kernel::CreateKernelInCurrentThread(true, sml::Kernel::kUseAnyPort);
    ASSERT_NE(kernel, nullptr);

    agent = kernel->CreateAgent("print-pattern-test");
    ASSERT_NE(agent, nullptr);

    sml::Identifier *input_link = agent->GetInputLink();
    ASSERT_NE(input_link, nullptr);

    input_link->CreateStringWME("gtestfo", "v");
    input_link->CreateStringWME("gtestfoo", "v");
    input_link->CreateStringWME("gtestfooo", "v");
    input_link->CreateStringWME("gtestbar", "v");
    input_link->CreateIntWME("gtestnumA", 42);
    input_link->CreateIntWME("gtestnumB", 425);
    agent->Commit();

    /* Input-link WMEs are only staged by Commit(); they aren't spliced into
     * working memory (and thus invisible to `print`) until the agent's next
     * input phase runs. */
    agent->RunSelf(1);
  }

  void TearDown() override {
    if (kernel) {
      kernel->Shutdown();
      delete kernel;
    }
  }

  std::string PrintExact(const char *pattern) {
    std::string cmd = "print -e \"";
    cmd += pattern;
    cmd += "\"";
    std::string result = agent->ExecuteCommandLine(cmd.c_str());
    EXPECT_FALSE(agent->HadError())
        << "Command '" << cmd << "' failed: " << agent->GetLastErrorDescription();
    return result;
  }

  sml::Kernel *kernel = nullptr;
  sml::Agent *agent = nullptr;
};

/* Baseline: the bare "*" wildcard still matches any attribute. */
TEST_F(PrintPatternRegexTest, WildcardStillMatchesAnyAttribute) {
  std::string result = PrintExact("(* ^* v)");
  EXPECT_NE(result.find("gtestfo"), std::string::npos) << result;
  EXPECT_NE(result.find("gtestfoo"), std::string::npos) << result;
  EXPECT_NE(result.find("gtestfooo"), std::string::npos) << result;
  EXPECT_NE(result.find("gtestbar"), std::string::npos) << result;
}

/* A plain literal token with no regex metacharacters still matches only
 * that exact attribute name, not others that share a prefix. */
TEST_F(PrintPatternRegexTest, LiteralTokenMatchesExactly) {
  std::string result = PrintExact("(* ^gtestbar *)");
  EXPECT_NE(result.find("gtestbar"), std::string::npos) << result;
  EXPECT_EQ(result.find("gtestfo"), std::string::npos) << result;
}

/* The actual bug being fixed: previously a pattern like "gtestfoo*" could
 * only ever resolve to zero matches, since it did an exact interned-symbol
 * lookup for the literal text "gtestfoo*" (which never exists as a symbol
 * name). As a real regex, "gtestfoo*" means "gtestfo" followed by zero or
 * more additional "o"s, so it should match "gtestfo"/"gtestfoo"/"gtestfooo"
 * while excluding the unrelated "gtestbar". */
TEST_F(PrintPatternRegexTest, RegexQuantifierMatchesVariableRepeats) {
  std::string result = PrintExact("(* ^gtestfoo* *)");
  EXPECT_NE(result.find("gtestfo"), std::string::npos) << result;
  EXPECT_NE(result.find("gtestfoo"), std::string::npos) << result;
  EXPECT_NE(result.find("gtestfooo"), std::string::npos) << result;
  EXPECT_EQ(result.find("gtestbar"), std::string::npos) << result;
}

/* "+" requires at least one repeat, unlike "*" -- genuine regex semantics
 * that a simple wildcard/glob placeholder could never express. */
TEST_F(PrintPatternRegexTest, RegexPlusRequiresAtLeastOneRepeat) {
  std::string result = PrintExact("(* ^gtestfoo+ *)");
  EXPECT_EQ(result.find("gtestfo v"), std::string::npos) << result;
  EXPECT_NE(result.find("gtestfoo v"), std::string::npos) << result;
  EXPECT_NE(result.find("gtestfooo v"), std::string::npos) << result;
  EXPECT_EQ(result.find("gtestbar"), std::string::npos) << result;
}

/* An invalid regex ("*" with nothing to repeat) should be reported and
 * yield no matches, not crash the agent or the CLI. */
TEST_F(PrintPatternRegexTest, InvalidRegexYieldsNoMatchesWithoutCrashing) {
  std::string result = PrintExact("(* ^*foo *)");
  EXPECT_EQ(result.find("gtestfo"), std::string::npos) << result;
  EXPECT_EQ(result.find("gtestbar"), std::string::npos) << result;

  /* The agent must still be usable afterwards. */
  std::string sanity = PrintExact("(* ^gtestbar *)");
  EXPECT_NE(sanity.find("gtestbar"), std::string::npos) << sanity;
}

/* Numeric constants keep their original exact-match behavior (no regex
 * involved), so a value pattern of "42" must not also match "425". */
TEST_F(PrintPatternRegexTest, IntegerValueStillMatchesExactly) {
  std::string result = PrintExact("(* ^* 42)");
  EXPECT_NE(result.find("gtestnumA"), std::string::npos) << result;
  EXPECT_EQ(result.find("gtestnumB"), std::string::npos) << result;
}

} // namespace
