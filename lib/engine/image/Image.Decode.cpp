module;
#include "pP/Macros.h"

#include <mango/image/image.hpp>
#include <mango/image/compression.hpp>

module engine.image;

import :types;
import :decode;
import :mips;
import engine.core;
import engine.math;

import std;

namespace pP::image {
    PPR_DECLARE_LOG_CATEGORY(Image)

    using pP::make_error_code;

    namespace {
        // ------------------------------------------------------------------
        // source validation
        // ------------------------------------------------------------------

        // Extensions are normalized to Mango's lowercase dot-form (".png"); the
        // decoder is selected by this hint, sRGB never comes from the filename.
        [[nodiscard]] std::string normalizeExtension_(const std::string_view ext) {
            std::string dotted{ext};
            std::ranges::transform(dotted, dotted.begin(), [](const char c) noexcept {
                return static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            });
            if (dotted.empty() or dotted.front() != '.') {
                dotted.insert(dotted.begin(), '.');
            }
            return dotted;
        }

        [[nodiscard]] bool isRgbaSource_(const std::string_view dotted) noexcept {
            return dotted == ".png" or dotted == ".jpg" or dotted == ".jpeg" or dotted == ".ktx2" or dotted == ".dds";
        }

        // ------------------------------------------------------------------
        // parser safety
        // ------------------------------------------------------------------

        // Parser-safety floors (Phase 5 hardening): Mango's image parsers do
        // sequential unchecked reads, so a short input over-reads past the end
        // (ASan container-overflow in ParserPNG::read_IHDR on truncation).
        // Reject below-floor inputs deterministically before the decoder runs.
        [[nodiscard]] std::size_t minInputBytesFor_(const std::string_view dotted) noexcept {
            if (dotted == ".png") {
                return 33u; // signature(8) + len(4) + "IHDR"(4) + data(13) + crc(4)
            }
            if (dotted == ".ktx2") {
                return 80u; // 12-byte magic + fixed header fields
            }
            if (dotted == ".dds") {
                return 128u; // magic(4) + DDS_HEADER(124)
            }
            return 16u; // JPG: SOI marker plus minimal segment presence
        }

        // PNG chunk-chain pre-validation: walks len/type/data/crc links with
        // overflow-safe bounds, requiring IHDR first (len 13, Mango's own rule)
        // and a terminating IEND. Closes length-jump over-reads (a flipped
        // high length byte would otherwise skip past EOF) and truncations.
        // Lenient on chunk types and post-IEND bytes: anything Mango decodes
        // today still validates; only structurally unsound chains reject.
        [[nodiscard]] bool validatePngChunks_(const std::span<const std::byte> bytes) noexcept {
            const std::size_t size = bytes.size();
            if (size < 33u) {
                return false;
            }
            static constexpr std::byte kSignature[8] = {
                std::byte{0x89},
                std::byte{'P'},
                std::byte{'N'},
                std::byte{'G'},
                std::byte{0x0D},
                std::byte{0x0A},
                std::byte{0x1A},
                std::byte{0x0A},
            };
            if (not std::ranges::equal(std::span{bytes.data(), 8u}, std::span{kSignature, 8u})) {
                return false;
            }

            auto readBe32 = [&](const std::size_t off) noexcept {
                u32 value = 0u;
                std::memcpy(&value, bytes.data() + off, sizeof(value));
                return (value >> 24u) | ((value >> 8u) & 0xFF00u) | ((value << 8u) & 0xFF0000u) | (value << 24u);
            };
            auto typeIs = [&](const std::size_t off, const std::string_view want) noexcept {
                for (std::size_t k = 0u; k < 4u; ++k) {
                    if (bytes[off + 4u + k] != static_cast<std::byte>(want[k])) {
                        return false;
                    }
                }
                return true;
            };
            std::size_t off = 8u;
            bool seen_ihdr = false;

            while (true) {
                if (off + 8u > size) {
                    return false;
                }
                const u64 len = readBe32(off);
                // Overflow-safe data+crc fit: len + 12 <= size - off.
                if (len + 12u > static_cast<u64>(size) - static_cast<u64>(off)) {
                    return false;
                }
                if (not seen_ihdr) {
                    if (len != 13u or not typeIs(off, "IHDR")) {
                        return false;
                    }
                    seen_ihdr = true;
                } else if (typeIs(off, "IEND")) {
                    return true;
                }
                off += static_cast<std::size_t>(len) + 12u;
            }
        }

