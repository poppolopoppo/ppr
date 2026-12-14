module;
#include "pP/Macros.h"

module game.application;
import :workshop_documents;
import game.colony.content;
import game.ui.model;
import std;

namespace pP::game {
    PPR_DEFINE_LOG_CATEGORY(WorkshopDocumentsLog, info, none)

    // ------------------------------------------------------------------
    // Workshop document identity, unsaved transitions and preview selection
    // ------------------------------------------------------------------

    colony::WorldgenPreviewSpec WorkshopDocuments::previewSpec() const {
        return {
            std::string{m_workshop_ui.m_profile.data()}, std::string{m_workshop_ui.m_biome.data()},
            m_workshop_ui.m_seed, 0u,
            {static_cast<u32>(m_workshop_ui.m_origin[0]), static_cast<u32>(m_workshop_ui.m_origin[1])},
            m_workshop_ui.m_preview_mode};
    }

    bool WorkshopDocuments::matches(
        colony::WorldgenWorkshop &workshop, const colony::WorldgenPreviewResult &preview,
        const std::filesystem::path &root, const EGridDiagnosticMode mode) const {
        const auto *const session = workshop.session();
        if (not session or
            root != session->root() or
            preview.m_spec.m_revision != session->revision() or
            mode != m_workshop_ui.m_mode or
            not preview.m_catalog or
            not preview.m_catalog->selectedRecipe() or
            preview.m_catalog->selectedRecipe()->m_recipe.m_world_edge != m_workshop_ui.m_world_edge) {
            return false;
        }
        const auto desired = previewSpec();
        const std::string_view qualified = preview.m_spec.m_profile;
        const std::string_view requested = desired.m_profile;
        const bool world_matches = requested.find(':') != std::string_view::npos
                                       ? requested == qualified
                                       : session->draftSource().m_packs.size() == 1u and
                                             requested == qualified.substr(qualified.find(':') + 1u);

        if (not world_matches or
            preview.m_spec.m_seed != desired.m_seed or
            preview.m_spec.m_origin != desired.m_origin or
            preview.m_spec.m_mode != desired.m_mode or
            (desired.m_mode == colony::EWorldgenPreviewMode::biome_sample and
                preview.m_spec.m_biome != desired.m_biome)) {
            return false;
        }
        if (session->validatedRevision() != session->revision()) {
            return true;
        }
        if (not session->validatedCatalog()) {
            return false;
        }
        return preview.m_catalog and
               preview.m_catalog->contentFingerprint() and
               preview.m_catalog->descriptorOwner() and
               session->draftSource().sameMounts(preview.m_catalog->descriptorOwner()->packs());
    }

    std::error_code WorkshopDocuments::complete_(colony::WorldgenWorkshop &workshop) {
        auto *const session = workshop.session();
        PPR_RETURN_ERROR_ON_FAIL(
            WorkshopDocumentsLog,
            not session or not session->dirty() or session->revision() == m_workshop_transition_revision
                ? std::error_code{}
                : std::make_error_code(std::errc::operation_not_permitted));
        if (m_workshop_transition == WorkshopTransition::open) {
            const std::filesystem::path requested_root =
                m_workshop_transition_root.empty()
                    ? (m_workshop_transition_roots.empty()      ? std::filesystem::path{m_workshop_ui.m_root.data()}
                          : m_workshop_loaded_root_text.empty() ? m_workshop_transition_roots.front()
                                                                : std::filesystem::path{m_workshop_loaded_root_text})
                    : m_workshop_transition_root;
            const auto error = m_workshop_transition_roots.empty()
                                   ? workshop.open(m_workshop_transition_root, m_workshop_transition_revision)
                                   : workshop.open(m_workshop_transition_roots, m_workshop_transition_revision);
            PPR_RETURN_ERROR_ON_FAIL(WorkshopDocumentsLog, error);

            beginLoad(workshop, requested_root);
        } else if (m_workshop_transition == WorkshopTransition::exit) {
            m_workshop_exit_authorized = true;
        }
        m_workshop_transition = WorkshopTransition::none;
        m_workshop_transition_roots.clear();
        return {};
    }

    void WorkshopDocuments::beginLoad(colony::WorldgenWorkshop &workshop, std::filesystem::path requested_root) {
        const auto *const session = workshop.session();
        m_workshop_load_prior_epoch = session ? session->sourceEpoch() : colony::ContentSourceEpochToken{};
        m_workshop_pending_load_root = requested_root.lexically_normal();
        m_workshop_load_pending = true;
    }

    void WorkshopDocuments::settleLoad_(colony::WorldgenWorkshop &workshop) {
        if (not m_workshop_load_pending or workshop.busy()) {
            return;
        }

        const auto *const session = workshop.session();
        if (session and session->sourceEpoch() != m_workshop_load_prior_epoch) {
            m_workshop_loaded_root_text = m_workshop_pending_load_root.string();
            const std::filesystem::path typed_root{m_workshop_ui.m_root.data()};
            if (typed_root.lexically_normal() == m_workshop_pending_load_root) {
                std::snprintf(
                    m_workshop_ui.m_root.data(), m_workshop_ui.m_root.size(), "%s",
                    m_workshop_loaded_root_text.c_str());
            }
        }

        m_workshop_pending_load_root.clear();
        m_workshop_load_prior_epoch.reset();
        m_workshop_load_pending = false;
    }

