/* Mods: files in mods/<name>/ are used in place of the game's own.
 *
 * A mod for the PS3 release is a USRDIR folder to copy over the game's. Copied
 * over game/base it works here too, but it overwrites the originals, and two
 * mods can't be told apart or taken out again. So each mod stays in a folder of
 * its own and nothing is copied: when the game asks for USRDIR/<file> and a mod
 * has it, the mod's file is opened instead.
 *
 *   mods/<name>/USRDIR/data/...      as for a PS3 or RPCS3
 *   mods/<name>/data/... or dlc/...  without the USRDIR
 *
 * Folders around those (a zip's own top folder, NPUB30505/, PS3_GAME/) are
 * looked through. When two mods have the same file, the one whose name comes
 * last wins. A folder whose name starts with "_" is off.
 *
 * Not replaced: code (EBOOT, .sprx), since what runs is the PC translation made
 * at install time, and licence files (.edat, .rap).
 *
 * The folders are read once, at start. Every path the runtime translates goes
 * through ps3_vfs_ps3game_fallback (runtime/syscalls/sys_fs.c), which asks
 * ps3_vfs_override first. */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void port_mods_init(void);

#ifdef _WIN32
#include <windows.h>

#define MODS_DIR "mods"

extern int (*ps3_vfs_override)(char* path, size_t cap);   /* runtime/syscalls/sys_fs.c */

typedef struct { char* key; char* path; int mod; long used; } mod_file;   /* key: lower case, from USRDIR/ on */

static char**    s_mods;
static int       s_nmods;
static mod_file* s_files;
static size_t    s_nfiles, s_cap;
static int       s_code, s_long;      /* files left out of the mod being read */

static int is_dir(const char* p)
{
    const DWORD a = GetFileAttributesA(p);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

static int by_name(const void* a, const void* b)
{
    return _stricmp(*(char* const*)a, *(char* const*)b);
}

/* The folders in dir, sorted by name; the caller frees them. */
static char** subfolders(const char* dir, int* count)
{
    char pattern[MAX_PATH];
    char** out = NULL;
    int n = 0;
    *count = 0;
    if (snprintf(pattern, sizeof pattern, "%s/*", dir) >= (int)sizeof pattern) return NULL;
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == '.') continue;
        char** grown = realloc(out, (size_t)(n + 1) * sizeof *out);
        if (!grown) break;
        out = grown;
        if (!(out[n] = _strdup(fd.cFileName))) break;
        n++;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    if (n) qsort(out, (size_t)n, sizeof *out, by_name);
    *count = n;
    return out;
}

static void free_names(char** names, int n)
{
    for (int i = 0; i < n; i++) free(names[i]);
    free(names);
}

/* Where a mod's USRDIR contents start. A pack with one folder per release of
 * the game has ours under NPUB30505. */
static int find_usrdir(const char* dir, int depth, char* out, size_t cap)
{
    static const char* const usrdir[] = { "USRDIR", "NPUB30505/USRDIR", "PS3_GAME/USRDIR" };
    static const char* const inside[] = { "data", "dlc" };
    char p[MAX_PATH];
    for (size_t i = 0; i < sizeof usrdir / sizeof *usrdir; i++)
        if (snprintf(p, sizeof p, "%s/%s", dir, usrdir[i]) < (int)sizeof p && is_dir(p))
            return snprintf(out, cap, "%s", p) < (int)cap;
    for (size_t i = 0; i < sizeof inside / sizeof *inside; i++)
        if (snprintf(p, sizeof p, "%s/%s", dir, inside[i]) < (int)sizeof p && is_dir(p))
            return snprintf(out, cap, "%s", dir) < (int)cap;
    if (depth <= 0) return 0;
    int n, found = 0;
    char** names = subfolders(dir, &n);
    for (int i = 0; i < n && !found; i++)
        if (snprintf(p, sizeof p, "%s/%s", dir, names[i]) < (int)sizeof p)
            found = find_usrdir(p, depth - 1, out, cap);
    free_names(names, n);
    return found;
}

static int is_code_or_licence(const char* name)
{
    static const char* const ext[] = { ".sprx", ".prx", ".self", ".sself", ".elf", ".edat", ".sdat", ".rap", ".rifkey" };
    if (_strnicmp(name, "EBOOT.", 6) == 0) return 1;
    const char* dot = strrchr(name, '.');
    for (size_t i = 0; dot && i < sizeof ext / sizeof *ext; i++)
        if (_stricmp(dot, ext[i]) == 0) return 1;
    return 0;
}

