#include "path.h"
#include "../lib/string.h"

namespace path {

bool resolve(const char* cwd, const char* input, char* out, int out_size) {
    char buf[MAX * 2];
    int n = 0;
    if (input[0] != '/') {                      // relative: start from cwd
        for (const char* c = cwd; *c && n < MAX; ++c) buf[n++] = *c;
        if (n < MAX * 2 - 1) buf[n++] = '/';
    }
    for (const char* c = input; *c && n < MAX * 2 - 1; ++c) buf[n++] = (*c == '\\') ? '/' : *c;
    buf[n] = 0;

    // Walk components, keeping a stack of where each output component starts.
    int len = 0;
    int starts[MAX / 2];
    int depth = 0;
    out[0] = 0;
    char* p = buf;
    while (*p) {
        while (*p == '/') ++p;
        if (!*p) break;
        char* comp = p;
        while (*p && *p != '/') ++p;
        int clen = static_cast<int>(p - comp);
        if (clen == 1 && comp[0] == '.') continue;
        if (clen == 2 && comp[0] == '.' && comp[1] == '.') {
            if (depth) len = starts[--depth];
            continue;
        }
        if (len + 1 + clen + 1 > out_size || depth >= MAX / 2) return false;
        starts[depth++] = len;
        out[len++] = '/';
        memcpy(out + len, comp, clen);
        len += clen;
    }
    if (len == 0) out[len++] = '/';
    out[len] = 0;
    return true;
}

const char* basename(const char* p) {
    const char* last = p;
    for (; *p; ++p) if (*p == '/') last = p + 1;
    return last;
}

bool join(const char* dir, const char* name, char* out, int out_size) {
    int dl = static_cast<int>(strlen(dir)), nl = static_cast<int>(strlen(name));
    bool slash = dl == 0 || dir[dl - 1] != '/';
    if (dl + slash + nl + 1 > out_size) return false;
    memcpy(out, dir, dl);
    if (slash) out[dl++] = '/';
    memcpy(out + dl, name, nl + 1);
    return true;
}

} // namespace path
