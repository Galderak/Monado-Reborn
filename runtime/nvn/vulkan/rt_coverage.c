#include "rt_coverage.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>

RtCoverage rt_cov;

static const char *status(bool active, bool gi, bool reflections, bool ddgi) {
    if (!active) return "inactive";
    if (!rt_cov.world && !rt_cov.camera && !rt_cov.candidate) return "no_scene";
    if (!rt_cov.lighting) return "missing_lighting";
    if (!rt_cov.inputs) return "missing_gbuffer";
    if (!rt_cov.post) return "missing_post";
    if (!rt_cov.camera) return "missing_camera";
    if (!rt_cov.tlas) return "missing_tlas";
    if (!gi && !reflections) return "debug_only";
    if (ddgi && !rt_cov.ddgi) return "missing_ddgi";
    if (gi && !rt_cov.gi) return "missing_gi";
    if (reflections && !rt_cov.reflections) return "missing_reflections";
    if (!rt_cov.denoise) return "missing_denoise";
    if (!rt_cov.upsample) return "missing_upsample";
    if (!rt_cov.composite) return "missing_composite";
    if (!rt_cov.shadow || !rt_cov.sun) return "partial_light";
    return "ok";
}

const char *rt_coverage_present(uint64_t frame, bool active, bool gi, bool reflections, bool ddgi) {
    static FILE *out;
    static const char *dir;
    static bool initialized;
    static char path[512];
    static uint64_t seen[128][2];
    static unsigned count, failures, shots;
    static uint64_t last;
    const char *shot = NULL;
    if (!initialized) {
        initialized = true;
        const char *file = getenv("XCDE_RT_COVERAGE");
        dir = getenv("XCDE_RT_CAPTURE_DIR");
        if (file && *file) {
            out = fopen(file, "w");
            if (!out) perror(file);
            else fputs("frame,status,lighting,post,candidate,inferred,world,instances,retained,blas,textures,camera,shadow,sun,tlas,ddgi,probes,invalid_planes,gi,reflections,denoise,resets,cuts,upsample,composite,gpu_ms,yaw,light,sample_frame,refl_rays,refl_hits,cache_hits,textured_hits,gi_pixels,gi_lit,ddgi_rays,ddgi_lit,gi_history,gi_rejected,refl_history,refl_rejected,screen_hits,material_hits,unresolved_hits,pbr_hits,water_rays,water_hits,water_tir,water_lit,miss_layout,miss_vertex,miss_range,miss_builder,eligible,captured_draws,accepted,base_color,metal,smooth,normal_map,cutout\n", out);
        }
    }
    if (out || (dir && *dir)) {
        const RtCoverage *c = &rt_cov;
        const char *state = status(active, gi, reflections, ddgi);
        if (out) {
            fprintf(out, "%" PRIu64 ",%s,%" PRIx64 ",%" PRIx64 ",%" PRIx64 ",%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%" PRIu64 ",%" PRIu64 ",%u,%u,%.4f,%.2f,%.3f,%" PRIu64,
                    frame, state, c->lighting, c->post, c->candidate, c->inferred, c->world, c->instances,
                    c->retained, c->blas, c->textures, c->camera, c->shadow, c->sun, c->tlas, c->ddgi,
                    c->probes, c->invalid_planes, c->gi, c->reflections, c->denoise, c->resets, c->cuts,
                    c->upsample, c->composite, c->gpu_ms, c->yaw, c->light, c->sampled);
            for (unsigned j = 0; j < sizeof c->counters / sizeof c->counters[0]; ++j) fprintf(out, ",%u", c->counters[j]);
            fprintf(out, ",%u,%u,%u,%u", c->miss_layout, c->miss_vertex, c->miss_range, c->miss_builder);
            fprintf(out, ",%u,%u,%u,%u,%u,%u,%u,%u\n", c->eligible, c->captured_draws, c->accepted,
                    c->base_color, c->metal, c->smooth, c->normal_map, c->cutout);
            fflush(out); // The game can use _Exit immediately after a requested screenshot.
        }
        // Capture each new lighting/post combination once and sustained failures at most once per 300 frames.
        uint64_t key = c->lighting ? c->lighting : c->candidate;
        unsigned i = 0;
        while (i < count && (seen[i][0] != key || seen[i][1] != c->post)) ++i;
        bool novel = strcmp(state, "no_scene") && key && i == count && count < 128;
        if (novel) {
            seen[count][0] = key;
            seen[count++][1] = c->post;
        }
        failures = (!strncmp(state, "missing_", 8) || !strcmp(state, "partial_light")) ? failures + 1 : 0;
        if (dir && *dir && shots < 32 && (novel || (failures >= 8 && frame >= last + 300))) {
            int n = snprintf(path, sizeof(path), "%s/rt-%" PRIu64 "-%s.png", dir, frame, state);
            if (n > 0 && (size_t)n < sizeof(path)) {
                shot = path;
                ++shots;
                last = frame;
            }
        }
    }
    rt_cov = (RtCoverage){0};
    return shot;
}

