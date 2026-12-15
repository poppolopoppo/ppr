module;
#include "pP/Macros.h"
#include <cerrno>

module game.application;
import :world_acceptance;
import engine.app;
import engine.asset;
import engine.core;
import engine.matter;
import engine.sim;
import game.colony.content;
import game.colony.content.authoring;
import game.colony.driver;
import game.colony.matter;
import game.colony.smoke;
import game.colony.worldgen;
import game.colony.worldgen_preview;
import game.config;
import std;

namespace demo {
    using namespace pP;
    PPR_DECLARE_LOG_CATEGORY(Demo)

    // ------------------------------------------------------------------
    // diagnostic matter snapshot
    // ------------------------------------------------------------------

    // Test-only companion to the final-frame capture. The live rows are the
    // only evidence that can reproduce a solver-side defect at the same state
    // the renderer presented, so keep the format deliberately trivial.
    struct LiveMatterHeader {
        std::array<char, 8u> m_magic{{'P', 'P', 'R', 'M', 'A', 'T', 'T', 'R'}};
        u32 m_version{2u};
        u32 m_gpu_count{};
        u32 m_record_count{};
        u32 m_gpu_row_size{};
        u32 m_record_row_size{};
        u32 m_world_edge{};
        double m_cell_metres{};
    };

    static_assert(sizeof(LiveMatterHeader) == 40u);

    [[nodiscard]] Expected<bool> pinReproTarget(
        game::GameAutomation &automation, const colony::ColonyDriver &driver, const TimePoint now) {
        if (not automation.m_repro_ticks or
            automation.m_repro_target or
            driver.tickCount() < *automation.m_repro_ticks) {
            return false;
        }

        const auto *const world = driver.preparedWorld();
        if (not world or not colony::isLightingLabProfile(world->descriptor().m_profile)) {
            return false;
        }

        const auto boundary = driver.releasedBoundary();
        const auto view = driver.particleView();
        PPR_RETURN_UNEXPECTED_ON_FAIL(
            Demo, boundary and
                          view and
                          driver.tickCount() == *automation.m_repro_ticks and
                          view->m_joint_tick == driver.tickCount()
                      ? std::error_code{}
                      : std::make_error_code(std::errc::state_not_recoverable));

        automation.m_repro_target = game::ReproTarget{
            *boundary, {view->m_world, view->m_publication, view->m_terrain_revision, view->m_joint_tick},
            now + std::chrono::seconds{8}};
        return true;
    }

    [[nodiscard]] static std::error_code writeReproSidecar(
        const std::filesystem::path &sidecar, const colony::MatterState &state) {
        const LiveMatterHeader header{
            .m_gpu_count = static_cast<u32>(state.m_particles.size()),
            .m_record_count = static_cast<u32>(state.m_records.size()),
            .m_gpu_row_size = static_cast<u32>(sizeof(matter::GpuParticle)),
            .m_record_row_size = static_cast<u32>(sizeof(sim::MatterParticle)),
            .m_world_edge = state.m_world_edge,
            .m_cell_metres = state.m_cell_metres};

        const auto streamError = [] {
            return errno ? std::error_code{errno, std::generic_category()} : std::make_error_code(std::errc::io_error);
        };

        errno = 0;
        std::ofstream stream{sidecar, std::ios::binary | std::ios::noreplace};
        PPR_RETURN_ERROR_ON_FAIL(Demo, stream ? std::error_code{} : streamError());

        errno = 0;
        stream.write(reinterpret_cast<const char *>(&header), sizeof(header));
        stream.write(
            reinterpret_cast<const char *>(state.m_particles.data()),
            static_cast<std::streamsize>(state.m_particles.size() * sizeof(matter::GpuParticle)));
        stream.write(
            reinterpret_cast<const char *>(state.m_records.data()),
            static_cast<std::streamsize>(state.m_records.size() * sizeof(sim::MatterParticle)));
        stream.flush();
        const auto write_error = stream ? std::error_code{} : streamError();

        errno = 0;
        stream.close();
        const auto error = write_error ? write_error : (stream ? std::error_code{} : streamError());
        if (error) {
            std::error_code removal{};
            std::filesystem::remove(sidecar, removal);
            if (removal) {
                PPR_LOG(Demo, error, "incomplete repro sidecar removal failed", {{"error", removal.message()}});
            }

            PPR_RETURN_ERROR_ON_FAIL(Demo, error);
        }

        return {};
    }

