module;

export module engine.physics:chunk_colliders;

import :scene;
import engine.core;
import std;

export namespace pP::physics {
    // ------------------------------------------------------------------
    // terrain collider grid and inputs
    // ------------------------------------------------------------------

    struct ColliderChunkPos {
        i32 m_x{};
        i32 m_y{};

        [[nodiscard]] constexpr auto operator<=>(const ColliderChunkPos &) const noexcept = default;
    };

    struct ColliderGridGeometry {
        float m_cell_size_m{1.0f};
        float m_origin_x_m{};
        float m_origin_y_m{};
        // The case atlas uses protected-solid samples outside this half-open domain.
        u32 m_width_cells{};
        u32 m_height_cells{};
    };

    struct ColliderBlockPos {
        i32 m_x{};
        i32 m_y{};

        [[nodiscard]] constexpr auto operator<=>(const ColliderBlockPos &other) const noexcept {
            return std::tie(m_y, m_x) <=> std::tie(other.m_y, other.m_x);
        }

        [[nodiscard]] constexpr bool operator==(const ColliderBlockPos &) const noexcept = default;
    };

    struct ColliderDualChange {
        i32 m_x{};
        i32 m_y{};
    };

    // ------------------------------------------------------------------
    // materialised chains
    // ------------------------------------------------------------------

    class ChunkColliders {
        struct StoredChain {
            std::vector<ChainPoint> m_points;
            ChainPoint m_before{};
            ChainPoint m_after{};
            bool m_loop{};
        };

        std::map<ColliderBlockPos, std::vector<ChainHandle>> m_chains;
        std::map<ColliderBlockPos, std::vector<StoredChain>> m_shapes;
        std::vector<ColliderBlockPos> m_active_blocks;
        ColliderGridGeometry m_geometry{};

        [[nodiscard]] std::error_code replaceBlock(
            Scene &scene, ColliderBlockPos block, std::vector<StoredChain> desired);

    public:
        ChunkColliders() noexcept = default;

        /// Install a bounded world metric before admitting any body or terrain work.
        [[nodiscard]] static Expected<ChunkColliders> install(ColliderGridGeometry geometry);

        ChunkColliders(const ChunkColliders &) = delete;
        ChunkColliders &operator=(const ChunkColliders &) = delete;

        ChunkColliders(ChunkColliders &&) noexcept = default;
        ChunkColliders &operator=(ChunkColliders &&) noexcept = default;

        /// Appends all native chunks touched by the body's next-step swept bounds.
        /// Callers may supply existing interest; refreshBlocks deduplicates block owners.
        [[nodiscard]] std::error_code appendSweptInterest(
            const Scene &scene, BodyHandle body, u32 chunk_edge, std::vector<ColliderChunkPos> &interest) const;

        // block refresh:
        /// Current packed dual cases (one nibble per biased row-major dual); dirty lists every
        /// changed case. Interest contains native chunk coordinates, not block coordinates.
        /// The caller closes terrain readers before refresh and steps only after success.
        /// If mutation fails, abandon this terrain update; do not publish or step the Scene.
        [[nodiscard]] std::error_code refreshBlocks(
            Scene &scene, std::span<const u32> case_words, std::span<const ColliderDualChange> dirty,
            std::span<const ColliderChunkPos> interest, u32 chunk_edge);

        // queries:
        /// Borrowed deduplicated block interest in row-major order, valid until the next refresh.
        [[nodiscard]] std::span<const ColliderBlockPos> activeBlocks() const noexcept;

        [[nodiscard]] std::size_t chainCount(ColliderBlockPos block) const noexcept;

        /// Borrowed ordered polyline and ghost payload, valid until the next mutation.
        [[nodiscard]] std::optional<ChainDefinition> blockChain(
            ColliderBlockPos block, std::size_t ordinal) const noexcept;

        /// Observation only; the cache retires materialised block handles.
        [[nodiscard]] std::optional<ChainHandle> blockChainHandle(
            ColliderBlockPos block, std::size_t ordinal) const noexcept;
    };
}