        // ------------------------------------------------------------------
        // mango format mapping
        // ------------------------------------------------------------------

        [[nodiscard]] mango::image::Format rgba8Format_() {
            using mango::image::Format;
            return Format(32, Format::UNORM, Format::RGBA, 8, 8, 8, 8);
        }

        // ------------------------------------------------------------------
        // image buffer and invariant helpers
        // ------------------------------------------------------------------

        // Per-job scratch decode target: allocate -> materialize -> checked mutable
        // view. Returns invalid_argument when the buffer traps trip.
        [[nodiscard]] Expected<mem::MutableBufferView> acquireJobBuffer_(
            mem::UniqueBuffer &job, const std::size_t size_bytes) noexcept {
            job = mem::UniqueBuffer::allocate(size_bytes);
            if (const std::error_code err = job.materialize()) [[unlikely]] {
                return std::unexpected{err};
            }
            if (not job.isMaterialized()) [[unlikely]] {
                return std::unexpected{make_error_code(errc::invalid_argument)};
            }
            Expected<mem::MutableBufferView> view = job.getMutableData();
            if (not view.has_value() or view->size() != size_bytes) [[unlikely]] {
                return std::unexpected{make_error_code(errc::invalid_argument)};
            }
            return view;
        }

        // Freeze a filled job buffer: propagate the moveToShared error, then verify
        // the frozen view is materialized and complete (SharedBuffer has no
        // materialize() observer beyond isMaterialized()).
        [[nodiscard]] Expected<mem::SharedBuffer> freezeJobBuffer_(
            mem::UniqueBuffer &job, const std::size_t size_bytes) noexcept {
            mem::SharedBuffer frozen{};
            if (const std::error_code err = job.moveToShared(&frozen)) [[unlikely]] {
                return std::unexpected{err};
            }
            if (not frozen.isMaterialized() or frozen.getBufferData().size() != size_bytes) [[unlikely]] {
                return std::unexpected{make_error_code(errc::invalid_argument)};
            }
            return frozen;
        }

        [[nodiscard]] bool checkInvariants_(const ImageAsset &asset) noexcept {
            if (asset.m_dimension != EImageDimension::image2d) {
                return false;
            }
            if (asset.m_is_block != (asset.m_tag != EBlockTag::none)) {
                return false;
            }
            if (asset.m_is_srgb != isSrgb(asset.m_format)) {
                return false;
            }
            if (asset.m_tag != blockTagOf(asset.m_format)) {
                return false;
            }
            if (not asset.m_is_block) {
                if (asset.m_block_w != 1u or asset.m_block_h != 1u or asset.m_bytes_per_block != 4u) {
                    return false;
                }
            } else {
                if (asset.m_block_w != blockWidthOf(asset.m_tag) or
                    asset.m_block_h != blockHeightOf(asset.m_tag) or
                    asset.m_bytes_per_block != bytesPerBlockOf(asset.m_tag)) {
                    return false;
                }
            }
            if (asset.m_subresources.size() != asset.m_mip_count) {
                return false;
            }

            // Per-level pitches: single-level decodes check level 0, generated
            // chains check every halved extent (mip chain design, :mips).
            for (u32 level = 0u; level < asset.m_mip_count; ++level) {
                const u32 level_w = mipExtentAt(asset.m_width, level);
                const u32 level_h = mipExtentAt(asset.m_height, level);
                const ImageSubresource &sub = asset.m_subresources[level];
                if (sub.m_row_pitch != rowPitchFor(level_w, asset.m_tag)) {
                    return false;
                }
                if (sub.m_slice_pitch != slicePitchFor(level_w, level_h, asset.m_tag)) {
                    return false;
                }
                if (sub.m_view.getBufferData().size() != static_cast<std::size_t>(sub.m_slice_pitch)) {
                    return false;
                }
            }

            return true;
        }

