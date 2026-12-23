#include "vulkan/rt_coverage.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const char *present(unsigned frame) {
    return rt_coverage_present(frame, true, true, true, true);
}

int main(void) {
    char name[] = "/tmp/monado-coverage-XXXXXX";
    int fd = mkstemp(name);
    assert(fd >= 0);
    close(fd);
    setenv("XCDE_RT_COVERAGE", name, 1);
    setenv("XCDE_RT_CAPTURE_DIR", "/tmp", 1);
    rt_cov.lighting = 1;
    assert(!present(1)); // A menu without scene geometry isn't a failure.
    RtCoverage ok = {.world = 3, .eligible = 2, .captured_draws = 1, .accepted = 4, .lighting = 1, .post = 2, .inputs = true,
        .camera = true, .sun = true, .shadow = true, .tlas = true, .ddgi = true,
        .gi = true, .reflections = true, .denoise = true, .upsample = true, .composite = true};
    rt_cov = ok;
    rt_cov.counters[16] = 11;
    rt_cov.counters[17] = 7;
    rt_cov.counters[18] = 2;
    rt_cov.counters[19] = 5;
    assert(strstr(present(2), "2-ok.png"));
    assert(rt_cov.world == 0 && !rt_cov.lighting && !rt_cov.accepted);
    rt_cov = ok;
    assert(!present(3));
    rt_cov = ok;
    rt_cov.gi = false;
    assert(!present(4));
    rt_cov = ok;
    assert(!present(5));
    for (unsigned f = 300; f < 307; ++f) {
        rt_cov.world = 1;
        assert(!present(f));
    }
    rt_cov.world = 1;
    assert(strstr(present(307), "missing_lighting"));
    rt_cov = ok;
    rt_cov.inferred = true;
    rt_cov.lighting = 3;
    assert(strstr(present(308), "308-ok.png"));
    FILE *fp = fopen(name, "r");
    assert(fp);
    char line[1024];
    assert(fgets(line, sizeof(line), fp) && strstr(line, "sample_frame"));
    assert(fgets(line, sizeof(line), fp) && strstr(line, "1,no_scene,"));
    assert(fgets(line, sizeof(line), fp) && strstr(line, "2,ok,1,2,"));
    assert(strstr(line, ",11,7,2,5,0,0,0,0,"));
    assert(strstr(line, ",2,1,4,0,0,0,0,0\n"));
    assert(fgets(line, sizeof(line), fp) && strstr(line, "3,ok,"));
    assert(fgets(line, sizeof(line), fp) && strstr(line, "4,missing_gi,"));
    fclose(fp);
    unlink(name);
    puts("RT coverage status, reset, capture throttling and CSV passed");
}
