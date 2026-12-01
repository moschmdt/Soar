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
    OptionsData optionsData[] = {{'j', "json", OPTARG_NONE},
                                 {'a', "all", OPTARG_NONE},
                                 {'d', "datamap", OPTARG_REQUIRED},
                                 {'l', "language", OPTARG_REQUIRED},
                                 {'t', "threshold", OPTARG_REQUIRED},
                                 {'k', "top-k", OPTARG_REQUIRED},
                                 {'s', "scope", OPTARG_REQUIRED},
                                 {'w', "wm-only", OPTARG_NONE},
                                 {'r', "linker", OPTARG_REQUIRED},
                                 {'m', "model", OPTARG_REQUIRED},
                                 {'n', "span", OPTARG_REQUIRED},
                                 {'i', "links", OPTARG_REQUIRED},
                                 {'o', "documents", OPTARG_NONE},
                                 {0, 0, OPTARG_NONE}};

    bool json_flag = false;
    bool all_flag = false;
    bool question_option = false;
    bool wm_only = false, documents = false;
    std::string datamap_file, language, scope = "top", linker = "lexical",
        model_dir, links_file;
    double threshold = -1; /* the linker's default */
    int top_k = 0, span_words = 3;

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
      case 'n':
        if (!from_string(span_words, opt.GetOptionArgument()) ||
            span_words < 1) {
          return cli.SetError("--span needs a positive integer.");
        }
        question_option = true;
        break;
      case 'i':
        links_file = opt.GetOptionArgument();
        question_option = true;
        break;
      case 'o':
        documents = true;
        question_option = true;
        break;
      case 's':
        scope = opt.GetOptionArgument();
        if (scope != "top" && scope != "all") {
          return cli.SetError("--scope is either 'top' or 'all'.");
        }
        question_option = true;
        break;
      }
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
            "[--linker lexical|embedding] [--model <dir>] [--span <n>] "
            "[--links <file>] [--documents] <question>");
      }
      return cli.DoExplainQuestion(question, datamap_file, language, threshold,
                                   top_k, scope == "all", wm_only, linker,
                                   model_dir, span_words, links_file,
                                   documents, json_flag);
    }
    if (question_option) {
      return cli.SetError("Options --datamap, --language, --threshold, "
                          "--top-k, --scope, --wm-only, --linker, --model, "
                          "--span, --links and --documents are only valid "
                          "with 'explain question'.");
    }

    if (num_args > 1) {
      arg2 = argv[start_arg_position + 1];
    }
    if (num_args > 2) {
      return cli.SetError("Too many arguments for the 'explain' command.");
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
