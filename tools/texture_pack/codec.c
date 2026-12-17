// Keep the input hash, block layout and override validation identical to the runtime.
#define TEX_OVERRIDE_NO_VULKAN
#include "../../runtime/nvn/vulkan/tex_override_codec.h"
#include "../../runtime/nvn/tegra.h"

size_t linearize(unsigned w, unsigned h, unsigned fmt, const uint8_t *src, size_t available,
                 uint8_t *out, size_t capacity, uint64_t *hash) {
    TexLayout t = { .width=w, .height=h, .depth=1, .layers=1, .levels=1, .fmt=nvn_format_info(fmt) };
    tegra_layout_init(&t);
    LevelLayout l=tegra_level(&t,0);
    uint64_t size=tegra_layer_size(&t);
    size_t written=(size_t)l.wb*l.hb*t.fmt->bpb;
    if (!size || size>available || written>capacity) return 0;
    *hash=tex_override_fnv64(src,size);
    tegra_deswizzle(src,out,l.wb,l.hb,1,t.fmt->bpb,l.block_height_log2,0);
    return written;
}

int validate(const char *name, uint64_t expected, const uint8_t *data, size_t size, unsigned w, unsigned h, unsigned levels, unsigned hdr) {
    uint64_t hash;
    bool dds;
    TexOverrideDdsInfo info;
    return tex_override_parse_filename(name,&hash,&dds) && hash==expected && dds &&
           tex_override_parse_dds(data,size,&info) && info.data_offset+info.total_data_bytes==size &&
           info.width==w && info.height==h && info.mip_count==levels && info.vk_unorm==(hdr ? VK_FORMAT_BC6H_UFLOAT_BLOCK : VK_FORMAT_R8G8B8A8_UNORM);
}
