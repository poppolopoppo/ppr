module;

module engine.app;

import :frame.picture_source;
import :renderer.post_process_pass;
import :renderer.types;

import std;

namespace pP {
    // ------------------------------------------------------------------
    // picture-source priority
    // ------------------------------------------------------------------

    PictureDecision selectPictureSource(
        const FrameOffer &offer, const DesiredPicture &desired, const OwnerAvailability &available) noexcept {
        if (const auto *const screen = std::get_if<NoWorldScreen>(&offer)) {
            switch (screen->m_reason) {
                case ENoWorldReason::loading: return std::unexpected(PictureAbsence::Loading);
                case ENoWorldReason::unbound: return std::unexpected(PictureAbsence::NoWorld);
                case ENoWorldReason::ui_screen: return std::unexpected(PictureAbsence::SurfaceOnly);
            }
            std::unreachable();
        }

        const auto &world = std::get<WorldOffer>(offer);
        const auto *const live = std::get_if<LiveInputPermit>(&world.m_access);
        const auto *const redraw = std::get_if<ReleasedRedrawPermit>(&world.m_access);
        if (live and available.m_live_ready) {
            return LiveAB{{*live}};
        }

        if (available.m_accepted and available.m_overlay_compatible) {
            const auto &accepted = *available.m_accepted;
            const auto &source = accepted.m_source;
            const auto &boundary = source.m_content.m_boundary;
            // Only a validated writer permit can advance the accepted sample.
            // With no backing, C remains a safe fallback even during motion.
            const bool advance = world.m_advance_motion and
                                 source.m_motion_pending and
                                 redraw and
                                 available.m_released == redraw->m_scene and
                                 redraw->m_scene.m_content.scope() == world.m_scope;
            if (not advance and
                boundary and
                boundary->isBound() and
                boundary->scope() == world.m_scope and
                (not live or boundary->m_released_sequence <= live->m_boundary.m_released_sequence) and
                (not redraw or
                    (source.m_released_scene == redraw->m_scene and *boundary == redraw->m_scene.m_content)) and
                source.m_key == desired.m_key) {
                return RetainedB{accepted.m_picture};
            }
        }

        if (const auto &scene = available.m_released;
            scene and
            scene->m_content.scope() == world.m_scope and
            ((live and scene->matches(live->m_boundary)) or (redraw and *scene == redraw->m_scene))) {
            return ReleasedAB{{*scene, desired.m_camera, desired.m_key.m_grid}};
        }

        return std::unexpected(PictureAbsence::WorldPictureUnavailable);
    }
}
