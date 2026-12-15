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
const char* cwd();                // current directory (absolute, normalized)
void set_cwd(const char* path);
// Resolve a user-typed path against the current directory. Prints an error and
// returns false if it is too long.
bool resolve(const char* input, char* out);
// Prints a question and reads a line of input; true if the answer is "yes".
bool confirm(const char* question);
int execute(char* line);          // parse and run one command line
}