        // Positive-pitch CPU Y-flip (sampler order); negative-stride Surface views
        // stay CPU-blit-only and never reach uploads.
        [[nodiscard]] std::error_code flipRows_(
            const mem::MutableBufferView pixels, const u64 row_pitch, const u32 height) {
            if (height <= 1u) {
                return std::error_code{};
            }
            const auto stride = static_cast<std::size_t>(row_pitch);
            mem::UniqueBuffer row = mem::UniqueBuffer::scratch(stride);
            Expected<mem::MutableBufferView> tmp = acquireJobBuffer_(row, stride);
            if (not tmp.has_value()) {
                return tmp.error();
            }
            for (u32 y = 0u; y < height / 2u; ++y) {
                std::byte *const top = pixels.data() + static_cast<std::size_t>(y) * stride;
                std::byte *const bottom = pixels.data() + static_cast<std::size_t>(height - 1u - y) * stride;
                std::ranges::copy(std::span<const std::byte>{top, stride}, tmp->begin());
                std::ranges::copy(std::span<const std::byte>{bottom, stride}, top);
                std::ranges::copy(*tmp, bottom);
            }
            return std::error_code{};
        }
    } // namespace

    // ------------------------------------------------------------------
    // rgba8 decoding
    // ------------------------------------------------------------------

