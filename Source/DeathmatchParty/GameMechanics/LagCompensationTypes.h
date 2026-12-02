#pragma once

#include "CoreMinimal.h"
#include "LagCompensationTypes.generated.h"

class APartyCharacter;

/**
 * Shared plain data types for the server-side rewind pipeline (Slice 1).
 * These live outside ULagCompensationComponent so frame storage, lookup, and
 * confirmation can be tested and reused without the actor component.
 * R-01 defines them; R-03/R-04 wired the snapshot types into the pipeline.
 * R-05 wires the typed confirmation results.
 */

/** Location, rotation, and extent of one hitbox at a recorded instant. */
USTRUCT(BlueprintType)
struct FBoxInformation
{
	GENERATED_BODY()

	UPROPERTY()
	FVector Location = FVector::ZeroVector;

	UPROPERTY()
	FRotator Rotation = FRotator::ZeroRotator;

	UPROPERTY()
	FVector BoxExtent = FVector::ZeroVector;
};

/** Pure frame snapshot: time + hitbox transforms. No actor identity (removed in R-04). */
USTRUCT(BlueprintType)
struct FFrameSnapshot
{
	GENERATED_BODY()

	UPROPERTY()
	float Time = 0.f;

	UPROPERTY()
	TMap<FName, FBoxInformation> HitBoxInfo;
};

/**
 * Pairs a character reference with a snapshot for multi-character validation
 * (e.g. shotgun). Uses a weak reference because it can outlive a single call.
 */
USTRUCT(BlueprintType)
struct FCharacterFrameSnapshot
{
	GENERATED_BODY()

	UPROPERTY()
	TWeakObjectPtr<APartyCharacter> Character;

	UPROPERTY()
	FFrameSnapshot Frame;
};

/** Explicit validity flag plus the resolved (exact or interpolated) frame to check. */
USTRUCT(BlueprintType)
struct FFrameLookupResult
{
	GENERATED_BODY()

	UPROPERTY()
	bool bValid = false;

	UPROPERTY()
	FFrameSnapshot Frame;
};

/**
 * Single confirmed hit. The shooter is supplied by the damage-resolution call,
 * not duplicated here. All fields are explicitly initialized.
 */
USTRUCT(BlueprintType)
struct FConfirmedHitResult
{
	GENERATED_BODY()

	UPROPERTY()
	bool bHitConfirmed = false;

	UPROPERTY()
	bool bHeadShot = false;

	UPROPERTY()
	APartyCharacter* HitCharacter = nullptr;

	UPROPERTY()
	float HitTime = 0.f;

	UPROPERTY()
	FVector_NetQuantize TraceStart = FVector::ZeroVector;

	UPROPERTY()
	FVector_NetQuantize TraceEnd = FVector::ZeroVector;
};

/** Per-character head/body pellet counts for a validated shotgun shot. */
USTRUCT(BlueprintType)
struct FShotgunConfirmation
{
	GENERATED_BODY()

	UPROPERTY()
	TMap<APartyCharacter*, uint32> HeadShots;

	UPROPERTY()
	TMap<APartyCharacter*, uint32> BodyShots;
};