static void add_files(int mod, const char* dir, const char* rel)
{
    char pattern[MAX_PATH];
    if (snprintf(pattern, sizeof pattern, "%s/*", dir) >= (int)sizeof pattern) { s_long++; return; }
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) continue;
        char path[MAX_PATH], key[MAX_PATH];
        if (snprintf(path, sizeof path, "%s/%s", dir, fd.cFileName) >= (int)sizeof path ||
            snprintf(key, sizeof key, "%s%s", rel, fd.cFileName) >= (int)sizeof key) { s_long++; continue; }
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (strlen(key) + 2 > sizeof key) { s_long++; continue; }
            strcat(key, "/");
            add_files(mod, path, key);
            continue;
        }
        if (is_code_or_licence(fd.cFileName)) { s_code++; continue; }
        if (s_nfiles == s_cap) {
            const size_t cap = s_cap ? s_cap * 2 : 256;
            mod_file* grown = realloc(s_files, cap * sizeof *grown);
            if (!grown) break;
            s_files = grown;
            s_cap = cap;
        }
        for (char* c = key; *c; c++) *c = (char)tolower((unsigned char)*c);
        mod_file* f = &s_files[s_nfiles];
        f->key = _strdup(key);
        f->path = _strdup(path);
        f->mod = mod;
        f->used = 0;
        if (!f->key || !f->path) break;
        s_nfiles++;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}

static int by_key(const void* a, const void* b)
{
    const mod_file *x = a, *y = b;
    const int c = strcmp(x->key, y->key);
    return c ? c : x->mod - y->mod;
}

static int key_cmp(const void* key, const void* f) { return strcmp(key, ((const mod_file*)f)->key); }

/* path: the PC path of a file the game asked for. Returns 1 when a mod has that
 * file, with the mod's path in its place. Called from any guest thread; the
 * list does not change after port_mods_init. */
static int mods_override(char* path, size_t cap)
{
    char norm[1200];
    size_t n = 0;
    for (const char* p = path; *p; p++) {
        char c = *p == '\\' ? '/' : (char)tolower((unsigned char)*p);
        if (c == '/' && n && norm[n - 1] == '/') continue;
        if (n + 1 >= sizeof norm) return 0;
        norm[n++] = c;
    }
    norm[n] = 0;
    const char* key = NULL;
    for (const char* p = norm; (p = strstr(p, "/usrdir/")) != NULL; p++) key = p + 8;
    if (!key || !*key) return 0;
    mod_file* f = bsearch(key, s_files, s_nfiles, sizeof *s_files, key_cmp);
    if (!f || strlen(f->path) >= cap) return 0;
    if (InterlockedExchange(&f->used, 1) == 0)
        printf("[mods] %s: USRDIR/%s\n", s_mods[f->mod], f->key);
    strcpy(path, f->path);
    return 1;
}

void port_mods_init(void)
{
    char root[MAX_PATH], dir[MAX_PATH], usrdir[MAX_PATH];
    const DWORD len = GetFullPathNameA(MODS_DIR, sizeof root, root, NULL);
    if (!len || len >= sizeof root || !is_dir(root)) return;
    s_mods = subfolders(root, &s_nmods);
    for (int i = 0; i < s_nmods; i++) {
        if (s_mods[i][0] == '_') { printf("[mods] %s: off\n", s_mods[i]); continue; }
        if (snprintf(dir, sizeof dir, "%s/%s", root, s_mods[i]) >= (int)sizeof dir ||
            !find_usrdir(dir, 3, usrdir, sizeof usrdir)) {
            printf("[mods] %s: no USRDIR, data or dlc folder in it; not used\n", s_mods[i]);
            continue;
        }
        const size_t before = s_nfiles;
        s_code = s_long = 0;
        add_files(i, usrdir, "");
        printf("[mods] %s: %zu files\n", s_mods[i], s_nfiles - before);
        if (s_code) printf("[mods] %s: %d code or licence files left out (EBOOT, .sprx, .edat can't be replaced)\n", s_mods[i], s_code);
        if (s_long) printf("[mods] %s: %d paths are too long and were left out; move the game to a shorter folder\n", s_mods[i], s_long);
    }
    if (!s_nfiles) return;
    qsort(s_files, s_nfiles, sizeof *s_files, by_key);
    size_t w = 0;
    for (size_t i = 0; i < s_nfiles; i++) {
        if (i + 1 < s_nfiles && strcmp(s_files[i].key, s_files[i + 1].key) == 0) {
            printf("[mods] USRDIR/%s: in %s and %s; using %s\n", s_files[i].key, s_mods[s_files[i].mod],
                   s_mods[s_files[i + 1].mod], s_mods[s_files[i + 1].mod]);
            free(s_files[i].key);
            free(s_files[i].path);
            continue;
        }
        s_files[w++] = s_files[i];
    }
    s_nfiles = w;
    ps3_vfs_override = mods_override;
}
#else
void port_mods_init(void) {}
#endif
