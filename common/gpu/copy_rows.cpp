#include "copy_rows.h"

#include <vector>

namespace spc::gpu {

void cmd_copy_rows(VkCommandBuffer cmd, VkBuffer src, uint32_t src_stride,
                   VkBuffer dst, uint32_t dst_stride, uint32_t row_bytes, uint32_t rows)
{
    std::vector<VkBufferCopy> regions(rows);
    for (uint32_t y = 0; y < rows; ++y)
        regions[y] = {static_cast<VkDeviceSize>(y) * src_stride,
                      static_cast<VkDeviceSize>(y) * dst_stride, row_bytes};
    vkCmdCopyBuffer(cmd, src, dst, rows, regions.data());
    cmd_memory_barrier2(cmd,
                        VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                        VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT);
}

} // namespace spc::gpu
