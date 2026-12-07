#!/usr/bin/env python3
"""Reconstruction quality panel for accepted-frame capture pairs."""

import argparse
import csv
from dataclasses import dataclass
from pathlib import Path

import numpy as np
from PIL import Image


ROI = (530, 255, 839, 553)
PHASES = 4
HELD_FIRST, HELD_LAST, HELD_LIMIT = 65, 128, 2
CASES = ("fixed-cut", "same-depth-reveal", "pan-stop")
DIAGNOSTICS = ("current-only", "candidate-versus-Hable")


@dataclass(frozen=True)
class DisplayError:
    peak: int
    affected: int
    over_tolerance: int
    x: int
    y: int
    channel: str


@dataclass(frozen=True)
class FirstVisibility:
    first: DisplayError
    worst: DisplayError
    worst_phase: int
    peak: DisplayError
    peak_index: int
    peak_phase: int
    first_passing_cycle: tuple[int, int] | None
    last_failure: int | None


@dataclass(frozen=True)
class RevealIdentity:
    newly_visible: int
    nonzero_prior: int
    max_prior: float
    fp16_mismatch: int

    @property
    def passed(self):
        return self.newly_visible > 0 and self.nonzero_prior == 0 and self.fp16_mismatch == 0


def display_frames(frames):
    if frames.dtype != np.uint8 or frames.ndim != 4 or frames.shape[-1] != 3 or not frames.size:
        raise ValueError("display input must be nonempty N×H×W×3 uint8 RGB")
    return frames.astype(np.int16)


def held_gate(frames):
    if len(frames) != HELD_LAST - HELD_FIRST + 1:
        raise ValueError("held gate requires exactly frames 65–128")
    display = display_frames(frames)
    span = int(np.ptp(display, axis=0).max())
    step = int(np.abs(np.diff(display, axis=0)).max())
    return span, step, span <= HELD_LIMIT and step <= HELD_LIMIT


def first_visibility(frames, reference, phases, tolerance):
    if frames.shape != reference.shape or not 0 <= tolerance <= 255:
        raise ValueError("display pair extents must match and tolerance must be in [0,255]")
    if len(phases) != len(frames) or len(phases) < PHASES:
        raise ValueError("need at least one full cycle of accepted frames")
    if any(not 0 <= phase < PHASES for phase in phases) or any(
        following != (previous + 1) % PHASES for previous, following in zip(phases, phases[1:])
    ):
        raise ValueError("expected consecutive phases of accepted frames without a reset")

    errors = []
    for frame, target in zip(display_frames(frames), display_frames(reference)):
        delta = np.abs(frame - target)
        y, x, channel = np.unravel_index(delta.argmax(), delta.shape)
        pixel_delta = delta.max(axis=-1)
        errors.append(DisplayError(int(delta[y, x, channel]), np.count_nonzero(pixel_delta),
                                   np.count_nonzero(pixel_delta > tolerance), int(x), int(y), "RGB"[channel]))

    def severity(index):
        return errors[index].peak, errors[index].over_tolerance

    worst = max(range(1, min(len(errors), PHASES + 1)), key=severity)
    peak = max(range(len(errors)), key=severity)
    first_cycle = None
    last_failure = None
    passing = 0
    for index, error in enumerate(errors):
        if error.over_tolerance:
            last_failure = index
            passing = 0
        else:
            passing += 1
            if passing == PHASES and first_cycle is None:
                first_cycle = (index - PHASES + 1, index)
    return FirstVisibility(errors[0], errors[worst], phases[worst], errors[peak], peak, phases[peak],
                           first_cycle, last_failure)


def reveal_identity(new, weight, current, accepted):
    if (new.dtype != np.bool_ or new.ndim != 2 or new.shape != weight.shape or
            not np.issubdtype(weight.dtype, np.floating) or not np.isfinite(weight).all() or
            np.any(weight < 0) or np.any(weight > 1)):
        raise ValueError("invalid reveal mask or incompatible prior weights")
    if (current.dtype != np.uint16 or accepted.dtype != np.uint16 or
            current.shape != (*new.shape, 3) or accepted.shape != current.shape):
        raise ValueError("reveal comparison needs raw FP16 RGB words at logical resolution")
    prior = weight[new]
    return RevealIdentity(int(new.sum()), int(np.count_nonzero(prior)), float(prior.max(initial=0)),
                          int(np.count_nonzero(np.any(current[new] != accepted[new], axis=-1))))


