#pragma once
#include "../nvn.h"

// Only these translated program pairs have been checked for own-pixel
// feedback on all four planes. Recheck the live bindings in resolve_feedback.
static inline bool fb_group_program(const NvnProgram *p) {
    if (!p) return false;
    const uint64_t vs = p->stages[0].code_hash;
    switch (p->stages[1].code_hash) {
    case 0xa86c1aac9155bdd6ull: return vs == 0x658581c9bdaee354ull;
    case 0x5070c5020898ba46ull: return vs == 0x118bfae1d4877002ull;
    case 0x06dc9849208d9987ull: return vs == 0x0565adc127dd6cb7ull;
    case 0xf934ec04bdfac73full: return vs == 0xc18e109999489476ull;
    case 0x8221617e3267badeull: return vs == 0xbf300b035d7859bfull;
    case 0x77ab0d72468541c7ull: return vs == 0x9f8d24bd38c64d5dull;
    default: return false;
    }
}

// Whitelist only repeatable bindings. Stop at calls, jumps, counters,
// barriers, CPU writes or any draw that could change the visibility epoch.
static inline const CmdRec *fb_group_scan(const CmdRec *first, uint32_t *readers) {
    unsigned count = 0;
    const CmdRec *last = NULL;
    const CmdRec *r = first;
    for (unsigned i = 0; i < 2048; i++, r = (const CmdRec *)((const uint8_t *)r + r->size)) {
        if (r->size < sizeof *r || r->size % 8) return NULL;
        switch (r->op) {
        case CMD_BIND_PROGRAM:
            if (!fb_group_program((const NvnProgram *)(uintptr_t)r->x[0])) return NULL;
            break;
        case CMD_BIND_VERTEX_ATTRIB: case CMD_BIND_VERTEX_STREAM: case CMD_BIND_VERTEX_BUFFERS:
        case CMD_BIND_POLYGON: case CMD_BIND_UNIFORM_BUFFERS: case CMD_BIND_TEXTURES:
            break;
        case CMD_DRAW_ELEMENTS:
            if (!r->x[2] || r->x[0] != 4 || r->x[6] != 1 || ++count > 256) return NULL;
            last = r;
            break;
        case CMD_SET_RENDER_TARGETS:
            if (count < 2 || r->x[0] != 0) return NULL;
            *readers = count;
            return last;
        default: return NULL;
        }
    }
    return NULL;
}
