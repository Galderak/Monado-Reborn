// [XCDE] Hash-based HD Texture Override Loader.
// Matches uploaded static 2D game textures by canonical 64-bit FNV-1a hash of mip-0 bytes and
// swaps their sampled Vulkan image view to community .dds (BC1-BC7 / RGBA8) or .png overrides
// placed in mods/textures/ or mods/<mod>/textures/.
// Set XCDE_TEX_DUMP=1 to dump encountered textures as <16-hex-hash>_<w>x<h>_fmt<xx>.dds/.png.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <vulkan/vulkan.h>

typedef struct NvnTexture NvnTexture;
typedef struct TexBackend TexBackend;

// Called on static 2D color texture upload: returns 1-based override entry ID if mip-0 bytes
// match an indexed .dds/.png override, or 0 otherwise. Zero-cost when no overrides are loaded
// and XCDE_TEX_DUMP is unset.
uint32_t vk_tex_override_match(const NvnTexture *t, const TexBackend *b, const uint8_t *mem, uint64_t mip0_size);

// Returns the resident override TexBackend for `b` (sharing one GPU image across UNORM/sRGB views)
// and writes the matching VkFormat to `*out_fmt`. When async streaming is active (default), queues
// background disk read/decode and returns NULL until ready so the base game texture renders without
// stuttering. Set XCDE_TEX_OVERRIDE_SYNC=1 for synchronous first-use loading.
TexBackend *vk_tex_override_backend(const TexBackend *b, bool want_srgb, VkFormat *out_fmt);

// Evicts least-recently-used resident override GPU images to fit the memory pressure level.
void vk_tex_override_trim(int mem_level);

// Releases all cached override GPU images/views on in-place reboot (vk_textures_reset).
void vk_tex_override_reset(void);
