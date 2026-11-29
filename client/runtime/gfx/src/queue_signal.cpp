#include "motchi/gfx/gpu_device.h"

namespace motchi::gfx {

HRESULT signalQueue(ID3D12CommandQueue& queue, ID3D12Fence& fence, uint64_t value) {
    return queue.Signal(&fence, value);
}

}  // namespace motchi::gfx
