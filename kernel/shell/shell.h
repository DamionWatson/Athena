#pragma once

namespace shell {
constexpr int MAX_LINE = 256;
constexpr int MAX_ARGS = 16;

using CommandFn = int (*)(int argc, char** argv);

struct Command {
    const char* name;
    const char* usage;
    const char* help;
    CommandFn fn;
};

void run();                       // never returns
int execute(char* line);          // parse and run one command line
}
