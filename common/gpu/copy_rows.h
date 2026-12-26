#pragma once

#include <gpu/gpu_utils.h>

#include <cstdint>

namespace spc::gpu {

// Records a copy of `rows` rows of `row_bytes` bytes between buffers whose rows
// are `src_stride` and `dst_stride` bytes apart, then a barrier that lets the
// compute shaders after it read them.
void cmd_copy_rows(VkCommandBuffer cmd, VkBuffer src, uint32_t src_stride,
                   VkBuffer dst, uint32_t dst_stride, uint32_t row_bytes, uint32_t rows);

} // namespace spc::gpu
