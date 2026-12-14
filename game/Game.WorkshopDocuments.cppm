module;

export module game.application:workshop_documents;

import engine.app;
import engine.core;
import :worldgen_workshop;
import game.colony.worldgen_panel;
import game.colony.worldgen_preview;
import game.colony.content.authoring;
import game.ui;
import std;

export namespace pP::game {

    // ------------------------------------------------------------------
    // Workshop document identity, unsaved transitions and preview selection
    // ------------------------------------------------------------------

    class WorkshopDocuments {
        enum class WorkshopTransition : u8 {
            none,
            open,
            exit
        };
        colony::WorldgenPanelState &m_workshop_ui;
        colony::ContentSourceEpochToken m_workshop_load_prior_epoch{};
        std::filesystem::path m_workshop_pending_load_root{};
        std::string m_workshop_loaded_root_text{};
        WorkshopTransition m_workshop_transition{};
        std::filesystem::path m_workshop_transition_root{};
        Array<std::filesystem::path> m_workshop_transition_roots{};
        u64 m_workshop_transition_revision{};
        bool m_workshop_transition_saving{};
        bool m_workshop_exit_authorized{}, m_workshop_load_pending{};

        void settleLoad_(colony::WorldgenWorkshop &workshop);
        [[nodiscard]] std::error_code complete_(colony::WorldgenWorkshop &workshop);
        [[nodiscard]] std::error_code request_(
            colony::WorldgenWorkshop &workshop, WorkshopTransition transition, std::filesystem::path root,
            Array<std::filesystem::path> roots);

    public:
        explicit WorkshopDocuments(colony::WorldgenPanelState &panel) noexcept : m_workshop_ui(panel) {
        }
        [[nodiscard]] bool pending() const noexcept {
            return m_workshop_transition != WorkshopTransition::none;
        }
        [[nodiscard]] bool exiting() const noexcept {
            return m_workshop_transition == WorkshopTransition::exit;
        }
        [[nodiscard]] bool saving() const noexcept {
            return m_workshop_transition_saving;
        }
        [[nodiscard]] bool loading() const noexcept {
            return m_workshop_load_pending;
        }
        [[nodiscard]] bool exitAuthorized() const noexcept {
            return m_workshop_exit_authorized;
        }
        [[nodiscard]] const std::string &loadedRoot() const noexcept {
            return m_workshop_loaded_root_text;
        }
        void setRoot(const std::filesystem::path &root) {
            m_workshop_loaded_root_text = root.lexically_normal().string();
        }
        void beginLoad(colony::WorldgenWorkshop &workshop, std::filesystem::path requested_root);
        [[nodiscard]] colony::WorldgenPreviewSpec previewSpec() const;
        [[nodiscard]] bool matches(
            colony::WorldgenWorkshop &workshop, const colony::WorldgenPreviewResult &preview,
            const std::filesystem::path &root, EGridDiagnosticMode mode) const;
        [[nodiscard]] std::error_code requestExit(colony::WorldgenWorkshop &workshop) {
            return request_(workshop, WorkshopTransition::exit, {}, {});
        }
        [[nodiscard]] std::error_code open(colony::WorldgenWorkshop &workshop) {
            return request_(workshop, WorkshopTransition::open, m_workshop_ui.m_root.data(), {});
        }
        [[nodiscard]] std::error_code reload(colony::WorldgenWorkshop &workshop);
        [[nodiscard]] std::error_code resolve(colony::WorldgenWorkshop &workshop, ui::EUnsavedAction action);
        [[nodiscard]] std::error_code settle(colony::WorldgenWorkshop &workshop);
        [[nodiscard]] static std::error_code edit(
            colony::WorldgenWorkshop &workshop, const colony::WorkshopIntent &intent, config::Diagnostics &diagnostics);
    };
}