def receipts(directory):
    with (directory / "frames.csv").open(newline="", encoding="utf-8") as stream:
        rows = list(csv.DictReader(stream))
    result = {int(row["sequence"]): row for row in rows}
    if len(result) != len(rows) or not result:
        raise ValueError(f"{directory}: missing or duplicate accepted frame receipts")
    return result


def load(directory, sequences, rows):
    frames = []
    for sequence in sequences:
        row = rows[sequence]
        with Image.open(directory / f"frame-{sequence:03}.png") as image:
            if image.size != (1280, 720) or image.size != (int(row["width"]), int(row["height"])):
                raise ValueError(f"{directory}: A{sequence} did not match the fixed 1280×720 capture")
            frames.append(np.asarray(image.crop(ROI).convert("RGB")))
    return np.stack(frames)


def camera_receipts(directory):
    path = directory / "lighting.csv"
    if not path.is_file():
        return None
    with path.open(newline="", encoding="utf-8") as stream:
        rows = list(csv.reader(stream))
    result = {int(sequence): (camera, sky) for sequence, _, camera, sky in rows}
    if len(result) != len(rows):
        raise ValueError(f"{directory}: duplicate camera receipts")
    return result


def measure_pair(capture, reference, first, reference_first, last, tolerance):
    rows, target = receipts(capture), receipts(reference)
    sequence = range(first, last + 1)
    paired = range(reference_first, reference_first + len(sequence))
    camera, reference_camera = camera_receipts(capture), camera_receipts(reference)
    if (camera is None) != (reference_camera is None):
        raise ValueError("camera receipts must be supplied for both arms or neither")
    phases = []
    for seq, ref in zip(sequence, paired):
        a, b = rows[seq], target[ref]
        for field in ("phase", "pixel_scale", "joint_tick", "terrain_revision"):
            if a[field] != b[field]:
                raise ValueError(f"{capture}: A{seq} and reference A{ref} differ in {field}")
        if camera is not None and camera[seq] != reference_camera[ref]:
            raise ValueError(f"{capture}: A{seq} and reference A{ref} differ in camera or sky")
        if seq != first and a["reset"] != "0":
            raise ValueError(f"{capture}: new camera/history reset inside the measured segment at A{seq}")
        if ref != reference_first and b["reset"] != "0":
            raise ValueError(f"{reference}: new camera/history reset inside the reference segment at A{ref}")
        phases.append(int(a["phase"]))
    return first_visibility(load(capture, sequence, rows), load(reference, paired, target), phases, tolerance)


def error_text(value):
    return f"{value.peak} codes; {value.affected:,} changed, {value.over_tolerance:,} over tolerance"


