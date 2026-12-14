    extern thread_local rhi::IBuffer *stage_buffer;
    extern thread_local rhi::IBuffer *resolve_buffer;
    extern thread_local rhi::IBuffer *stage_rows;
    extern thread_local rhi::IBuffer *stage_conic;
    extern thread_local u32 stage_count;

    // ------------------------------------------------------------------
    // Paused scene only: synchronous read after resolve submission
    // ------------------------------------------------------------------
    template<typename Field>
    std::error_code dumpStage(rhi::IDevice &device, const Field &field, rhi::ITexture *resolved) {
        unsigned tick{}, mode{};
        if (!(std::ifstream("arm") >> tick >> mode) or not field.m_label or stage_count > 65536u)
            return std::make_error_code(std::errc::invalid_argument);

        const auto path = std::format("stage{}", mode);
        std::ofstream meta(path + ".txt");
        meta << tick << ' ' << mode << ' ' << stage_count << ' ' << field.m_samples_per_cell << '\n';
        for (auto *texture : {field.m_label, field.m_thermal, field.m_filtered_thermal, resolved}) {
            shader::ComPtr<ISlangBlob> blob{};
            rhi::SubresourceLayout layout{};
            PPR_RETURN_ERROR_ON_FAIL(Editor, device.readTexture(texture, 0u, 0u, blob.writeRef(), &layout));

            const auto &desc = texture->getDesc();
            meta << desc.size.width << ' ' << desc.size.height << ' ' << layout.rowPitch << '\n';
            std::ofstream file(path + std::to_string(texture == field.m_label ? 0 : texture == field.m_thermal ? 1 :
                                                     texture == field.m_filtered_thermal ? 2 : 3), std::ios::binary);
            file.write(static_cast<const char *>(blob->getBufferPointer()),
                       static_cast<std::streamsize>(blob->getBufferSize()));
            file.close();
            if (not file) return std::make_error_code(std::errc::io_error);
        }

        const auto dump = [&](rhi::IBuffer *buffer, std::size_t size, const char *suffix) -> std::error_code {
            if (not buffer or size > buffer->getDesc().size) return std::make_error_code(std::errc::invalid_argument);
            std::vector<char> bytes(size);
            PPR_RETURN_ERROR_ON_FAIL(Editor, device.readBuffer(buffer, 0u, size, bytes.data()));

            std::ofstream file(path + suffix, std::ios::binary);
            file.write(bytes.data(), static_cast<std::streamsize>(size));
            file.close();
            if (not file) return std::make_error_code(std::errc::io_error);
            return {};
        };
        PPR_RETURN_ERROR_ON_FAIL(Editor, dump(stage_buffer, stage_buffer->getDesc().size, ".samples"));
        PPR_RETURN_ERROR_ON_FAIL(Editor, dump(stage_rows, stage_count * 24u, ".rows"));
        PPR_RETURN_ERROR_ON_FAIL(Editor, dump(stage_conic, stage_count * 6u, ".conic"));
        if (mode < 3u) {
            const auto &size = resolved->getDesc().size;
            PPR_RETURN_ERROR_ON_FAIL(Editor, dump(resolve_buffer, 16ull * size.width * size.height, ".resolve"));
        }

        meta.close();
        if (not meta) return std::make_error_code(std::errc::io_error);
        std::filesystem::rename("arm", std::format("done{}", mode));
        return {};
    }