    [[nodiscard]] Expected<ImageAsset> decodeToRgba8(
        const mem::SharedBufferView bytes, const std::string_view ext, const ImageDecodeDesc desc,
        const EImageUsage usage) {
        const std::string dotted = normalizeExtension_(ext);
        if (not isRgbaSource_(dotted)) [[unlikely]] {
            PPR_LOG_ONCE(Image, warning, "decode rejected: unsupported extension", {{"ext", dotted}});
            return std::unexpected{make_error_code(errc::invalid_argument)};
        }
        if (bytes.empty()) [[unlikely]] {
            PPR_LOG_ONCE(Image, warning, "decode rejected: empty input", {{"ext", dotted}});
            return std::unexpected{make_error_code(errc::invalid_argument)};
        }
        // Parser-safety gates before decoder construction (see above):
        // below-floor inputs and unsound PNG chains would over-read.
        if (bytes.size_bytes() < minInputBytesFor_(dotted)) [[unlikely]] {
            PPR_LOG_ONCE(
                Image, warning, "decode rejected: input below parser-safety floor",
                {{"ext", dotted}, {"bytes", static_cast<u64>(bytes.size_bytes())},
                    {"floor", static_cast<u64>(minInputBytesFor_(dotted))}});
            return std::unexpected{make_error_code(errc::invalid_argument)};
        }
        if (dotted == ".png" and not validatePngChunks_({bytes.data(), bytes.size_bytes()})) [[unlikely]] {
            PPR_LOG_ONCE(
                Image, warning, "decode rejected: unsound PNG chunk chain",
                {{"bytes", static_cast<u64>(bytes.size_bytes())}});
            return std::unexpected{make_error_code(errc::invalid_argument)};
        }
        // Production limits first: bound header-parse work before the decoder
        // runs, then header claims before any allocation (fail-closed,
        // invalid_argument — never a throw, never a partial asset).
        if (bytes.size_bytes() > desc.m_limits.m_max_input_bytes) [[unlikely]] {
            PPR_LOG_ONCE(
                Image, warning, "decode rejected: input exceeds production cap",
                {{"ext", dotted}, {"bytes", static_cast<u64>(bytes.size_bytes())},
                    {"cap", desc.m_limits.m_max_input_bytes}});
            return std::unexpected{make_error_code(errc::invalid_argument)};
        }

        const mango::ConstMemory mango_mem{reinterpret_cast<const mango::u8 *>(bytes.data()), bytes.size_bytes()};
        mango::image::ImageDecoder decoder{mango_mem, "memory" + dotted};
        if (not decoder.isDecoder()) [[unlikely]] {
            PPR_LOG_ONCE(Image, warning, "decode rejected: no decoder for extension", {{"ext", dotted}});
            return std::unexpected{make_error_code(errc::invalid_argument)};
        }
        const mango::image::ImageHeader header = decoder.header();
        if (header.width <= 0 or header.height <= 0) [[unlikely]] {
            PPR_LOG_ONCE(
                Image, warning, "decode rejected: non-positive header extents",
                {{"ext", dotted}, {"width", header.width}, {"height", header.height}});
            return std::unexpected{make_error_code(errc::invalid_argument)};
        }
        if (header.depth > 1 or header.faces > 1) [[unlikely]] {
            PPR_LOG_ONCE(Image, warning, "decode rejected: volume or face array is deferred", {{"ext", dotted}});
            return std::unexpected{make_error_code(errc::function_not_supported)};
        }
        if (static_cast<u64>(header.width) > desc.m_limits.m_max_width or
            static_cast<u64>(header.height) > desc.m_limits.m_max_height) [[unlikely]] {
            PPR_LOG_ONCE(
                Image, warning, "decode rejected: header exceeds dimension caps",
                {{"ext", dotted}, {"width", static_cast<u64>(header.width)},
                    {"height", static_cast<u64>(header.height)}});
            return std::unexpected{make_error_code(errc::invalid_argument)};
        }
        // sRGB from the header (!header.linear); usage data forces linear.
        const bool is_srgb = usage == EImageUsage::color ? not header.linear : false;
        if (usage == EImageUsage::data and not header.linear) {
            PPR_LOG(
                Image, info, "decode coerces sRGB source to linear for data usage",
                {{"ext", dotted}, {"forced_linear", true}});
        }

        const u32 width = static_cast<u32>(header.width);
        const u32 height = static_cast<u32>(header.height);
        const u64 row_pitch = rowPitchFor(width, EBlockTag::none);

        // u64 compare before narrowing: closes overflow as well as over-limit.
        if (row_pitch * static_cast<u64>(height) > desc.m_limits.m_max_decoded_bytes) [[unlikely]] {
            PPR_LOG_ONCE(
                Image, warning, "decode rejected: unpacked bytes exceed production cap",
                {{"ext", dotted}, {"bytes", row_pitch * static_cast<u64>(height)},
                    {"cap", desc.m_limits.m_max_decoded_bytes}});
            return std::unexpected{make_error_code(errc::invalid_argument)};
        }

        const auto size_bytes = static_cast<std::size_t>(row_pitch * height);

        // One Mango decoder AND one UniqueBuffer per job: decode stages are
        // reentrant and const-thread-safe; frozen SharedBuffers share by value.
        mem::UniqueBuffer job{};
        Expected<mem::MutableBufferView> target = acquireJobBuffer_(job, size_bytes);
        if (not target.has_value()) [[unlikely]] {
            return std::unexpected{target.error()};
        }

        mango::image::ImageDecodeOptions options{};
        options.simd = desc.m_use_simd;
        options.multithread = false;
        const mango::image::Surface surface{
            header.width, header.height, rgba8Format_(), static_cast<std::size_t>(row_pitch), target->data()};
        const bool decoded = [&] {
            try {
                return static_cast<bool>(decoder.decode(surface, options));
            } catch (const std::bad_alloc &) {
                // Allocation failure must reach the application's fatal boundary.
                throw;
            } catch (const std::exception &) {
                return false;
            } catch (...) {
                return false;
            }
        }();
        if (not decoded) [[unlikely]] {
            PPR_LOG_ONCE(Image, warning, "decode rejected: mango decoder failed", {{"ext", dotted}});
            return std::unexpected{make_error_code(errc::invalid_argument)};
        }
        if (desc.m_use_flip_v) {
            if (const std::error_code err = flipRows_(*target, row_pitch, height)) [[unlikely]] {
                return std::unexpected{err};
            }
        }

        Expected<mem::SharedBuffer> frozen = freezeJobBuffer_(job, size_bytes);
        if (not frozen.has_value()) [[unlikely]] {
            return std::unexpected{frozen.error()};
        }

        ImageAsset asset{};
        asset.m_width = width;
        asset.m_height = height;
        asset.m_mip_count = 1u;
        asset.m_dimension = EImageDimension::image2d;
        asset.m_format = is_srgb ? ENativeImageFormat::rgba8_srgb : ENativeImageFormat::rgba8_linear;
        asset.m_tag = EBlockTag::none;
        asset.m_block_w = 1u;
        asset.m_block_h = 1u;
        asset.m_bytes_per_block = 4u;
        asset.m_is_srgb = is_srgb;
        asset.m_is_block = false;
        asset.m_storage = *frozen;
        asset.m_subresources.push_back(
            ImageSubresource{
                .m_view = asset.m_storage.subspan(0u, size_bytes),
                .m_row_pitch = row_pitch,
                .m_slice_pitch = static_cast<u64>(size_bytes),
            });

        PPR_ASSERT(checkInvariants_(asset));
        if (not checkInvariants_(asset)) [[unlikely]] {
            PPR_LOG_ONCE(Image, warning, "decode rejected: asset invariant failed", {{"ext", dotted}});
            return std::unexpected{make_error_code(errc::invalid_argument)};
        }
        return asset;
    }

