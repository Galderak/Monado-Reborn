// [XCDE] xcde_env.ini read by the game (runtime/host/env_file.c): line rules, apply (already-set wins), file lookup.
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../runtime/host/env_file.h"
#ifdef _WIN32
#include <direct.h>
#include <windows.h>
#define mkdir_(p) _mkdir(p)
#else
#include <sys/stat.h>
#define mkdir_(p) mkdir(p, 0755)
#endif

static char g_exe[512];  // the stubbed exe path (the install-folder rule)
bool plat_exe_path(char *buf, size_t size) {
    if (!g_exe[0] || strlen(g_exe) >= size) return false;
    strcpy(buf, g_exe);
    return true;
}

static bool parse(const char *in, const char *want_name, const char *want_value) {
    char line[256], *n = NULL, *v = NULL;
    snprintf(line, sizeof line, "%s", in);
    bool ok = xcde_env_parse_line(line, &n, &v);
    if (!want_name) return !ok;
    return ok && !strcmp(n, want_name) && !strcmp(v, want_value);
}

static void write_file(const char *path, const char *text) {
    FILE *f = fopen(path, "wb");
    assert(f);
    fputs(text, f);
    fclose(f);
}

static void env_put(const char *name, const char *value) {  // (value NULL: unset)
#ifdef _WIN32
    SetEnvironmentVariableA(name, value);
    char buf[300];
    snprintf(buf, sizeof buf, "%s=%s", name, value ? value : "");
    _putenv(buf);
#else
    if (value) setenv(name, value, 1); else unsetenv(name);
#endif
}

int main(void) {
    // line rules (the launcher's load_env)
    assert(parse("XCDE_STG_RENAME=1", "XCDE_STG_RENAME", "1"));
    assert(parse("  XCDE_A =  2 \r\n", "XCDE_A", "2"));
    assert(parse("\xEF\xBB\xBFXCDE_B=3\n", "XCDE_B", "3"));
    assert(parse("XCDE_C=", "XCDE_C", ""));
    assert(parse("XCDE_D=a=b", "XCDE_D", "a=b"));
    assert(parse("_X1=v", "_X1", "v"));
    assert(parse("# XCDE_E=1", NULL, NULL));
    assert(parse("; XCDE_E=1", NULL, NULL));
    assert(parse("   ", NULL, NULL));
    assert(parse("XCDE_NOEQ", NULL, NULL));
    assert(parse("1BAD=1", NULL, NULL));
    assert(parse("BAD-NAME=1", NULL, NULL));
    assert(parse("=1", NULL, NULL));

    // apply: new variables set, already-set ones (even empty) kept
    mkdir_("build");
    mkdir_("build/test");
    mkdir_("build/test/envf");
    mkdir_("build/test/envf/inst");
    mkdir_("build/test/envf/inst/build");
    mkdir_("build/test/envf/ini");
    remove("build/test/envf/inst/xcde_env.ini");  // (the last run's, written below: the "no file there" check needs none)
    const char *f1 = "build/test/envf/ini/xcde_env.ini";
    write_file(f1, "\xEF\xBB\xBF# comment\r\nTEST_ENVF_A=1\r\nTEST_ENVF_B = two \r\nTEST_ENVF_KEEP=new\r\nTEST_ENVF_EMPTY=x\r\nbad-name=1\r\n");
    env_put("TEST_ENVF_A", NULL);
    env_put("TEST_ENVF_B", NULL);
    env_put("TEST_ENVF_KEEP", "old");
#ifdef _WIN32
    SetEnvironmentVariableA("TEST_ENVF_EMPTY", "");  // set but empty (Win32 block only: _putenv cannot express it)
#else
    setenv("TEST_ENVF_EMPTY", "", 1);
#endif
    assert(xcde_env_file_apply_path(f1) == 2);
    assert(getenv("TEST_ENVF_A") && !strcmp(getenv("TEST_ENVF_A"), "1"));
    assert(getenv("TEST_ENVF_B") && !strcmp(getenv("TEST_ENVF_B"), "two"));
    assert(!strcmp(getenv("TEST_ENVF_KEEP"), "old"));
#ifdef _WIN32
    char wb[16];
    assert(GetEnvironmentVariableA("TEST_ENVF_A", wb, sizeof wb) == 1 && !strcmp(wb, "1"));  // the Win32 copy too
    SetLastError(0);  // (an empty value returns 0 and leaves the last error alone)
    assert(GetEnvironmentVariableA("TEST_ENVF_EMPTY", wb, sizeof wb) == 0 && GetLastError() != ERROR_ENVVAR_NOT_FOUND);
#endif
    assert(xcde_env_file_apply_path("build/test/envf/missing.ini") == -1);

    // lookup order
    char path[1100];
    env_put("MONADO_DATA_ROOT", NULL);
    env_put("XCDE_INI", "build/test/envf/ini/xcde.ini");  // XCDE_INI: its folder only
    assert(xcde_env_file_path(path, sizeof path) && strstr(path, "envf/ini/xcde_env.ini"));
    env_put("XCDE_INI", "build/test/envf/inst/xcde.ini");  // no file there: none, even if another folder has one
    assert(!xcde_env_file_path(path, sizeof path));
    env_put("XCDE_INI", NULL);
#ifdef _WIN32
    char cwd[400];
    assert(_getcwd(cwd, sizeof cwd));
    snprintf(g_exe, sizeof g_exe, "%s\\build\\test\\envf\\inst\\build\\xcde.exe", cwd);
    write_file("build/test/envf/inst/xcde_env.ini", "TEST_ENVF_C=1\n");
    assert(xcde_env_file_path(path, sizeof path) && strstr(path, "envf\\inst/xcde_env.ini"));  // <install>\build\xcde.exe
    snprintf(g_exe, sizeof g_exe, "%s\\build\\test\\envf\\inst\\other\\xcde.exe", cwd);  // not in a build folder
    env_put("MONADO_DATA_ROOT", "build/test/envf/ini");
    assert(xcde_env_file_path(path, sizeof path) && strstr(path, "envf/ini/xcde_env.ini"));  // MONADO_DATA_ROOT
#endif
    printf("test_env_file: ok\n");
    return 0;
}
