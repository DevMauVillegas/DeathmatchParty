#include "GameMechanics/FrameHistory.h"

void FFrameHistoryBuffer::AddFrame(const FFrameSnapshot& Frame)
{
	Frames.AddHead(Frame);
}

void FFrameHistoryBuffer::Prune(const float MaxRecordTime, const float CurrentTime)
{
	// R-02 pruned while the head-to-tail span exceeded MaxRecordTime. With
	// CurrentTime equal to the just-added head frame's time, dropping tail
	// frames older than CurrentTime - MaxRecordTime is the same check.
	while (Frames.GetTail() != nullptr &&
		CurrentTime - Frames.GetTail()->GetValue().Time > MaxRecordTime)
	{
		Frames.RemoveNode(Frames.GetTail());
	}
}

bool FFrameHistoryBuffer::FindBracketingFrames(const float HitTime, FFrameLookupResult& OutResult) const
{
	OutResult = FFrameLookupResult();

	if (Frames.GetHead() == nullptr || Frames.GetTail() == nullptr)
	{
		return false;
	}

	const float OldestHistoryTime = Frames.GetTail()->GetValue().Time;
	const float NewestHistoryTime = Frames.GetHead()->GetValue().Time;

	// Section 9 out-of-range policy: older than the oldest frame OR newer than the
	// newest frame is invalid in Slice 1 (do not clamp to the newest frame).
	if (HitTime < OldestHistoryTime || HitTime > NewestHistoryTime)
	{
		return false;
	}

	// Exact frame match returns that frame directly (covers the single-frame case).
	for (auto It = begin(Frames); It; ++It)
	{
		if (FMath::IsNearlyEqual((*It).Time, HitTime, KINDA_SMALL_NUMBER))
		{
			OutResult.bValid = true;
			OutResult.Frame = *It;
			return true;
		}
	}

	// Bracketing pair: the NEWEST frame with Time <= HitTime is the older partner.
	// History is newest-first, so walking head->tail the first qualifying node is
	// the correct older frame; break immediately (the pre-R-02 code kept
	// overwriting and landed on the oldest eligible frame).
	const TDoubleLinkedList<FFrameSnapshot>::TDoubleLinkedListNode* OlderFrame = nullptr;
	for (auto It = begin(Frames); It; ++It)
	{
		if ((*It).Time <= HitTime)
		{
			OlderFrame = It.GetNode();
			break;
		}
	}

	if (OlderFrame == nullptr)
	{
		return false;
	}

	// GetPrevNode points toward the head (newer), giving the younger partner.
	const TDoubleLinkedList<FFrameSnapshot>::TDoubleLinkedListNode* YoungerFrame = OlderFrame->GetPrevNode();
	if (YoungerFrame == nullptr)
	{
		// Older is the newest frame with no newer neighbor; exact matches are handled
		// above, so fall back to that frame rather than dereferencing null.
		OutResult.bValid = true;
		OutResult.Frame = OlderFrame->GetValue();
		return true;
	}

	OutResult.bValid = true;
	OutResult.Frame = Interpolate(OlderFrame->GetValue(), YoungerFrame->GetValue(), HitTime);
	return true;
}

FFrameSnapshot FFrameHistoryBuffer::Interpolate(
	const FFrameSnapshot& OlderFrame,
	const FFrameSnapshot& YoungerFrame,
	const float HitTime)
{
	const float Interval = YoungerFrame.Time - OlderFrame.Time;

	// Normalized alpha across the bracketing interval. A degenerate interval
	// (two frames at the same time) resolves to the younger frame.
	const float Alpha = (Interval <= KINDA_SMALL_NUMBER)
		? 1.0f
		: FMath::Clamp((HitTime - OlderFrame.Time) / Interval, 0.0f, 1.0f);

	FFrameSnapshot InterpolatedFrame;
	InterpolatedFrame.Time = HitTime;

	for (const auto& YoungerPair : YoungerFrame.HitBoxInfo)
	{
		const FName& BoxInfoName = YoungerPair.Key;
		const FBoxInformation& YoungerBox = YoungerPair.Value;

		// Safe lookup: a box missing from the older frame falls back to the
		// younger box rather than asserting (R-10 missing-hitbox case).
		const FBoxInformation* OlderBox = OlderFrame.HitBoxInfo.Find(BoxInfoName);
		if (OlderBox == nullptr)
		{
			InterpolatedFrame.HitBoxInfo.Add(BoxInfoName, YoungerBox);
			continue;
		}

		FBoxInformation InterpolatedBoxInfo;
		InterpolatedBoxInfo.Location = FMath::Lerp(OlderBox->Location, YoungerBox.Location, Alpha);
		// RInterpTo takes the shortest angular path (GetNormalized delta); a plain
		// FRotator Lerp would sweep the long way across the +/-180 wrap. With
		// DeltaTime = 1 the internal speed clamp is a no-op for Alpha in [0,1].
		InterpolatedBoxInfo.Rotation = FMath::RInterpTo(OlderBox->Rotation, YoungerBox.Rotation, 1.0f, Alpha);
		InterpolatedBoxInfo.BoxExtent = YoungerBox.BoxExtent;

		InterpolatedFrame.HitBoxInfo.Add(BoxInfoName, InterpolatedBoxInfo);
	}

	return InterpolatedFrame;
}

bool FFrameHistoryBuffer::FindFrameAtOrBefore(const float HitTime, FFrameSnapshot& OutFrame) const
{
	// Newest-first: the first frame with Time <= HitTime is the newest such frame.
	for (auto It = begin(Frames); It; ++It)
	{
		if ((*It).Time <= HitTime)
		{
			OutFrame = *It;
			return true;
		}
	}

	return false;
}

bool FFrameHistoryBuffer::IsEmpty() const
{
	return Frames.GetHead() == nullptr;
}

float FFrameHistoryBuffer::GetNewestTime() const
{
	return Frames.GetHead() != nullptr ? Frames.GetHead()->GetValue().Time : 0.0f;
}

float FFrameHistoryBuffer::GetOldestTime() const
{
	return Frames.GetTail() != nullptr ? Frames.GetTail()->GetValue().Time : 0.0f;
}
