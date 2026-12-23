#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "nvn/vulkan/feedback_group.h"

static _Alignas(16) unsigned char storage[260 * sizeof(CmdRec)];

static CmdRec *command(unsigned i, unsigned op) {
    CmdRec *r = (CmdRec *)(storage + i * sizeof(CmdRec));
    memset(r, 0, sizeof *r);
    r->op = op;
    r->size = sizeof *r;
    if (op == CMD_DRAW_ELEMENTS) {
        r->x[0] = 4;
        r->x[2] = 12;
        r->x[6] = 1;
    }
    return r;
}

int main(void) {
    uint32_t readers = 0;
    CmdRec *first = command(0, CMD_DRAW_ELEMENTS);
    command(1, CMD_BIND_VERTEX_BUFFERS);
    CmdRec *last = command(2, CMD_DRAW_ELEMENTS);
    CmdRec *end = command(3, CMD_SET_RENDER_TARGETS);
    assert(fb_group_scan(first, &readers) == last && readers == 2);
    end->x[0] = 1;
    assert(!fb_group_scan(first, &readers));
    end->x[0] = 0;
    last->x[6] = 2;
    assert(!fb_group_scan(first, &readers));
    last->x[6] = 1;
    const unsigned reject[] = {CMD_END, CMD_JUMP, CMD_CALL, CMD_BARRIER, CMD_BIND_DEPTH_STENCIL,
                               CMD_CLEAR_COLOR, CMD_SET_SCISSORS, CMD_REPORT_COUNTER, CMD_UPDATE_UNIFORM_BUFFER};
    for (unsigned i = 0; i < sizeof reject / sizeof *reject; ++i) {
        command(1, reject[i]);
        assert(!fb_group_scan(first, &readers));
    }
    NvnProgram program = {0};
    command(1, CMD_BIND_PROGRAM)->x[0] = (uintptr_t)&program;
    program.stages[1].code_hash = 0x5070c5020898ba46ull;
    assert(!fb_group_scan(first, &readers));
    program.stages[0].code_hash = 0x118bfae1d4877002ull;
    assert(fb_group_scan(first, &readers) == last);
    for (int i = 1; i < 257; ++i) command(i, CMD_DRAW_ELEMENTS);
    command(257, CMD_SET_RENDER_TARGETS);
    assert(!fb_group_scan(first, &readers));
    command(256, CMD_SET_RENDER_TARGETS);
    assert(fb_group_scan(first, &readers) && readers == 256);
    first->size = 0;
    assert(!fb_group_scan(first, &readers));
    puts("feedback group scan passed");
}
