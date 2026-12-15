#pragma once
#include <stddef.h>

namespace path {
constexpr int MAX = 128;
// Combine `cwd` and `input` into a normalized absolute path ("/a/b"),
// resolving "." and "..". Returns false if the result is too long.
bool resolve(const char* cwd, const char* input, char* out, int out_size = MAX);
// The last component of a path ("/a/b.txt" -> "b.txt"; "/" -> "").
const char* basename(const char* p);
// Join a directory and a name ("/a" + "b" -> "/a/b"). Returns false if too long.
bool join(const char* dir, const char* name, char* out, int out_size = MAX);
}