    // ------------------------------------------------------------------
    // canonical embedded DDS chains
    // ------------------------------------------------------------------

    namespace {
        constexpr std::size_t kDdsHeaderBytes = 148u;

        [[nodiscard]] std::optional<ENativeImageFormat> ddsFormat(const u32 dxgi) noexcept {
            switch (dxgi) {
                case 83u: return ENativeImageFormat::bc5_linear;
                case 98u: return ENativeImageFormat::bc7_linear;
                case 99u: return ENativeImageFormat::bc7_srgb;
                default: return std::nullopt;
            }
        }

        [[nodiscard]] bool validEmbeddedLayout(const EmbeddedChainInfo &info, const std::size_t file_bytes) noexcept {
            if (info.m_width == 0u or
                info.m_height == 0u or
                info.m_width % 4u != 0u or
                info.m_height % 4u != 0u or
                info.m_mip_count != static_cast<u32>(std::bit_width((std::max) (info.m_width, info.m_height))) or
                info.m_payload_offset != kDdsHeaderBytes or
                file_bytes < kDdsHeaderBytes or
                info.m_payload_bytes != file_bytes - kDdsHeaderBytes) {
                return false;
            }

            u64 remaining = info.m_payload_bytes;
            for (u32 level = 0u; level < info.m_mip_count; ++level) {
                const auto size = slicePitchFor(
                    mipExtentAt(info.m_width, level), mipExtentAt(info.m_height, level), info.m_tag);
                if (size > remaining) {
                    return false;
                }

                remaining -= size;
            }

            return remaining == 0u;
        }
    }

    Expected<EmbeddedChainInfo> inspectEmbeddedChain(
        const mem::SharedBufferView bytes, const ENativeImageFormat expected, const ImageDecodeDesc desc) {
        if (bytes.size() < kDdsHeaderBytes or bytes.size() > desc.m_limits.m_max_input_bytes) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(Image, std::errc::invalid_argument);
        }

