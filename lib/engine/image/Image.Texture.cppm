module;
#include "pP/Macros.h"

export module engine.image:texture;

import :types;
import engine.asset;
import engine.core;
import std;

export namespace pP::image {
    // ------------------------------------------------------------------
    // named texture descriptors
    // ------------------------------------------------------------------

    struct TextureIdTag;
    using TextureId = Numeric<u64, TextureIdTag>;

    inline constexpr std::string_view kTextureAssetKind = "image.texture";
    inline constexpr u32 kTextureProcessorVersion = 2u;

    enum class ETextureRole : u8 {
        colour,
        normal,
        surface
    };

    struct TextureDescriptor {
        std::string m_source{};
        u32 m_schema_version{};
        ETextureRole m_role{static_cast<ETextureRole>(0xffu)};

        [[nodiscard]] static constexpr auto describe() {
            using namespace config;
            return std::tuple{
                field(
                    &TextureDescriptor::m_schema_version, asset::metadata("schema_version"), Range{1u, 1u},
                    EPresence::required),
                field(
                    &TextureDescriptor::m_source, asset::metadata("source"), StringDomain{1024u, false},
                    EPresence::required),
                field(
                    &TextureDescriptor::m_role, asset::metadata("role"),
                    EnumDomain<ETextureRole, 3>{
                        {EnumEntry{ETextureRole::colour, "colour"}, EnumEntry{ETextureRole::normal, "normal"},
                            EnumEntry{ETextureRole::surface, "surface"}}},
                    EPresence::required)};
        }
    };

    /// Checks the descriptor's lexical contract. Pack resolution checks filesystem containment separately.
    [[nodiscard]] std::error_code validateTextureDescriptor(const TextureDescriptor &descriptor) noexcept;
    [[nodiscard]] std::optional<ENativeImageFormat> expectedTextureFormat(ETextureRole role) noexcept;

    struct TextureDefinition {
        asset::Imported<TextureDescriptor> m_descriptor{};
        std::filesystem::path m_source_path{};
        TextureId m_id{};
    };

    // ------------------------------------------------------------------
    // owned definition-only texture catalog
    // ------------------------------------------------------------------

    class TextureCatalog {
        Array<TextureDefinition> m_definitions{};

        TextureCatalog() = default;

    public:
        /// Imports descriptors and checks source containment without opening binary sources.
        [[nodiscard]] static Expected<TextureCatalog> importDefinitions(
            const asset::PackSet &packs, config::Diagnostics &diagnostics);

        [[nodiscard]] static Expected<TextureCatalog> importDefinitions(
            const asset::PackSet &packs, asset::DescriptorReader reader, config::Diagnostics &diagnostics);

        /// Observers remain valid only while this immutable catalog stays at its current address.
        [[nodiscard]] std::span<const TextureDefinition> definitions() const noexcept;
        [[nodiscard]] const TextureDefinition *find(TextureId id) const noexcept;
    };
}