def spatial_report(evidence):
    print("\n| Sequence | Spatial accuracy | Settling |")
    print("|---|---|---|")
    for case in CASES:
        if case not in evidence:
            print(f"| {case} | Unmeasured | Unmeasured |")
            continue

        result, first, last = evidence[case]
        peak = result.peak
        accuracy = (f"A{first}–A{last}; first: {error_text(result.first)}; "
                    f"worst: A{first + result.peak_index} (phase {result.peak_phase}), "
                    f"pixel ({ROI[0] + peak.x}, {ROI[1] + peak.y}), {peak.channel}: {error_text(peak)}")
        settling = "Not settled (no complete passing cycle)"
        if result.first_passing_cycle is not None:
            start, end = result.first_passing_cycle
            settling = f"First passing cycle A{first + start}–A{first + end} ({end + 1} accepted frames)"
            if result.last_failure is not None and result.last_failure > end:
                settling += f"; regressed by A{first + result.last_failure}"
        print(f"| {case} | {accuracy} | {settling} |")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    pair_fields = ("CASE", "CAPTURE", "REFERENCE", "FIRST", "REFERENCE_FIRST", "LAST")
    parser.add_argument("--held", type=Path, help="1280×720 presentation capture containing accepted frames 65–128")
    parser.add_argument("--dense", nargs=6, action="append", default=[], metavar=pair_fields,
                        help="independent dense visible-scene reference with matched footprint and post settings")
    parser.add_argument("--diagnostic", nargs=7, action="append", default=[], metavar=("TYPE", *pair_fields),
                        help="matched diagnostic comparison; TYPE is current-only or candidate-versus-Hable")
    parser.add_argument("--pair", nargs=6, action="append", default=[], metavar=pair_fields,
                        help="legacy diagnostic comparison without a reference type")
    parser.add_argument("--tolerance", type=int, help="declared final-display tolerance in codes")
    parser.add_argument("--reveal", type=Path, help="logical first-reveal NPZ with raw GPU provenance and FP16 words")
    args = parser.parse_args(argv)
    if not (args.held or args.dense or args.diagnostic or args.pair or args.reveal):
        parser.error("supply held capture, dense or diagnostic pairs, or reveal evidence")
    if (args.dense or args.diagnostic or args.pair) and args.tolerance is None:
        parser.error("declare --tolerance for display comparisons")

    try:
        print("# Reconstruction quality")
        print("\n## Reveal correctness")
        if args.reveal:
            with np.load(args.reveal, allow_pickle=False) as data:
                result = reveal_identity(data["newly_visible"], data["incompatible_prior_weight"],
                                         data["current_fp16"], data["accepted_fp16"])
            print(f"\nFirst newly visible frame, reveal mask only: {result.newly_visible:,} logical pixels; "
                  f"{result.nonzero_prior:,} with nonzero incompatible prior (max weight {result.max_prior:g}); "
                  f"{result.fp16_mismatch:,} current-only FP16 RGB mismatches: "
                  f"**{'PASS' if result.passed else 'FAIL'}**.")
        else:
            print("\nUnmeasured: no first-frame reveal mask, prior weights and FP16 words supplied.")

        print("\n## Spatial accuracy and settling")
        print("\nScored only against an independent dense visible-scene reference with matching footprint and post settings.")
        if args.dense:
            print(f"\nSpatial tolerance: **{args.tolerance} codes**.")
        dense = {}
        for case, capture, reference, first, reference_first, last in args.dense:
            if case not in CASES or case in dense:
                raise ValueError(f"unknown or duplicate dense case: {case}")
            first, last = int(first), int(last)
            result = measure_pair(Path(capture), Path(reference), first, int(reference_first), last, args.tolerance)
            dense[case] = result, first, last
        spatial_report(dense)

        print("\n## Held stability")
        print("\nActual output, full unmasked Hollows ROI, accepted frames 65–128.")
        if args.held:
            span, step, passed = held_gate(load(args.held, range(HELD_FIRST, HELD_LAST + 1), receipts(args.held)))
            print(f"\nRange {span}, consecutive step {step}, limit ≤{HELD_LIMIT} each: "
                  f"**{'PASS' if passed else 'FAIL'}**.")
        else:
            print("\nUnmeasured.")

        diagnostics = [("unspecified comparator", *pair) for pair in args.pair]
        for kind, *pair in args.diagnostic:
            if kind not in DIAGNOSTICS:
                raise ValueError(f"unknown diagnostic type: {kind}")
            diagnostics.append((kind, *pair))
        if diagnostics:
            print("\n## Diagnostics")
            print(f"\nComparator differences only. Pixel counts use {args.tolerance} codes as the threshold.")
            print("\n| Sequence | Comparator | Window | First accepted frame | Peak of next four phases |")
            print("|---|---|---|---|---|")
            seen = set()
            note = None
            for kind, case, capture, reference, first, reference_first, last in diagnostics:
                if case not in CASES or (kind, case) in seen:
                    raise ValueError(f"unknown or duplicate diagnostic: {kind}, {case}")
                seen.add((kind, case))
                first, last = int(first), int(last)
                if last - first < PHASES:
                    raise ValueError("diagnostics need the first frame and its following full cycle")
                result = measure_pair(Path(capture), Path(reference), first, int(reference_first), last,
                                      args.tolerance)
                print(f"| {case} | {kind} | A{first}–A{last} | {error_text(result.first)} | "
                      f"phase {result.worst_phase}: {error_text(result.worst)} |")
                if kind == "current-only" and case == "same-depth-reveal" and case not in dense:
                    note = (f"phase-{result.worst_phase} peak difference from current-only: "
                            f"{result.worst.peak} codes; "
                            "later spatial accuracy and settling not established.")
            if note:
                print(f"\n{note}")
    except (OSError, KeyError, ValueError) as error:
        parser.exit(2, f"invalid reconstruction evidence: {error}\n")


if __name__ == "__main__":
    main()
