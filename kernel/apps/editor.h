#pragma once

// Full-screen text editor. `path` is absolute (or nullptr for a new, unnamed
// buffer). With read_only the editor works as a pager (`view`).
// Returns 0 on a normal exit, 1 if the file could not be opened.
namespace editor {
int run(const char* path, bool read_only);
}
