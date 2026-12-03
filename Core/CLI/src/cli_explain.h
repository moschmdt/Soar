/*
 * cli_explain.h
 *
 *  Created on: Dec 22, 2015
 *      Author: mazzin
 */

#ifndef CLI_EXPLAIN_H_
#define CLI_EXPLAIN_H_

#include "cli_Options.h"
#include "cli_Parser.h"

#include "misc.h"
#include "sml_Events.h"

namespace cli {

class ExplainCommand : public cli::ParserCommand {
public:
  ExplainCommand(cli::CommandLineInterface &cli) : ParserCommand(), cli(cli) {}
  virtual ~ExplainCommand() {}
  virtual const char *GetString() const { return "explain"; }
  virtual const char *GetSyntax() const {
    return "Use 'explain ?' or 'help explain' to learn more about the explain "
           "command.";
  }

  virtual bool Parse(std::vector<std::string> &argv) {
    cli::Options opt;
    OptionsData optionsData[] = {
        {'j', "json", OPTARG_NONE},          {'a', "all", OPTARG_NONE},
        {'d', "datamap", OPTARG_REQUIRED},   {'l', "language", OPTARG_REQUIRED},
        {'t', "threshold", OPTARG_REQUIRED}, {'k', "top-k", OPTARG_REQUIRED},
        {'s', "scope", OPTARG_REQUIRED},     {'w', "wm-only", OPTARG_NONE},
        {'r', "linker", OPTARG_REQUIRED},    {'m', "model", OPTARG_REQUIRED},
        {'n', "last", OPTARG_REQUIRED},      {'b', "start", OPTARG_REQUIRED},
        {'e', "stop", OPTARG_REQUIRED},      {0, 0, OPTARG_NONE}};

    bool json_flag = false;
    bool all_flag = false;
    bool question_option = false;
    bool wm_only = false;
    std::string datamap_file, language, scope = "top", linker = "lexical",
        model_dir;
    double threshold = -1; /* the linker's default */
    int top_k = 0;
    /* explain operator: which recorded decisions to show */
    bool window_option = false;
    int64_t last = -1, start = -1, stop = -1; /* -1: not given */

    for (;;) {
      if (!opt.ProcessOptions(argv, optionsData)) {
        cli.SetError(opt.GetError().c_str());
        return cli.AppendError(GetSyntax());
      }

      if (opt.GetOption() == -1) {
        break;
      }

      switch (opt.GetOption()) {
      case 'j':
        json_flag = true;
        break;
      case 'a':
        all_flag = true;
        break;
      case 'd':
        datamap_file = opt.GetOptionArgument();
        question_option = true;
        break;
      case 'l':
        language = opt.GetOptionArgument();
        question_option = true;
        break;
      case 't':
        if (!from_string(threshold, opt.GetOptionArgument()) || threshold < 0 ||
            threshold > 1) {
          return cli.SetError("--threshold needs a number between 0 and 1.");
        }
        question_option = true;
        break;
      case 'k':
        if (!from_string(top_k, opt.GetOptionArgument()) || top_k < 1) {
          return cli.SetError("--top-k needs a positive integer.");
        }
        question_option = true;
        break;
      case 'w':
        wm_only = true;
        question_option = true;
        break;
      case 'r':
        linker = opt.GetOptionArgument();
        if (linker != "lexical" && linker != "embedding") {
          return cli.SetError("--linker is either 'lexical' or 'embedding'.");
        }
        question_option = true;
        break;
      case 'm':
        model_dir = opt.GetOptionArgument();
        question_option = true;
        break;
      case 's':
        scope = opt.GetOptionArgument();
        if (scope != "top" && scope != "all") {
          return cli.SetError("--scope is either 'top' or 'all'.");
        }
        question_option = true;
        break;
      case 'n':
        if (!from_string(last, opt.GetOptionArgument()) || last < 0) {
          return cli.SetError("--last needs the number of recent decisions to "
                              "show, 0 for all.");
        }
        window_option = true;
        break;
      case 'b':
        if (!from_string(start, opt.GetOptionArgument()) || start < 0) {
          return cli.SetError("--start needs a decision cycle (0 or more).");
        }
        window_option = true;
        break;
      case 'e':
        if (!from_string(stop, opt.GetOptionArgument()) || stop < 0) {
          return cli.SetError("--stop needs a decision cycle (0 or more).");
        }
        window_option = true;
        break;
      }
    }
    if (start >= 0 && stop >= 0 && start > stop) {
      return cli.SetError("--start must not be after --stop.");
    }

    std::string arg, arg2;
    size_t start_arg_position = opt.GetArgument() - opt.GetNonOptionArguments();
    size_t num_args = argv.size() - start_arg_position;
    if (num_args > 0) {
      arg = argv[start_arg_position];
    }

    /* explain question <words ...>: the remaining words are the question */
    if (num_args > 0 && arg == "question") {
      std::string question;
      for (size_t i = start_arg_position + 1; i < argv.size(); i++) {
        question += (question.empty() ? "" : " ") + argv[i];
      }
      if (question.empty()) {
        return cli.SetError(
            "Please give the question. Usage: explain question [--json] "
            "[--datamap <file>] [--language en|de] [--threshold <x>] "
            "[--top-k <n>] [--scope top|all] [--wm-only] "
            "[--linker lexical|embedding] [--model <dir>] <question>");
      }
      return cli.DoExplainQuestion(question, datamap_file, language, threshold,
                                   top_k, scope == "all", wm_only, linker,
                                   model_dir, json_flag);
    }
    if (question_option) {
      return cli.SetError("Options --datamap, --language, --threshold, "
                          "--top-k, --scope, --wm-only, --linker and --model "
                          "are only valid with 'explain question'.");
    }

    if (num_args > 1) {
      arg2 = argv[start_arg_position + 1];
    }
    if (num_args > 2) {
      return cli.SetError("Too many arguments for the 'explain' command.");
    }

    /* explain operator <name>, with a window: --last, --start, --stop */
    if (window_option && (num_args == 0 || arg != "operator")) {
      return cli.SetError("Options --last, --start and --stop are only valid "
                          "with 'explain operator'.");
    }
    if (num_args == 2 && arg == "operator") {
      return cli.DoExplainOperator(arg2, json_flag, last, start, stop);
    }

    if (all_flag) {
      if (num_args == 0 || arg != "track-operator") {
        return cli.SetError(
            "Option -a|--all is only valid with 'explain track-operator'.");
      }
      if (num_args > 1) {
        return cli.SetError(
            "Use either an operator name or -a|--all, not both.");
      }
      arg2 = "all";
      num_args = 2;
    }

    if (num_args == 1) {
      return cli.DoExplain(&arg, nullptr, json_flag);
    }
    if (num_args == 2) {
      return cli.DoExplain(&arg, &arg2, json_flag);
    }

    // case: nothing = full configuration information
    return cli.DoExplain();
  }

private:
  cli::CommandLineInterface &cli;

  ExplainCommand &operator=(const ExplainCommand &);
};
} // namespace cli

#endif /* CLI_EXPLAIN_H_ */