    std::error_code WorkshopDocuments::request_(
        colony::WorldgenWorkshop &workshop, const WorkshopTransition transition, std::filesystem::path root,
        Array<std::filesystem::path> roots) {
        if (m_workshop_transition != WorkshopTransition::none) {
            return {};
        }
        // Reject invalid input before entering a transition that would keep
        // reopening the unsaved-edits modal on each attempted Open.
        PPR_RETURN_ERROR_ON_FAIL(
            WorkshopDocumentsLog, transition != WorkshopTransition::open or not root.empty() or not roots.empty()
                                      ? std::error_code{}
                                      : std::make_error_code(std::errc::invalid_argument));
        m_workshop_transition = transition;
        m_workshop_transition_root = std::move(root);
        m_workshop_transition_roots = std::move(roots);
        auto *const session = workshop.session();
        m_workshop_transition_revision = session ? session->revision() : 0u;
        if (session and session->dirty()) {
            return {};
        }
        return complete_(workshop);
    }

    std::error_code WorkshopDocuments::edit(
        colony::WorldgenWorkshop &workshop, const colony::WorkshopIntent &intent, config::Diagnostics &diagnostics) {
        auto *const session = workshop.session();
        std::error_code error{};
        switch (intent.m_kind) {
            case colony::EWorkshopIntent::revert:
                if (session) {
                    error = session->revert();
                    if (not error) {
                        error = workshop.validate();
                    }
                }
                break;
            case colony::EWorkshopIntent::undo:
            case colony::EWorkshopIntent::redo:
                if (session) {
                    const auto changed = intent.m_kind == colony::EWorkshopIntent::undo ? session->undo()
                                                                                        : session->redo();
                    if (not changed) {
                        error = changed.error();
                    } else if (*changed) {
                        error = workshop.validate();
                    }
                }
                break;
            case colony::EWorkshopIntent::edit_biome:
                if (session) {
                    error = session->editBiome(intent.m_biome, intent.m_property, intent.m_value, diagnostics);
                    if (not error) {
                        error = workshop.validate();
                    }
                }
                break;
            case colony::EWorkshopIntent::edit_definition:
            case colony::EWorkshopIntent::clear_property:
            case colony::EWorkshopIntent::clone_definition:
            case colony::EWorkshopIntent::delete_definition:
                if (session) {
                    if (intent.m_kind == colony::EWorkshopIntent::edit_definition) {
                        error = session->editDefinition(
                            intent.m_document, intent.m_key, intent.m_property, intent.m_value, diagnostics);
                    } else if (intent.m_kind == colony::EWorkshopIntent::clear_property) {
                        error = session->clearDefinitionProperty(
                            intent.m_document, intent.m_key, intent.m_property, diagnostics);
                    } else if (intent.m_kind == colony::EWorkshopIntent::clone_definition) {
                        error = session->cloneDefinition(
                            intent.m_document, intent.m_source_key, intent.m_key, diagnostics);
                    } else {
                        error = session->deleteDefinition(intent.m_document, intent.m_key, diagnostics);
                    }
                    if (not error) {
                        error = workshop.validate();
                    }
                }
                break;
            default: return std::make_error_code(std::errc::invalid_argument);
        }

        return error;
    }

    // ------------------------------------------------------------------
    // Document replacement and save acknowledgement
    // ------------------------------------------------------------------

    std::error_code WorkshopDocuments::reload(colony::WorldgenWorkshop &workshop) {
        const auto *const session = workshop.session();
        if (not session) {
            return {};
        }

        Array<std::filesystem::path> roots;
        roots.reserve(session->draftSource().m_packs.size());
        for (const auto &pack: session->draftSource().m_packs) {
            roots.push_back(pack.m_root);
        }

        return request_(workshop, WorkshopTransition::open, {}, std::move(roots));
    }

    std::error_code WorkshopDocuments::resolve(colony::WorldgenWorkshop &workshop, const ui::EUnsavedAction action) {
        switch (action) {
            case ui::EUnsavedAction::save:
                PPR_RETURN_ERROR_ON_FAIL(WorkshopDocumentsLog, workshop.save());
                m_workshop_transition_saving = true;
                break;
            case ui::EUnsavedAction::discard: return complete_(workshop);
            case ui::EUnsavedAction::cancel:
                m_workshop_transition = WorkshopTransition::none;
                m_workshop_transition_saving = false;
                break;
            case ui::EUnsavedAction::none: break;
        }
        return {};
    }

    std::error_code WorkshopDocuments::settle(colony::WorldgenWorkshop &workshop) {
        settleLoad_(workshop);
        if (saving() and not workshop.busy()) {
            m_workshop_transition_saving = false;
            if (workshop.session() and not workshop.session()->dirty()) {
                return complete_(workshop);
            }
        }

        return {};
    }
}
