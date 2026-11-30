#include "mygit/repository.hpp"

#include <iostream>
#include <string>
#include <vector>

// The command-line layer. It only understands arguments and flags; all real
// work lives in Repository. Keeping this file thin makes it obvious which
// behaviour belongs to the "UI" and which belongs to the object model.

namespace {

void printUsage(std::ostream &out) {
    out << "MyGit - a small Git implementation for learning how Git works\n\n"
        << "Usage:\n"
        << "  mygit <command> [arguments]\n\n"
        << "Commands:\n"
        << "  init                         Create .mygit in the current directory\n"
        << "  add <path>...                Stage files (directories are added recursively)\n"
        << "  commit -m <message>          Record staged changes\n"
        << "  status                       Show staged, unstaged and untracked files\n"
        << "  log                          Show the commit history\n"
        << "  diff [--cached]              Show unstaged changes (staged with --cached)\n"
        << "  cat-file (-p|-t|-s) <hash>   Inspect an object\n"
        << "  hash-object [-w] <file>      Compute (and optionally store) a blob hash\n"
        << "  config <key> <value>         Set user.name or user.email\n"
        << "  config --get <key>           Read a config value\n"
        << "  config --list                List config values\n"
        << "  help                         Show this help\n\n"
        << "Examples:\n"
        << "  mygit init\n"
        << "  mygit config user.name \"Andy\"\n"
        << "  mygit add .\n"
        << "  mygit commit -m \"first commit\"\n"
        << "  mygit log\n";
}

} // namespace

int main(int argc, char **argv) {
    try {
        if (argc < 2) {
            printUsage(std::cerr);
            return 1;
        }

        const std::string command = argv[1];
        std::vector<std::string> args;
        for (int i = 2; i < argc; ++i) {
            args.emplace_back(argv[i]);
        }

        // The constructor locates the repository (walking up from the current
        // directory). Commands that need a repository check it themselves, so
        // `init` and `hash-object` can still run outside one.
        mygit::Repository repo;

        if (command == "init") {
            return repo.init();
        }
        if (command == "add") {
            if (args.empty()) {
                std::cerr << "usage: mygit add <path>...\n";
                return 1;
            }
            return repo.add(args);
        }
        if (command == "commit") {
            // Accept both `commit -m "msg"` and `commit "msg"`, plus an
            // optional --allow-empty. Extra words are joined with spaces, so
            // quoting is optional for simple messages.
            std::string message;
            bool allowEmpty = false;
            bool haveMessage = false;

            for (std::size_t i = 0; i < args.size(); ++i) {
                if (args[i] == "-m") {
                    if (i + 1 >= args.size()) {
                        std::cerr << "usage: mygit commit -m <message>\n";
                        return 1;
                    }
                    message = args[++i];
                    haveMessage = true;
                } else if (args[i] == "--allow-empty") {
                    allowEmpty = true;
                } else {
                    if (haveMessage) {
                        message += " ";
                    }
                    message += args[i];
                    haveMessage = true;
                }
            }

            if (!haveMessage) {
                std::cerr << "usage: mygit commit -m <message>\n";
                return 1;
            }
            return repo.commit(message, allowEmpty);
        }
        if (command == "status") {
            return repo.status();
        }
        if (command == "log") {
            return repo.log();
        }
        if (command == "diff") {
            bool cached = false;
            for (const auto &arg : args) {
                if (arg == "--cached" || arg == "--staged") {
                    cached = true;
                } else {
                    std::cerr << "unknown option: " << arg << "\n";
                    return 1;
                }
            }
            return repo.diff(cached);
        }
        if (command == "cat-file") {
            if (args.size() != 2) {
                std::cerr << "usage: mygit cat-file (-p|-t|-s) <hash>\n";
                return 1;
            }
            return repo.catFile(args[0], args[1]);
        }
        if (command == "hash-object") {
            // `-w` stores the blob; without it the command is a pure hash
            // function and works outside a repository.
            bool write = false;
            std::string file;
            for (const auto &arg : args) {
                if (arg == "-w") {
                    write = true;
                } else if (file.empty()) {
                    file = arg;
                } else {
                    std::cerr << "usage: mygit hash-object [-w] <file>\n";
                    return 1;
                }
            }
            if (file.empty()) {
                std::cerr << "usage: mygit hash-object [-w] <file>\n";
                return 1;
            }
            return repo.hashObject(file, write);
        }
        if (command == "config") {
            if (args.empty()) {
                std::cerr << "usage: mygit config <key> <value> | --get <key> | --list\n";
                return 1;
            }
            if (args[0] == "--list") {
                return repo.configList();
            }
            if (args[0] == "--get") {
                if (args.size() != 2) {
                    std::cerr << "usage: mygit config --get <key>\n";
                    return 1;
                }
                return repo.configGet(args[1]);
            }
            if (args.size() == 2) {
                return repo.configSet(args[0], args[1]);
            }
            std::cerr << "usage: mygit config <key> <value> | --get <key> | --list\n";
            return 1;
        }
        if (command == "help" || command == "--help" || command == "-h") {
            printUsage(std::cout);
            return 0;
        }

        std::cerr << "unknown command: " << command << "\n\n";
        printUsage(std::cerr);
        return 1;
    } catch (const std::exception &error) {
        // Unexpected failures (corrupt objects, I/O errors) are reported in
        // one place instead of every command duplicating error handling.
        std::cerr << "fatal: " << error.what() << "\n";
        return 1;
    }
}
