#ifndef SMALLOS_PATH_NORMALIZE_H
#define SMALLOS_PATH_NORMALIZE_H

/* Join the current directory and a path using the kernel's slashless internal
 * form. Keep slices until ".." is resolved so the limit applies to the final path. */
static inline int smallos_path_join(const char* base, const char* path,
                                    char* out, unsigned capacity) {
    struct { const char* text; unsigned length; } component[16];
    unsigned count = 0, pos = 0;
    if (!path || !out || !capacity) return 0;
    const char* parts[2] = { path[0] == '/' || path[0] == '\\' ? 0 : base, path };
    for (unsigned i = 0; i < 2; i++) {
        const char* p = parts[i];
        while (p && *p) {
            while (*p == '/' || *p == '\\') p++;
            const char* start = p;
            while (*p && *p != '/' && *p != '\\') p++;
            unsigned len = (unsigned)(p - start);
            if (!len || (len == 1 && *start == '.')) continue;
            if (len == 2 && start[0] == '.' && start[1] == '.') {
                if (count) count--;
                continue;
            }
            if (count == 16) return 0;
            component[count].text = start;
            component[count++].length = len;
        }
    }
    for (unsigned i = 0; i < count; i++) {
        if (i && pos < capacity) out[pos++] = '/';
        if (pos >= capacity || component[i].length >= capacity - pos) return 0;
        for (unsigned j = 0; j < component[i].length; j++) out[pos++] = component[i].text[j];
    }
    out[pos] = 0;
    return 1;
}

#endif
