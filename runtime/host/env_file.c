// [XCDE] xcde_env.ini: the launcher's Diagnostics-tab variables (NAME=VALUE lines, e.g. XCDE_STG_RENAME=1), applied by
// the game itself at startup. Before this only the launcher applied them (tools/launcher/launcher.cpp apply_env), so a
// start that skipped it - "Steam Monado.bat", RecompLauncher's Steam shortcut, the exe by hand - ran without them
// (2026-11-29: the user played via a Steam shortcut with every perf switch off, 85 fps instead of ~114).
//
// Where the file is: next to xcde.ini as this run will find it. In order: the folder of XCDE_INI (set: test runs), the
// install folder the exe sits in (<install>\build\xcde.exe -> <install>; main_boot.c enter_install_dir uses the same
// rule for --game starts from any working folder), MONADO_DATA_ROOT (RecompLauncher), the working folder.
// A variable already in the environment wins (the launcher sets the same values; a shell or a launch option overrides
// the file); set-but-empty counts as set, as the precompile signature sees it (precompile_sig.c).
// Same line rules as the launcher's load_env: UTF-8 BOM, '#' / ';' comments, spaces around name and value, CR LF.
// Not a shader-signature input (tools/build/shader_sig.py): deploying it does not make precompiled caches stale.
#include "env_file.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "utf8_path.h"
#ifdef _WIN32
#include <windows.h>
#endif

bool xcde_env_name_valid(const char *s) {
    if (!s || !*s || !(isalpha((unsigned char)*s) || *s == '_')) return false;
    for (s++; *s; s++) if (!(isalnum((unsigned char)*s) || *s == '_')) return false;
    return true;
}

bool xcde_env_parse_line(char *line, char **name, char **value) {
    char *s = line;
    if (strlen(s) >= 3 && !memcmp(s, "\xEF\xBB\xBF", 3)) s += 3;
    char *e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n')) *--e = 0;
    while (*s == ' ' || *s == '\t') s++;
    if (!*s || *s == '#' || *s == ';') return false;
    char *eq = strchr(s, '=');
    if (!eq) return false;
    *eq = 0;
    char *v = eq + 1;
    for (char *n = eq; n > s && (n[-1] == ' ' || n[-1] == '\t');) *--n = 0;
    while (*v == ' ' || *v == '\t') v++;
    if (!xcde_env_name_valid(s)) return false;
    *name = s;
    *value = v;
    return true;
}

static bool env_is_set(const char *name) {
#ifdef _WIN32
    wchar_t w[256];
    if (xcde_utf8_to_wide(name, w, 256) < 0) return true;  // (an unusable name: leave it alone)
    return GetEnvironmentVariableW(w, NULL, 0) != 0;       // (set-but-empty returns 1: set)
#else
    return getenv(name) != NULL;
#endif
}

static bool env_set(const char *name, const char *value) {
#ifdef _WIN32
    // both copies: the Win32 block (xcde_utf8_getenv, child processes) and the CRT's (getenv)
    wchar_t wn[256], wv[1024];
    if (xcde_utf8_to_wide(name, wn, 256) < 0 || xcde_utf8_to_wide(value, wv, 1024) < 0) return false;
    if (!SetEnvironmentVariableW(wn, wv)) return false;
    return _wputenv_s(wn, wv) == 0;
#else
    return setenv(name, value, 0) == 0;
#endif
}

static bool file_exists(const char *path) {
    FILE *f = xcde_utf8_fopen(path, "rb");
    if (!f) return false;
    fclose(f);
    return true;
}

// dir + "/xcde_env.ini" into out when that file exists
static bool try_dir(const char *dir, size_t len, char *out, size_t cap) {
    if (len + 16 >= cap) return false;
    if (len) snprintf(out, cap, "%.*s/xcde_env.ini", (int)len, dir);
    else snprintf(out, cap, "xcde_env.ini");
    return file_exists(out);
}

bool xcde_env_file_path(char *out, size_t cap) {
    char buf[1024];
    if (xcde_utf8_getenv("XCDE_INI", buf, sizeof buf)) {  // a test run's own settings: only its folder
        const char *a = strrchr(buf, '/'), *b = strrchr(buf, '\\');
        const char *slash = a > b ? a : b;
        return try_dir(buf, slash ? (size_t)(slash - buf) : 0, out, cap);
    }
#ifdef _WIN32
    extern bool plat_exe_path(char *buf, size_t size);
    if (plat_exe_path(buf, sizeof buf)) {  // <install>\build\xcde.exe -> <install>
        char *exe = strrchr(buf, '\\');
        if (exe) {
            *exe = 0;
            char *build = strrchr(buf, '\\');
            if (build && !_stricmp(build + 1, "build") && try_dir(buf, (size_t)(build - buf), out, cap)) return true;
        }
    }
#endif
    if (xcde_utf8_getenv("MONADO_DATA_ROOT", buf, sizeof buf) && try_dir(buf, strlen(buf), out, cap)) return true;
    return try_dir("", 0, out, cap);
}

static char g_env_log[1024];

int xcde_env_file_apply_path(const char *path) {
    FILE *f = xcde_utf8_fopen(path, "rb");
    if (!f) return -1;
    char line[1024], applied[512] = "", kept[512] = "";
    int n = 0;
    while (fgets(line, sizeof line, f)) {
        char *name, *value;
        if (!xcde_env_parse_line(line, &name, &value)) continue;
        bool set = env_is_set(name);
        if (!set && env_set(name, value)) n++;
        char *list = set ? kept : applied;
        size_t len = strlen(list);
        if (len + strlen(name) + strlen(value) + 3 < 512)
            snprintf(list + len, 512 - len, set ? "%s%s" : "%s%s=%s", len ? " " : "", name, value);
    }
    fclose(f);
    snprintf(g_env_log, sizeof g_env_log, "[env] %s: applied %s%s%s\n", path, applied[0] ? applied : "nothing",
             kept[0] ? "; already set (kept): " : "", kept);
    return n;
}

void xcde_env_file_apply(void) {
    char path[1100];
    if (!xcde_env_file_path(path, sizeof path)) {
        snprintf(g_env_log, sizeof g_env_log, "[env] no xcde_env.ini found\n");
        return;
    }
    xcde_env_file_apply_path(path);
}

const char *xcde_env_file_log_line(void) { return g_env_log; }
