module;
#include "pP/Macros.h"

module engine.image;

import :texture;
import :types;
import engine.asset;
import engine.core;
import std;

namespace pP::image {
    using pP::make_error_code;

    // ------------------------------------------------------------------
    // descriptor and role validation
    // ------------------------------------------------------------------

    std::optional<ENativeImageFormat> expectedTextureFormat(const ETextureRole role) noexcept {
        switch (role) {
            case ETextureRole::colour: return ENativeImageFormat::bc7_srgb;
            case ETextureRole::normal: return ENativeImageFormat::bc5_linear;
            case ETextureRole::surface: return ENativeImageFormat::bc7_linear;
        }

        return std::nullopt;
    }

    std::error_code validateTextureDescriptor(const TextureDescriptor &descriptor) noexcept {
        const std::string_view source = descriptor.m_source;
        if (descriptor.m_schema_version != 1u or
            not expectedTextureFormat(descriptor.m_role) or
            source.size() > 1024u or
            not source.ends_with(".dds") or
            source.find_first_of("\\:") != std::string_view::npos or
            source.find('\0') != std::string_view::npos) {
            PPR_RETURN_ERROR_ON_FAIL(Image, std::errc::invalid_argument);
        }

        for (const auto segment: source | std::views::split('/')) {
            const std::string_view part{segment};
            if (part.empty() or part == "." or part == ".." or part == ".dds") {
                PPR_RETURN_ERROR_ON_FAIL(Image, std::errc::invalid_argument);
            }
        }

        return {};
    }

    // ------------------------------------------------------------------
    // owned definition-only texture catalog
    // ------------------------------------------------------------------

    Expected<TextureCatalog> TextureCatalog::importDefinitions(
        const asset::PackSet &packs, config::Diagnostics &diagnostics) {
        const auto reader = [&](const asset::IndexedAsset &entry, config::Diagnostics &local) {
            return packs.readDescriptor(entry.m_key, entry.m_kind, local);
        };

        return importDefinitions(packs, reader, diagnostics);
    }

    Expected<TextureCatalog> TextureCatalog::importDefinitions(
        const asset::PackSet &packs, const asset::DescriptorReader reader, config::Diagnostics &diagnostics) {
        const hal::ProfileScope scope{"Image.Texture.ImportDefinitions"};
        TextureCatalog result;

        for (const auto &entry: packs.assets()) {
            if (entry.m_kind != kTextureAssetKind) {
                continue;
            }

            auto imported = asset::importDescriptor<TextureDescriptor>(
                packs, entry.m_key, kTextureAssetKind, reader, diagnostics);
            PPR_RETURN_UNEXPECTED_ON_FAIL(Image, imported);

            const auto &descriptor = imported->m_value;
            const auto error = validateTextureDescriptor(descriptor);
            if (error) {
                diagnostics.add(
                    imported->m_source.m_path.string(), "source", "Expected a normalized DDS source", error);
                PPR_RETURN_UNEXPECTED_ON_FAIL(Image, error);
            }

            auto source = packs.containedPath(entry.m_name.m_pack, descriptor.m_source, diagnostics);
            PPR_RETURN_UNEXPECTED_ON_FAIL(Image, source);

            result.m_definitions.push_back({std::move(*imported), std::move(*source), TextureId{*entry.m_key}});
        }

        return result;
    }

    std::span<const TextureDefinition> TextureCatalog::definitions() const noexcept {
        return m_definitions;
    }

    const TextureDefinition *TextureCatalog::find(const TextureId id) const noexcept {
        const auto found = std::ranges::find_if(m_definitions, [&](const auto &entry) { return *entry.m_id == *id; });
        return found == m_definitions.end() ? nullptr : std::addressof(*found);
    }
}
