// Diagnostic only. Driver statistic names/units vary. Keep every numeric field
// with its original name and the executable's stage mask (stages can be fused).
static void log_shader_stats(VkPipeline pipeline, const PipeKey *k, const char *variant) {
    PFN_vkGetPipelineExecutablePropertiesKHR properties =
        (PFN_vkGetPipelineExecutablePropertiesKHR)vkGetDeviceProcAddr(g_vk.dev, "vkGetPipelineExecutablePropertiesKHR");
    PFN_vkGetPipelineExecutableStatisticsKHR statistics =
        (PFN_vkGetPipelineExecutableStatisticsKHR)vkGetDeviceProcAddr(g_vk.dev, "vkGetPipelineExecutableStatisticsKHR");
    if (!properties || !statistics) return;
    VkPipelineInfoKHR info = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR, .pipeline = pipeline};
    uint32_t count = 0;
    if (properties(g_vk.dev, &info, &count, NULL) != VK_SUCCESS || !count) return;
    VkPipelineExecutablePropertiesKHR *props = calloc(count, sizeof *props);
    if (!props) return;
    for (uint32_t i = 0; i < count; ++i) props[i].sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_PROPERTIES_KHR;
    if (properties(g_vk.dev, &info, &count, props) != VK_SUCCESS) count = 0;
    for (uint32_t i = 0; i < count; ++i) {
        VkPipelineExecutableInfoKHR exe = {.sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR,
                                            .pipeline = pipeline, .executableIndex = i};
        uint32_t n = 0;
        if (statistics(g_vk.dev, &exe, &n, NULL) != VK_SUCCESS || !n) continue;
        VkPipelineExecutableStatisticKHR *stats = calloc(n, sizeof *stats);
        if (!stats) break;
        for (uint32_t j = 0; j < n; ++j) stats[j].sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR;
        if (statistics(g_vk.dev, &exe, &n, stats) == VK_SUCCESS) {
            char line[4096];
            int pos = snprintf(line, sizeof line, "[shader-stats] vs=%016llx fs=%016llx variant=%s colors=%u stages=%x wave=%u",
                               (unsigned long long)k->prog->vs_code_hash, (unsigned long long)k->prog->fs_code_hash,
                               variant, k->ncolor, props[i].stages, props[i].subgroupSize);
            for (uint32_t j = 0; j < n && pos >= 0 && pos < (int)sizeof line; ++j) {
                VkPipelineExecutableStatisticKHR *s = &stats[j];
                char value[48];
                switch (s->format) {
                case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_BOOL32_KHR: snprintf(value, sizeof value, "%u", s->value.b32); break;
                case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_INT64_KHR: snprintf(value, sizeof value, "%lld", (long long)s->value.i64); break;
                case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_UINT64_KHR: snprintf(value, sizeof value, "%llu", (unsigned long long)s->value.u64); break;
                case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_FLOAT64_KHR: snprintf(value, sizeof value, "%.9g", s->value.f64); break;
                default: continue;
                }
                pos += snprintf(line + pos, sizeof line - pos, "|%s=%s", s->name, value);
            }
            LOG("%s\n", line);
        }
        free(stats);
    }
    free(props);
}
