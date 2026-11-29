#pragma once

// Include after imports of std, engine.app and engine.rhi. These test-local
// helpers adapt authored fixture records to the real display resource bindings.
namespace pP::tests::detail::DisplayCHTest {
    // ------------------------------------------------------------------
    // display field uploads
    // ------------------------------------------------------------------

    namespace {
        struct Field {
            rhi::ComPtr<rhi::ITexture> m_dc{};
            rhi::ComPtr<rhi::IBuffer> m_ac{};
        };

        [[nodiscard]] Field upload(
            rhi::IDevice &device, const std::span<const lighting::PackedCH> records,
            const u32 width = lighting::kFineCHEdge) {
            PPR_TEST_ASSERT(not records.empty());
            const auto height = static_cast<u32>((records.size() + width - 1u) / width);
            std::vector<lighting::DisplayCHTexel> dc(static_cast<std::size_t>(width) * height);
            std::vector<lighting::PackedDisplayCHAC> ac(records.size());

            for (std::size_t i = 0u; i < records.size(); ++i) {
                const auto packed = lighting::packDisplayCH(lighting::unpackCH(records[i]));
                PPR_TEST_ASSERT(packed.has_value());

                dc[i] = packed->m_dc;
                ac[i] = packed->m_ac;
            }

            Field field{};
            auto texture = lighting::displayCHTextureDesc(width);
            texture.size.height = height;
            texture.usage = static_cast<rhi::TextureUsage>(
                static_cast<u32>(rhi::TextureUsage::ShaderResource) | static_cast<u32>(rhi::TextureUsage::CopySource));
            const rhi::SubresourceData initial{
                .data = dc.data(),
                .rowPitch = width * sizeof(dc.front()),
                .slicePitch = dc.size() * sizeof(dc.front())};
            PPR_TEST_ASSERT(not make_error_code(device.createTexture(texture, &initial, field.m_dc.writeRef())));

            rhi::BufferDesc buffer{};
            buffer.size = ac.size() * sizeof(ac.front());
            buffer.elementSize = sizeof(ac.front());
            buffer.usage = static_cast<rhi::BufferUsage>(
                static_cast<u32>(rhi::BufferUsage::ShaderResource) | static_cast<u32>(rhi::BufferUsage::CopySource));
            buffer.defaultState = rhi::ResourceState::ShaderResource;
            PPR_TEST_ASSERT(not make_error_code(device.createBuffer(buffer, ac.data(), field.m_ac.writeRef())));
            return field;
        }

        [[nodiscard]] std::error_code set(
            GridPass &grid, rhi::IDevice &device, rhi::ComPtr<rhi::IBuffer> resolved,
            const std::span<const lighting::PackedCH> records) {
            auto field = upload(device, records);
            return grid.setLightingBuffersForTest(std::move(resolved), std::move(field.m_dc), std::move(field.m_ac));
        }
    }
}
