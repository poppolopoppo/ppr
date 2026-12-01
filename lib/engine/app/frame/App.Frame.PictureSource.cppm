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

    // Borrows the immutable offer after admission. The owner executes the
    // decision synchronously within this claim and its request lifetime.
    struct ClaimedOffer {
        const FrameOffer &m_offer;
    };

    struct DesiredPicture {
        const CameraSnapshot &m_camera;
        PostProcessPass::AppliedPictureKey m_key;
    };

    struct ClaimedLiveInputs {
        LiveInputPermit m_permit;
    };

    // The backing stays with the current owner. The lease names the exact
    // publication to draw with the current request's view.
    struct ReleasedSceneReadLease {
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
        ClaimedLiveInputs inputs;
    };

    struct ReleasedAB {
        ReleasedSceneReadLease scene;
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
        const ClaimedOffer &claim, const DesiredPicture &desired, const OwnerAvailability &available) noexcept;
}
