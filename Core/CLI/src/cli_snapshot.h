#ifndef CLI_SNAPSHOT_H
#define CLI_SNAPSHOT_H

#include "cli_Parser.h"
#include "cli_CommandLineInterface.h"

namespace cli
{
    class SnapshotCommand : public cli::ParserCommand
    {
        public:
            explicit SnapshotCommand(cli::CommandLineInterface& cli) : ParserCommand(), cli(cli) {}
            ~SnapshotCommand() override = default;
            [[nodiscard]] const char* GetString() const override
            {
                return "snapshot";
            }
            [[nodiscard]] const char* GetSyntax() const override
            {
                return "Syntax: snapshot save <directory>\n"
                       "        snapshot load <directory> [--smem-path <file>] [--epmem-path <file>]\n"
                       "        snapshot info <directory>";
            }

            bool Parse(std::vector< std::string >& argv) override
            {
                if (argv.size() < 3)
                {
                    return cli.SetError(GetSyntax());
                }
                const std::string& op = argv[1];
                const std::string& directory = argv[2];
                std::string smem_path;
                std::string epmem_path;
                bool drop_chunker_state = false;

                for (size_t i = 3; i < argv.size(); i++)
                {
                    if (argv[i] == "--without-chunker-state")
                    {
                        drop_chunker_state = true;
                    }
                    else if ((argv[i] == "--smem-path" || argv[i] == "--epmem-path") && i + 1 < argv.size())
                    {
                        (argv[i] == "--smem-path" ? smem_path : epmem_path) = argv[i + 1];
                        i++;
                    }
                    else
                    {
                        return cli.SetError("Unknown argument '" + argv[i] + "'.\n" + GetSyntax());
                    }
                }
                if (op != "load" && (!smem_path.empty() || !epmem_path.empty()))
                {
                    return cli.SetError("--smem-path and --epmem-path are only valid for 'snapshot load'.");
                }
                if (op != "save" && drop_chunker_state)
                {
                    return cli.SetError("--without-chunker-state is only valid for 'snapshot save'.");
                }
                if (op != "save" && op != "load" && op != "info")
                {
                    return cli.SetError("Unknown snapshot operation '" + op + "'.\n" + GetSyntax());
                }
                return cli.DoSnapshot(op, directory, smem_path, epmem_path, drop_chunker_state);
            }

            SnapshotCommand& operator=(const SnapshotCommand&) = delete;

        private:
            cli::CommandLineInterface& cli;
    };
}

#endif