    [[nodiscard]] std::error_code writeReproCapture(
        const std::filesystem::path &path, const RenderFrameResult &frame, const game::ReproTarget &target,
        const colony::ColonyDriver *const driver, const ITimerClock &clock) {
        const auto &particles = target.m_particles;
        const auto failure = [&](const char *const stage, const std::error_code error) {
            PPR_LOG(
                Demo, error, "repro capture failed",
                {{"stage", stage}, {"tick", particles.m_joint_tick}, {"publication", particles.m_publication},
                    {"world", particles.m_world.m_world_generation}, {"error", error.message()}});
            return error;
        };

        if (const auto error = target.checkSource(driver, clock.now())) {
            PPR_RETURN_ERROR_ON_FAIL(Demo, failure("source", error));
        }

        if (frame.m_world_boundary != target.m_boundary or frame.m_presented_particles != particles) {
            PPR_RETURN_ERROR_ON_FAIL(
                Demo, failure("presentation", std::make_error_code(std::errc::state_not_recoverable)));
        }

        const auto *const snapshot = driver->matterState();
        const colony::MatterIdentity identity{
            particles.m_world.m_world_generation, particles.m_publication, particles.m_terrain_revision};
        if (not snapshot or
            snapshot->m_identity != identity or
            driver->particleSnapshotTick() != particles.m_joint_tick or
            snapshot->m_particles.size() != snapshot->m_records.size()) {
            PPR_RETURN_ERROR_ON_FAIL(Demo, failure("snapshot", std::make_error_code(std::errc::state_not_recoverable)));
        }

        auto sidecar = path;
        sidecar.replace_extension(".pprbasin");
        if (sidecar == path) {
            PPR_RETURN_ERROR_ON_FAIL(Demo, failure("alias", std::make_error_code(std::errc::invalid_argument)));
        }

        // Exclusive creation rejects pre-existing aliases, including hard links.
        if (const auto error = writeSurfacePng(*frame.m_surface_pixels, path, ESurfacePngWriteMode::exclusive)) {
            PPR_RETURN_ERROR_ON_FAIL(Demo, failure("png", error));
        }

        if (const auto error = writeReproSidecar(sidecar, *snapshot)) {
            PPR_RETURN_ERROR_ON_FAIL(Demo, failure("sidecar", error));
        }

        if (clock.now() >= target.m_deadline) {
            PPR_RETURN_ERROR_ON_FAIL(Demo, failure("deadline", std::make_error_code(std::errc::timed_out)));
        }

        return {};
    }

    // ------------------------------------------------------------------
    // headless worldgen validation
    // ------------------------------------------------------------------

    int reportWorldgenFailure(
        const std::string_view operation, const std::error_code error, const config::Diagnostics &diagnostics) {
        std::cerr << "[worldgen] " << operation << error.message() << '\n';
        for (const auto &entry: diagnostics.entries()) {
            std::cerr << std::string_view{entry.m_location}.substr(0u, 1024u) << ": "
                      << std::string_view{entry.m_property}.substr(0u, 256u) << ": "
                      << std::string_view{entry.m_message}.substr(0u, 1024u) << '\n';
        }

        if (diagnostics.omittedCount() != 0u) {
            std::cerr << "[worldgen] " << diagnostics.omittedCount() << " further diagnostics omitted\n";
        }

        return 1;
    }

    [[nodiscard]] Expected<std::shared_ptr<const colony::ContentPresentation>> prepareWorldgenPresentation(
        const std::shared_ptr<const colony::ContentCatalog> &catalog, const asset::RequestGeneration generation,
        config::Diagnostics &diagnostics) {
        auto request = colony::ContentPresentationRequest::start(
            catalog, generation, context::background(), diagnostics);
        PPR_RETURN_UNEXPECTED_ON_FAIL(Demo, request);

        auto presentation = request->finish(diagnostics);
        PPR_RETURN_UNEXPECTED_ON_FAIL(Demo, presentation);
        return presentation;
    }

