#pragma once

namespace pP::tests {
    // ------------------------------------------------------------------
    // Graphics queue gate
    // ------------------------------------------------------------------

    // Subsequent submits receive fence values but cannot execute until
    // the host signals the gate to 1. Release it before teardown waits.
    [[nodiscard]] static std::error_code closeQueueGate(
        rhi::IDevice &device, rhi::ICommandQueue &queue, rhi::ComPtr<rhi::IFence> &out_gate) {
        rhi::FenceDesc gate_desc{};
        gate_desc.initialValue = 0u;
        gate_desc.isShared = false;
        gate_desc.label = "test queue gate";
        if (const std::error_code ec = make_error_code(device.createFence(gate_desc, out_gate.writeRef()))) {
            return ec;
        }

        rhi::IFence *wait_fences[] = {out_gate.get()};
        const u64 wait_values[] = {1u};
        rhi::SubmitDesc gate_submit{};
        gate_submit.waitFences = wait_fences;
        gate_submit.waitFenceValues = wait_values;
        gate_submit.waitFenceCount = 1u;
        return make_error_code(queue.submit(gate_submit));
    }
}