        // Every read is within the size-checked, 148-byte DX10 header.
        const auto word = [bytes](const std::size_t offset) {
            u32 value{};
            for (u32 i = 0u; i < 4u; ++i) {
                value |= std::to_integer<u32>(bytes[offset + i]) << (i * 8u);
            }

            return value;
        };
        if (word(0u) != 0x20534444u or word(4u) != 124u or word(76u) != 32u) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(Image, std::errc::invalid_argument);
        }

        const auto dimension = word(132u);
        const auto misc = word(136u);
        const auto array_size = word(140u);
        const auto caps2 = word(112u);
        if (word(84u) != 0x30315844u or
            dimension == 2u or
            dimension == 4u or
            (misc & 4u) != 0u or
            (caps2 & (0xfe00u | 0x200000u)) != 0u or
            array_size > 1u or
            desc.m_use_flip_v) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(Image, std::errc::function_not_supported);
        }

        if (word(8u) != 0x000a1007u or
            word(24u) != 0u or
            word(80u) != 4u or
            word(108u) != 0x00401008u or
            caps2 != 0u or
            dimension != 3u or
            misc != 0u or
            array_size != 1u or
            word(144u) != 0u) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(Image, std::errc::invalid_argument);
        }

        const auto zero = [](const std::byte byte) { return byte == std::byte{}; };
        if (not std::ranges::all_of(bytes.subspan(32u, 44u), zero) or
            not std::ranges::all_of(bytes.subspan(88u, 20u), zero) or
            not std::ranges::all_of(bytes.subspan(116u, 12u), zero)) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(Image, std::errc::invalid_argument);
        }

        const auto format = ddsFormat(word(128u));
        if (not format) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(Image, std::errc::function_not_supported);
        }

        const EmbeddedChainInfo info{
            .m_width = word(16u),
            .m_height = word(12u),
            .m_mip_count = word(28u),
            .m_format = *format,
            .m_tag = blockTagOf(*format),
            .m_payload_offset = kDdsHeaderBytes,
            .m_payload_bytes = bytes.size() - kDdsHeaderBytes};
        if (*format != expected or
            info.m_width > desc.m_limits.m_max_width or
            info.m_height > desc.m_limits.m_max_height or
            info.m_payload_bytes > desc.m_limits.m_max_decoded_bytes or
            word(20u) != slicePitchFor(info.m_width, info.m_height, info.m_tag) or
            not validEmbeddedLayout(info, bytes.size())) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(Image, std::errc::invalid_argument);
        }

        return info;
    }

    Expected<ImageAsset> decodeEmbeddedChain(
        const mem::SharedBufferView bytes, const EmbeddedChainInfo &info, const IContext &context) {
        PPR_RETURN_UNEXPECTED_ON_FAIL(Image, context.error());
        const bool supported = info.m_format == ENativeImageFormat::bc5_linear or
                               info.m_format == ENativeImageFormat::bc7_linear or
                               info.m_format == ENativeImageFormat::bc7_srgb;
        if (not supported or info.m_tag != blockTagOf(info.m_format) or not validEmbeddedLayout(info, bytes.size())) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(Image, std::errc::invalid_argument);
        }

        const auto payload_bytes = static_cast<std::size_t>(info.m_payload_bytes);
        mem::UniqueBuffer job;
        const auto target = acquireJobBuffer_(job, payload_bytes);
        PPR_RETURN_UNEXPECTED_ON_FAIL(Image, target);

        ImageAsset asset{};
        asset.m_width = info.m_width;
        asset.m_height = info.m_height;
        asset.m_mip_count = info.m_mip_count;
        asset.m_block_w = blockWidthOf(info.m_tag);
        asset.m_block_h = blockHeightOf(info.m_tag);
        asset.m_bytes_per_block = bytesPerBlockOf(info.m_tag);
        asset.m_format = info.m_format;
        asset.m_tag = info.m_tag;
        asset.m_is_srgb = isSrgb(info.m_format);
        asset.m_is_block = true;
        asset.m_subresources.reserve(info.m_mip_count);

        const auto payload = bytes.subspan(kDdsHeaderBytes);
        std::size_t offset = 0u;
        for (u32 level = 0u; level < info.m_mip_count; ++level) {
            PPR_RETURN_UNEXPECTED_ON_FAIL(Image, context.error());
            const auto width = mipExtentAt(info.m_width, level);
            const auto height = mipExtentAt(info.m_height, level);
            const auto slice = slicePitchFor(width, height, info.m_tag);
            const auto size = static_cast<std::size_t>(slice);

            std::memcpy(target->data() + offset, payload.data() + offset, size);
            asset.m_subresources.push_back({.m_row_pitch = rowPitchFor(width, info.m_tag), .m_slice_pitch = slice});
            offset += size;
        }

        PPR_RETURN_UNEXPECTED_ON_FAIL(Image, context.error());
        auto frozen = freezeJobBuffer_(job, payload_bytes);
        PPR_RETURN_UNEXPECTED_ON_FAIL(Image, frozen);
        asset.m_storage = std::move(*frozen);

        offset = 0u;
        for (auto &subresource: asset.m_subresources) {
            const auto size = static_cast<std::size_t>(subresource.m_slice_pitch);
            subresource.m_view = asset.m_storage.subspan(offset, size);
            offset += size;
        }

        return asset;
    }

    // ------------------------------------------------------------------
    // coarsest BC7 sample
    // ------------------------------------------------------------------

    Expected<std::array<u8, 3u>> decodeBc7TailRgb(const ImageAsset &asset) {
        const auto count = static_cast<u32>(std::bit_width((std::max) (asset.m_width, asset.m_height)));
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            Image, blockTagOf(asset.m_format) == EBlockTag::bc7 and asset.m_mip_count == count
                       ? std::error_code{}
                       : std::make_error_code(std::errc::invalid_argument));
        PPR_RETURN_UNEXPECTED_ON_FAIL(Image, validateMipChainLayout(asset));

        const auto bytes = asset.m_subresources.back().m_view.getBufferData();
        const mango::image::TextureCompression codec{mango::image::TextureCompression::BPTC_RGBA_UNORM};
        std::array<u8, 4u * 4u * 4u> pixels{};
        const mango::image::Surface destination{4, 4, codec.format, 16u, pixels.data()};
        const auto decoded = codec.decompress(
            destination, mango::ConstMemory{reinterpret_cast<const mango::u8 *>(bytes.data()), bytes.size()});
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            Image, decoded ? std::error_code{} : std::make_error_code(std::errc::invalid_argument));

        return std::array{pixels[0u], pixels[1u], pixels[2u]};
    }
}