    int runWorldgenValidation(const game::GameSettings &settings) {
        pP::config::Diagnostics content_diagnostics{64u};
        auto catalog = [&]() -> Expected<colony::ContentDraftValidation> {
            auto roots = game::loadWorldgenRoots(settings, content_diagnostics);
            PPR_RETURN_UNEXPECTED_ON_FAIL(Demo, roots);
            auto source = colony::loadContentSourceSet(*roots, content_diagnostics);
            PPR_RETURN_UNEXPECTED_ON_FAIL(Demo, source);

            return colony::validateContentDraft(
                *source, colony::worldCompileParameters(settings.m_map_size), content_diagnostics, nullptr,
                settings.m_worldgen_profile);
        }();
        if (not catalog) {
            return reportWorldgenFailure({}, catalog.error(), content_diagnostics);
        }

        const auto selected = catalog->m_selected;
        const auto profile = selected->worlds().front().m_key;
        const asset::RequestGeneration generation{1u};

        if (settings.m_command == game::EGameCommand::validate_worldgen and not settings.m_worldgen_output) {
            const auto plan = colony::compileWorldPlan(*selected, profile, settings.m_worldgen_seed);
            if (not plan) {
                std::cerr << "[worldgen] Compilation failed: " << plan.error().message() << '\n';
                return 1;
            }

            const auto presentation = prepareWorldgenPresentation(selected, generation, content_diagnostics);
            if (not presentation) {
                return reportWorldgenFailure("Image preparation failed: ", presentation.error(), content_diagnostics);
            }

            std::println(
                "Worldgen definitions validated across {} packs; selected World {} numeric fingerprint {:016x}; prepared {} textures",
                catalog->m_definitions->packs().packs().size(), profile, *selected->contentFingerprint(),
                (*presentation)->textures().size());
            return 0;
        }

        auto &chunks = parallel::backgroundPool();
        auto prepared = colony::prepareWorld(
            selected, profile, settings.m_worldgen_seed, ITimerClock::steady(), {.m_scheduler = &chunks});
        if (not prepared) {
            std::cerr << "[worldgen] Generation failed: " << prepared.error().message() << '\n';
            return 1;
        }
        const auto &content = prepared->catalog();
        const auto &world = prepared->generated();
        std::println(
            "Worldgen pack {} validated: {} materials, {} biomes, {} features, {} selected World, {} texture definitions; numeric fingerprint {:016x}",
            content.packId(), content.materials().size(), content.biomes().size(), content.features().size(),
            content.worlds().size(), content.textureDefinitions().size(), prepared->descriptor().m_content_fingerprint);
        std::println(
            "Seed {:016x}; terrain {:016x}; output {:016x}; {} sites, {} features, {} matter regions, {} spans; grid payload {} bytes",
            settings.m_worldgen_seed, world.m_report.m_terrain_checksum, world.m_report.m_output_checksum,
            world.m_layout.sites().size(), world.m_geometry.m_instances.size(), world.m_matter.m_regions.size(),
            world.m_matter.m_span_count, world.m_report.m_grid_payload_bytes);
        for (u32 phase = 0u; phase < world.m_report.m_phase_times.size(); ++phase) {
            std::println("Phase {}: {:.6f} seconds", phase + 1u, time::seconds(world.m_report.m_phase_times[phase]));
        }
        if (settings.m_worldgen_output) {
            const auto error = colony::exportWorldDiagnostics(
                content, world, prepared->descriptor(), *settings.m_worldgen_output);
            if (error) {
                std::cerr << "[worldgen] Diagnostic export failed: " << error.message() << '\n';
                return 1;
            }
            std::println("Flat world diagnostics exported to {}", *settings.m_worldgen_output);
        }
        if (settings.m_worldgen_gpu_output) {
            auto presentation = prepareWorldgenPresentation(prepared->catalogOwner(), generation, content_diagnostics);
            if (not presentation) {
                return reportWorldgenFailure("Image preparation failed: ", presentation.error(), content_diagnostics);
            }

            if (const auto error = prepared->attachPresentation(std::move(*presentation), generation)) {
                std::cerr << "[worldgen] Presentation identity mismatch: " << error.message() << '\n';
                return 1;
            }

            const auto &descriptor = prepared->descriptor();
            const auto start = world.m_start;
            const auto identity = std::format(
                "profile={} seed={:016x} numeric_fingerprint={:016x} presentation_fingerprint={:016x}\n",
                descriptor.m_profile, descriptor.m_seed, descriptor.m_content_fingerprint,
                prepared->presentation()->fingerprint());
            auto driver = std::make_unique<colony::ColonyDriver>();
            const auto init_error = driver->initPrepared(
                {.m_seed = descriptor.m_seed,
                    .m_agent_count = 1u,
                    .m_world_generation = 1u,
                    .m_world_edge = descriptor.m_world_edge},
                std::move(*prepared));
            if (init_error) {
                // Preserve initialization failure while attempting partial driver cleanup.
                PPR_LOG_WARNING_ON_FAIL(Demo, driver->shutdown());
                std::cerr << "[worldgen] Capture session failed: " << init_error.message() << '\n';
                return 1;
            }
            const auto error = colony::captureWorldGpuCloseups(
                std::move(driver), start.m_spawn_x_m, start.m_floor_y_m, identity, *settings.m_worldgen_gpu_output);
            if (error) {
                std::cerr << "[worldgen] GPU capture failed: " << error.message() << '\n';
                return 1;
            }
            std::println("GPU closeups exported to {}", *settings.m_worldgen_gpu_output);
        }
        return 0;
    }

}
