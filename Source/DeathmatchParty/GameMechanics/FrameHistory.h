#pragma once

#include "CoreMinimal.h"
#include "Containers/List.h"
#include "GameMechanics/LagCompensationTypes.h"

/**
 * Deterministic frame storage and interpolation for server-side rewind
 * (Slice 1, R-03). Pure extraction of the corrected R-02 behavior out of
 * ULagCompensationComponent; it knows nothing about characters, hitbox
 * components, worlds, RPCs, or damage, so it is unit-testable in isolation.
 *
 * Frames are stored newest-first and are assumed to be added with
 * monotonically non-decreasing Time (the component records one frame per
 * server tick).
 *
 * Out-of-range policy (Slice 1, section 9):
 * - HitTime older than the oldest frame -> invalid;
 * - HitTime newer than the newest frame -> invalid (no clamping in Slice 1);
 * - exact frame match -> return that frame;
 * - time between two frames -> interpolate the bracketing pair.
 *
 * Move-only: the underlying TDoubleLinkedList cannot be copied.
 */
struct DEATHMATCHPARTY_API FFrameHistoryBuffer
{
	/** Prepend a frame (newest-first). The caller guarantees Time ordering. */
	void AddFrame(const FFrameSnapshot& Frame);

	/**
	 * Drop tail frames older than CurrentTime - MaxRecordTime. Called right
	 * after AddFrame with the new frame's time, this is exactly R-02's
	 * head-to-tail span check.
	 */
	void Prune(float MaxRecordTime, float CurrentTime);

	/**
	 * Resolve HitTime to the frame to check per the section 9 policy.
	 * Returns true and fills OutResult.Frame (exact or interpolated) on
	 * success; on failure OutResult is reset to an invalid, empty result.
	 */
	bool FindBracketingFrames(float HitTime, FFrameLookupResult& OutResult) const;

	/**
	 * Interpolate between a bracketing pair at HitTime. Exact R-02 math:
	 * clamped normalized alpha, degenerate interval resolves to the younger
	 * frame, shortest-path rotation interpolation, younger-frame extents,
	 * and a younger-box fallback for boxes missing from the older frame.
	 * Note: at Alpha == 0, RInterpTo (speed <= 0) returns the younger rotation
	 * while location stays older — preserved R-02 behavior; the lookup's
	 * exact-match tolerance prevents HitTime == Older.Time from reaching it.
	 */
	static FFrameSnapshot Interpolate(
		const FFrameSnapshot& OlderFrame,
		const FFrameSnapshot& YoungerFrame,
		float HitTime);

	/**
	 * Copy out the newest frame with Time <= HitTime, if any. Returns false
	 * and leaves OutFrame untouched when no such frame exists.
	 */
	bool FindFrameAtOrBefore(float HitTime, FFrameSnapshot& OutFrame) const;

	bool IsEmpty() const;

	/** Newest/oldest recorded time; 0 when empty (check IsEmpty first). */
	float GetNewestTime() const;
	float GetOldestTime() const;

private:
	/** Newest-first frame storage. */
	TDoubleLinkedList<FFrameSnapshot> Frames;
};
