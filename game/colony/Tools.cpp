module;
#include "pP/Macros.h"

module game.colony.tools;

import engine.core;
import std;

namespace pP::colony {
    PPR_DEFINE_LOG_CATEGORY(ColonyTools, info, none)

    // ------------------------------------------------------------------
    // settings validation
    // ------------------------------------------------------------------

    std::error_code validateToolSettings(const ToolSettings &settings) {
        if (settings.m_spawn_material.empty() or
            not std::isfinite(settings.m_radius_m) or
            settings.m_radius_m < 1.0 / 3.0 or
            settings.m_radius_m > 32.0 or
            not std::isfinite(settings.m_acceleration_m_s2) or
            settings.m_acceleration_m_s2 < 0.0 or
            settings.m_acceleration_m_s2 > 1000.0 or
            settings.m_spawn_count == 0u or
            settings.m_spawn_count > 4096u) {
            PPR_RETURN_ERROR_ON_FAIL(ColonyTools, std::errc::invalid_argument);
        }

        return {};
    }

    // ------------------------------------------------------------------
    // Terrain stroke continuity
    // ------------------------------------------------------------------

    TerrainInput TerrainGesture::begin(TerrainStrokeCommand command, const bool continuous) noexcept {
        PPR_ASSERT(not m_command);
        command.m_stroke = ++m_next;
        m_command = command;
        m_continuous = continuous;
        return {command, ETerrainInput::begin};
    }

    std::optional<TerrainInput> TerrainGesture::track(const std::optional<TerrainBrushPoint> point) noexcept {
        if (not m_continuous) {
            return {};
        }

        auto &command = *m_command;
        if (not point) {
            if (not command.m_stroke) {
                return {};
            }

            // End the segment, retaining the captured brush for re-entry.
            const TerrainInput release{command, ETerrainInput::release};
            command.m_stroke = 0u;
            return release;
        }

        if (command.m_stroke and command.m_point == *point) {
            return {};
        }

        command.m_point = *point;
        if (not command.m_stroke) {
            command.m_stroke = ++m_next;
            return TerrainInput{command, ETerrainInput::begin};
        }

        return TerrainInput{command, ETerrainInput::move};
    }

    std::optional<TerrainStrokeCommand> TerrainGesture::finish() noexcept {
        m_continuous = false;
        const auto command = std::exchange(m_command, std::nullopt);
        return command and command->m_stroke ? command : std::nullopt;
    }
}
