module;

export module engine.app:frame.picture_source;

import :renderer.post_process_pass;
import :renderer.presentation;
import :renderer.types;
import :scene.camera;

import std;

export namespace pP {
    // ------------------------------------------------------------------
    // owner-lane picture selection
    // ------------------------------------------------------------------

    struct DesiredPicture {
        const CameraSnapshot &m_camera;
        PostProcessPass::AppliedPictureKey m_key;
    };

    struct SelectedLiveInputs {
        LiveInputPermit m_permit;
    };

    // A selection names the publication; the owner still checks the stamp
    // against its backing before drawing.
    struct ReleasedSceneSelection {
        ReleasedSceneStamp m_stamp;
        const CameraSnapshot &m_camera;
        PresentationGrid m_grid;
    };

    using PictureReadLease = PostProcessPass::PictureReadLease;

    struct OwnerAvailability {
        std::optional<ReleasedSceneStamp> m_released{};
        std::optional<PostProcessPass::AcceptedPicture> m_accepted{};
        bool m_live_ready{};
        bool m_overlay_compatible{};
    };

    struct LiveAB {
        SelectedLiveInputs inputs;
    };

    struct ReleasedAB {
        ReleasedSceneSelection scene;
    };

    struct RetainedB {
        PictureReadLease picture;
    };

    using SelectedPictureSource = std::variant<LiveAB, ReleasedAB, RetainedB>;

    enum class PictureAbsence {
        Loading,
        NoWorld,
        SurfaceOnly,
        WorldPictureUnavailable
    };

    using PictureDecision = std::expected<SelectedPictureSource, PictureAbsence>;

    [[nodiscard]] PictureDecision selectPictureSource(
        const FrameOffer &offer, const DesiredPicture &desired, const OwnerAvailability &available) noexcept;
}
