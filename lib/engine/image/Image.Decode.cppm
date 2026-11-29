module;
export module engine.image:decode;

import :types;
import engine.core;
import engine.math;

import std;

// ------------------------------------------------------------------
// image decoding interface
// ------------------------------------------------------------------

// Synchronous thread-safe decode (PNG/JPG/KTX2/DDS via Mango Bitmap).
// Mango stays PRIVATE to the matching .cpp —
// never exported here, so image -> rhi leaks are impossible at the boundary.

export namespace pP::image {
    // ------------------------------------------------------------------
    // rgba8 decoding
    // ------------------------------------------------------------------

    // Decodes any SUPPORTED source to RGBA8. sRGB follows the Mango header
    // (!header.linear); usage color trusts the header, usage data forces linear —
    // never from the filename. Y-flip (when requested) is a positive-pitch CPU
    // blit; uploads always emit positive-pitch rows in sampler order.
    [[nodiscard]] Expected<ImageAsset> decodeToRgba8(
        mem::SharedBufferView bytes, std::string_view ext, ImageDecodeDesc desc, EImageUsage usage);

    // ------------------------------------------------------------------
    // canonical embedded DDS chains
    // ------------------------------------------------------------------

    struct EmbeddedChainInfo {
        u32 m_width{}, m_height{}, m_mip_count{};
        ENativeImageFormat m_format{};
        EBlockTag m_tag{};
        u64 m_payload_offset{}, m_payload_bytes{};
    };

    [[nodiscard]] Expected<EmbeddedChainInfo> inspectEmbeddedChain(
        mem::SharedBufferView bytes, ENativeImageFormat expected, ImageDecodeDesc desc);
    [[nodiscard]] Expected<ImageAsset> decodeEmbeddedChain(
        mem::SharedBufferView bytes, const EmbeddedChainInfo &info, const IContext &context);

    // ------------------------------------------------------------------
    // coarsest BC7 sample
    // ------------------------------------------------------------------

    /// Decode RGB from the logical 1x1 tail of a complete BC7 chain, without applying transfer.
    [[nodiscard]] Expected<std::array<u8, 3u>> decodeBc7TailRgb(const ImageAsset &asset);
}
