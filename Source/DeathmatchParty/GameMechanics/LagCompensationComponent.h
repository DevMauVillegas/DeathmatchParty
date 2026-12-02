#pragma once

#include "CoreMinimal.h"
#include "Characters/PartyCharacter.h"
#include "Components/ActorComponent.h"
#include "GameMechanics/FrameHistory.h"
#include "GameMechanics/LagCompensationTypes.h"
#include "LagCompensationComponent.generated.h"

class APartyPlayerController;
class APartyCharacter;
class AWeapon;

USTRUCT(BlueprintType)
struct FServerSideRewindResult
{
	GENERATED_BODY()

	UPROPERTY()
	bool bHitConfirmed = false;

	UPROPERTY()
	bool bHeadShot = false;
};

USTRUCT(BlueprintType)
struct FShotgunServerSideRewindResult
{
	GENERATED_BODY()

	UPROPERTY()
	TMap<APartyCharacter*, uint32> HeadShots;

	UPROPERTY()
	TMap<APartyCharacter*, uint32> BodyShots;
};

UCLASS( ClassGroup=(Custom), meta=(BlueprintSpawnableComponent) )
class DEATHMATCHPARTY_API ULagCompensationComponent : public UActorComponent
{
	GENERATED_BODY()

	/** Frame storage, pruning, bracketing lookup, and interpolation (R-03). */
	FFrameHistoryBuffer FrameHistory;

	UPROPERTY(EditAnywhere)
	float MaxRecordTime = 0.5f;

public:	
	friend class APartyCharacter;

	UPROPERTY()
	APartyCharacter* PartyCharacter;

	UPROPERTY()
	APartyPlayerController* PartyController;

protected:
	
	void SaveFrameSnapshot();

	void SaveFrameSnapshot(FFrameSnapshot& Snapshot);
	
	void MoveBoxes(
		const APartyCharacter* HitCharacter,
		const FFrameSnapshot& Snapshot);
	
	void EnableCharacterMeshCollision(
		const APartyCharacter* HitCharacter,
		ECollisionEnabled::Type CollisionEnabledType);
	
	/**
	 * Resolve the frame to check from the hit character's history. An invalid
	 * lookup returns an empty snapshot (no hitboxes), which the ConfirmHit
	 * paths reject. The caller already knows the character, so the snapshot
	 * carries no actor identity (R-04).
	 */
	FFrameSnapshot GetFrameToCheck(
		APartyCharacter* HitCharacter,
		float HitTime);

	
	/** HIT SCAN WEAPON
	 * 
	 * @param HitCharacter	Character that has been hit
	 * @param TraceStart	Where the bullet starts
	 * @param HitLocation	Where the bullet hit something
	 * @param HitTime		The time where the bullet hit something
	 * @return				Result of the rewind check
	 */
	FServerSideRewindResult ServerSideRewind(
		APartyCharacter* HitCharacter,
		const FVector_NetQuantize& TraceStart,
		const FVector_NetQuantize& HitLocation,
		float HitTime
	);

	/**
	 * @param Snapshot		Frame to check
	 * @param HitCharacter	Character that has been hit
	 * @param TraceStart	Where the bullet starts
	 * @param HitLocation	Where the bullet hits something
	 * @return				Conformation of the hit on that frame
	 */
	FServerSideRewindResult ConfirmHit(
	const FFrameSnapshot& Snapshot,
	const APartyCharacter* HitCharacter,
	const FVector_NetQuantize& TraceStart,
	const FVector_NetQuantize& HitLocation);

	
	/** PROJECTILE WEAPON
	 * 
	 * @param HitCharacter	Character that has been hit
	 * @param TraceStart	Where the bullet starts
	 * @param InitVelocity	Initial velocity of the projectile
	 * @param HitTime		The time where the bullet hit something
	 * @return				Result of the rewind check
	 */
	FServerSideRewindResult ProjectileServerSideRewind(
		APartyCharacter* HitCharacter,
		const FVector_NetQuantize& TraceStart,
		const FVector_NetQuantize100& InitVelocity,
		float HitTime
	);

	/**
	 * @param Snapshot 
	 * @param HitCharacter 
	 * @param TraceStart 
	 * @param InitVelocity 
	 * @param HitTime 
	 * @return 
	 */
	FServerSideRewindResult ProjectileConfirmHit(
		const FFrameSnapshot& Snapshot,
		const APartyCharacter* HitCharacter,
		const FVector_NetQuantize& TraceStart,
		const FVector_NetQuantize100& InitVelocity,
		float HitTime
	);
	
	
	/** SHOTGUN WEAPON
	 * 
	 * @param HitCharacters 
	 * @param TraceStart 
	 * @param HitLocations 
	 * @param HitTime 
	 * @return 
	 */
	FShotgunServerSideRewindResult ShotgunServerSideRewind(
		const TArray<APartyCharacter*>& HitCharacters,
		const FVector_NetQuantize& TraceStart,
		const TArray<FVector_NetQuantize>& HitLocations,
		float HitTime
	);

	/**
	 * @param CharacterFrames	Per-character snapshots; each frame is paired with
	 *							its character so multi-victim validation knows
	 *							whose boxes to rewind (R-04).
	 * @param TraceStart 
	 * @param HitLocations 
	 * @return 
	 */
	FShotgunServerSideRewindResult ShotgunConfirmHit(
		const TArray<FCharacterFrameSnapshot>& CharacterFrames,
		const FVector_NetQuantize& TraceStart,
		const TArray<FVector_NetQuantize>& HitLocations
	);
	
	
public:	
	ULagCompensationComponent();
	
	virtual void TickComponent(
		float DeltaTime,
		ELevelTick TickType,
		FActorComponentTickFunction* ThisTickFunction) override;

	UFUNCTION(Server, Reliable)
	void ServerScoreRequest(
		APartyCharacter* HitCharacter,
		const FVector_NetQuantize TraceStart,
		const FVector_NetQuantize HitLocation,
		float HitTime);

	UFUNCTION(Server, Reliable)
	void ShotgunServerScoreRequest(
		const TArray<APartyCharacter*>& HitCharacters,
		const FVector_NetQuantize& TraceStart,
		const TArray<FVector_NetQuantize>& HitLocations,
		float HitTime);

	/**
	 * @param HitCharacter 
	 * @param TraceStart 
	 * @param InitVelocity 
	 * @param HitTime 
	 */
	UFUNCTION(Server, Reliable)
	void ProjectileServerScoreRequest(
		APartyCharacter* HitCharacter,
		const FVector_NetQuantize& TraceStart,
		const FVector_NetQuantize100& InitVelocity,
		float HitTime
	);
};