#ifndef RT_STANDALONE_TEST
#include "vk.h"

// Prefer coherent memory. The allocator can relax that requirement on retry.
// Skip a diagnostic sample if the host cannot synchronize the counter page.
// A compute -> host barrier precedes the event; reuse only after observing it.
static struct {
    VkBuffer buf;
    VmaAllocation mem;
    void *mapped;
    VkDeviceAddress addr;
    VkEvent done;
    uint64_t pending;
} sample;

bool rt_sample_enabled(void) { return sample.addr != 0; }

void rt_sample_destroy(void) {
    if (sample.done) vkDestroyEvent(g_vk.dev, sample.done, NULL);
    if (sample.buf) vmaDestroyBuffer(g_vk.vma, sample.buf, sample.mem);
    memset(&sample, 0, sizeof(sample));
}

void rt_sample_init(PFN_vkGetBufferDeviceAddress address) {
    const char *path = getenv("XCDE_RT_COVERAGE");
    if (!path || !*path || !address) return;
    VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = sizeof(rt_cov.counters), .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT};
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
        .requiredFlags = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
        .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT};
    VmaAllocationInfo info;
    VkEventCreateInfo ei = {.sType = VK_STRUCTURE_TYPE_EVENT_CREATE_INFO};
    if (vkm_buffer(&bi, &ai, VKM_OPTIONAL, "rt_sample", &sample.buf, &sample.mem, &info) == VK_SUCCESS &&
        info.pMappedData && vkCreateEvent(g_vk.dev, &ei, NULL, &sample.done) == VK_SUCCESS) {
        VkBufferDeviceAddressInfo addr = {.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = sample.buf};
        sample.addr = address(g_vk.dev, &addr);
        sample.mapped = info.pMappedData;
        if (sample.addr) return;
    }
    rt_sample_destroy();
    fprintf(stderr, "[rt] GPU coverage counters unavailable\n");
}

uint64_t rt_sample_begin(uint64_t frame) {
    if (!sample.addr) return 0;
    if (sample.pending) {
        if (vkGetEventStatus(g_vk.dev, sample.done) != VK_EVENT_SET) return 0;
        if (vmaInvalidateAllocation(g_vk.vma, sample.mem, 0, sizeof(rt_cov.counters)) != VK_SUCCESS) return 0;
        rt_cov.sampled = sample.pending;
        memcpy(rt_cov.counters, sample.mapped, sizeof(rt_cov.counters));
        if (vkResetEvent(g_vk.dev, sample.done) != VK_SUCCESS) return 0;
        sample.pending = 0;
    }
    if (frame % 30) return 0;
    memset(sample.mapped, 0, sizeof(rt_cov.counters));
    if (vmaFlushAllocation(g_vk.vma, sample.mem, 0, sizeof(rt_cov.counters)) != VK_SUCCESS) return 0;
    sample.pending = frame;
    return sample.addr;
}

void rt_sample_end(VkCommandBuffer cb) {
    VkMemoryBarrier barrier = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                         0, 1, &barrier, 0, NULL, 0, NULL);
    vkCmdSetEvent(cb, sample.done, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
}
#endif
