
#include "GameMechanics/LagCompensationComponent.h"

#include "DeathmatchParty.h"
#include "Characters/PartyCharacter.h"
#include "Components/BoxComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Kismet/GameplayStatics.h"
#include "Weapons/Weapon.h"

namespace
{
	/**
	 * Scoped RAII restore guard (Slice 1, section 9). Caches each character's
	 * hitbox transforms, hitbox collision state, and mesh collision state on
	 * construction, and restores them on scope exit — including failed traces
	 * and early returns — so rewind boxes can never be left active.
	 */
	struct FScopedRewindRestore
	{
		struct FBoxState
		{
			FVector Location = FVector::ZeroVector;
			FRotator Rotation = FRotator::ZeroRotator;
			FVector Extent = FVector::ZeroVector;
			ECollisionEnabled::Type CollisionEnabled = ECollisionEnabled::NoCollision;
			ECollisionResponse HitBoxResponse = ECR_Ignore;
		};

		struct FCharacterState
		{
			TWeakObjectPtr<APartyCharacter> Character;
			bool bHasMesh = false;
			ECollisionEnabled::Type MeshCollisionEnabled = ECollisionEnabled::NoCollision;
			TMap<FName, FBoxState> Boxes;
		};

		TArray<FCharacterState> Cached;

		// Non-copyable: a copy would restore the same state twice on scope exit.
		FScopedRewindRestore(const FScopedRewindRestore&) = delete;
		FScopedRewindRestore& operator=(const FScopedRewindRestore&) = delete;

		explicit FScopedRewindRestore(APartyCharacter* Character)
		{
			CacheCharacter(Character);
		}

		explicit FScopedRewindRestore(const TArray<APartyCharacter*>& Characters)
		{
			for (APartyCharacter* Character : Characters)
			{
				CacheCharacter(Character);
			}
		}

		~FScopedRewindRestore()
		{
			for (FCharacterState& State : Cached)
			{
				APartyCharacter* Character = State.Character.Get();
				if (Character == nullptr)
				{
					continue;
				}

				for (auto& BoxPair : Character->HitCollisionBoxes)
				{
					UBoxComponent* Box = BoxPair.Value;
					const FBoxState* Saved = State.Boxes.Find(BoxPair.Key);
					if (Box == nullptr || Saved == nullptr)
					{
						continue;
					}
					Box->SetWorldLocation(Saved->Location);
					Box->SetWorldRotation(Saved->Rotation);
					Box->SetBoxExtent(Saved->Extent);
					Box->SetCollisionEnabled(Saved->CollisionEnabled);
					Box->SetCollisionResponseToChannel(ECC_HitBox, Saved->HitBoxResponse);
				}

				if (State.bHasMesh)
				{
					if (USkeletalMeshComponent* Mesh = Character->GetMesh())
					{
						Mesh->SetCollisionEnabled(State.MeshCollisionEnabled);
					}
				}
			}
		}

	private:
		void CacheCharacter(APartyCharacter* Character)
		{
			if (Character == nullptr)
			{
				return;
			}

			FCharacterState State;
			State.Character = Character;
			if (USkeletalMeshComponent* Mesh = Character->GetMesh())
			{
				State.bHasMesh = true;
				State.MeshCollisionEnabled = Mesh->GetCollisionEnabled();
			}

			for (auto& BoxPair : Character->HitCollisionBoxes)
			{
				UBoxComponent* Box = BoxPair.Value;
				if (Box == nullptr)
				{
					continue;
				}
				FBoxState BoxState;
				BoxState.Location = Box->GetComponentLocation();
				BoxState.Rotation = Box->GetComponentRotation();
				// Unscaled extent pairs correctly with SetBoxExtent on restore.
				BoxState.Extent = Box->GetUnscaledBoxExtent();
				BoxState.CollisionEnabled = Box->GetCollisionEnabled();
				BoxState.HitBoxResponse = Box->GetCollisionResponseToChannel(ECC_HitBox);
				State.Boxes.Add(BoxPair.Key, BoxState);
			}

			Cached.Add(MoveTemp(State));
		}
	};
}

ULagCompensationComponent::ULagCompensationComponent() :
	PartyCharacter(nullptr),
	PartyController(nullptr)
{
	PrimaryComponentTick.bCanEverTick = true;
}

void ULagCompensationComponent::SaveFrameSnapshot()
{
	// Pure snapshot: time + hitbox transforms, no actor identity (R-04).
	// The list node copy inside AddFrame is the only per-tick map copy,
	// matching the pre-extraction baseline.
	FFrameSnapshot ThisFrame;
	SaveFrameSnapshot(ThisFrame);
	FrameHistory.AddFrame(ThisFrame);

	// Pruning against the just-recorded frame's time is exactly the previous
	// head-to-tail span check (the new frame is the head).
	FrameHistory.Prune(MaxRecordTime, ThisFrame.Time);
}

void ULagCompensationComponent::TickComponent(
	float DeltaTime, ELevelTick TickType,
	FActorComponentTickFunction* ThisTickFunction)
{
	Super::TickComponent(DeltaTime, TickType, ThisTickFunction);

	if (PartyCharacter != nullptr && PartyCharacter->HasAuthority())
	{
		SaveFrameSnapshot();
	}
}

void ULagCompensationComponent::SaveFrameSnapshot(FFrameSnapshot& Snapshot)
{
	PartyCharacter = PartyCharacter == nullptr ? Cast<APartyCharacter>(GetOwner()) : PartyCharacter;

	if (PartyCharacter)
	{
		Snapshot.Time = GetWorld()->GetTimeSeconds();
		for (auto& BoxPair : PartyCharacter->HitCollisionBoxes)
		{
			FBoxInformation BoxInformation;
			BoxInformation.Location = BoxPair.Value->GetComponentLocation();
			BoxInformation.Rotation = BoxPair.Value->GetComponentRotation();
			BoxInformation.BoxExtent = BoxPair.Value->GetScaledBoxExtent();
			
			Snapshot.HitBoxInfo.Add(BoxPair.Key, BoxInformation);
		}
	}
}

void ULagCompensationComponent::MoveBoxes(
	const APartyCharacter* HitCharacter,
	const FFrameSnapshot& Snapshot)
{
	if (HitCharacter == nullptr)
	{
		return;
	}

	for (auto& HitBoxPair : HitCharacter->HitCollisionBoxes)
	{
		// Safe lookup: skip boxes absent from the snapshot instead of asserting.
		const FBoxInformation* BoxInfo = Snapshot.HitBoxInfo.Find(HitBoxPair.Key);
		if (BoxInfo == nullptr || HitBoxPair.Value == nullptr)
		{
			continue;
		}
		HitBoxPair.Value->SetWorldLocation(BoxInfo->Location);
		HitBoxPair.Value->SetWorldRotation(BoxInfo->Rotation);
		HitBoxPair.Value->SetBoxExtent(BoxInfo->BoxExtent);
	}
}

void ULagCompensationComponent::EnableCharacterMeshCollision(
	const APartyCharacter* HitCharacter,
	ECollisionEnabled::Type CollisionEnabledType)
{
	if (HitCharacter && HitCharacter->GetMesh())
	{
		HitCharacter->GetMesh()->SetCollisionEnabled(CollisionEnabledType);
	}
}

FFrameSnapshot ULagCompensationComponent::GetFrameToCheck(
	APartyCharacter* HitCharacter,
	const float HitTime)
{
	if (HitCharacter == nullptr || !HitCharacter->GetLagCompensationComponent())
	{
		return FFrameSnapshot();
	}

	// Storage, the section 9 out-of-range policy, exact-match lookup,
	// bracketing, and interpolation live in FFrameHistoryBuffer (R-03).
	// An invalid lookup yields an empty snapshot, which the ConfirmHit paths
	// reject. The caller already knows the character; the snapshot carries no
	// actor identity (R-04).
	FFrameLookupResult Lookup;
	if (!HitCharacter->GetLagCompensationComponent()->FrameHistory.FindBracketingFrames(HitTime, Lookup))
	{
		return FFrameSnapshot();
	}

	return MoveTemp(Lookup.Frame);
}

FServerSideRewindResult ULagCompensationComponent::ProjectileServerSideRewind(
	APartyCharacter* HitCharacter,
	const FVector_NetQuantize& TraceStart,
	const FVector_NetQuantize100& InitVelocity,
	float HitTime)
{
	const FFrameSnapshot FrameToCheck = GetFrameToCheck(HitCharacter, HitTime);
	return ProjectileConfirmHit(FrameToCheck, HitCharacter, TraceStart, InitVelocity, HitTime);
}

FServerSideRewindResult ULagCompensationComponent::ConfirmHit(
	const FFrameSnapshot& Snapshot,
	const APartyCharacter* HitCharacter,
	const FVector_NetQuantize& TraceStart,
	const FVector_NetQuantize& HitLocation)
{
	// An empty snapshot means an invalid frame lookup (empty/single-frame/out-of-window).
	if (HitCharacter == nullptr || Snapshot.HitBoxInfo.Num() == 0)
	{
		return FServerSideRewindResult();
	}

	// RAII guard restores hitbox transforms + collision and mesh collision on scope
	// exit, including the miss path and any early return. Rewind temporarily mutates
	// the character's boxes, hence the cast away from the nominal const parameter.
	FScopedRewindRestore RestoreGuard(const_cast<APartyCharacter*>(HitCharacter));

	MoveBoxes(HitCharacter, Snapshot);
	EnableCharacterMeshCollision(HitCharacter, ECollisionEnabled::NoCollision);

	UBoxComponent* HeadBox = HitCharacter->HitCollisionBoxes.FindRef(FName("head"));
	if (HeadBox != nullptr)
	{
		HeadBox->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
		HeadBox->SetCollisionResponseToChannel(ECC_HitBox, ECR_Block);
	}

	FHitResult ConfirmHitResult;
	const FVector TraceEnd = TraceStart + (HitLocation - TraceStart) * 1.25f;

	bool bIsHeadshot = false;
	
	if (UWorld* World = GetWorld())
	{
		World->LineTraceSingleByChannel(
			ConfirmHitResult,
			TraceStart,
			TraceEnd,
			ECC_HitBox
		);

		if (ConfirmHitResult.bBlockingHit)
		{
			bIsHeadshot = true;
		}
		
		else
		{
			for (auto& HitBoxPair : HitCharacter->HitCollisionBoxes)
			{
				if (HitBoxPair.Value != nullptr)
				{
					HitBoxPair.Value->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
					HitBoxPair.Value->SetCollisionResponseToChannel(ECC_HitBox, ECR_Block);
				}
			}

			World->LineTraceSingleByChannel(
				ConfirmHitResult,
				TraceStart,
				TraceEnd,
				ECC_HitBox
			);
		}
	}
	
	return FServerSideRewindResult{static_cast<bool>(ConfirmHitResult.bBlockingHit), bIsHeadshot};
}

FServerSideRewindResult ULagCompensationComponent::ProjectileConfirmHit(
	const FFrameSnapshot& Snapshot,
	const APartyCharacter* HitCharacter,
	const FVector_NetQuantize& TraceStart,
	const FVector_NetQuantize100& InitVelocity,
	float HitTime)
{
	// An empty snapshot means an invalid frame lookup (empty/single-frame/out-of-window).
	if (HitCharacter == nullptr || Snapshot.HitBoxInfo.Num() == 0)
	{
		return FServerSideRewindResult();
	}

	// RAII guard restores hitbox transforms + collision and mesh collision on scope
	// exit, including the miss path and any early return.
	FScopedRewindRestore RestoreGuard(const_cast<APartyCharacter*>(HitCharacter));

	MoveBoxes(HitCharacter, Snapshot);
	EnableCharacterMeshCollision(HitCharacter, ECollisionEnabled::NoCollision);

	UBoxComponent* HeadBox = HitCharacter->HitCollisionBoxes.FindRef(FName("head"));
	if (HeadBox != nullptr)
	{
		HeadBox->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
		HeadBox->SetCollisionResponseToChannel(ECC_HitBox, ECR_Block);
	}

	FPredictProjectilePathParams PathParams;
	FPredictProjectilePathResult PathResult;
	
	PathParams.bTraceWithChannel = true;
	PathParams.MaxSimTime = MaxRecordTime;
	PathParams.LaunchVelocity = InitVelocity;
	PathParams.StartLocation = TraceStart;
	PathParams.SimFrequency = 15.0f;
	PathParams.ProjectileRadius = 5.0f;
	PathParams.TraceChannel = ECC_HitBox;
	PathParams.ActorsToIgnore.Add(GetOwner());
	
	UGameplayStatics::PredictProjectilePath(this, PathParams, PathResult);

	bool WasHit = false;
	bool WasHeadShot = false;

	if (PathResult.HitResult.bBlockingHit)
	{
		WasHit = true;
		WasHeadShot = true;
	}
	
	else
	{
		for (auto& HitBoxPair : HitCharacter->HitCollisionBoxes)
		{
			if (HitBoxPair.Value != nullptr)
			{
				HitBoxPair.Value->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
				HitBoxPair.Value->SetCollisionResponseToChannel(ECC_HitBox, ECR_Block);
			}
		}
		
		UGameplayStatics::PredictProjectilePath(this, PathParams, PathResult);

		if (PathResult.HitResult.bBlockingHit)
		{
			WasHit = true;
		}
	}
	
	return FServerSideRewindResult{WasHit, WasHeadShot};
}

void ULagCompensationComponent::ProjectileServerScoreRequest_Implementation(APartyCharacter* HitCharacter,
	const FVector_NetQuantize& TraceStart, const FVector_NetQuantize100& InitVelocity, float HitTime)
{
	const FServerSideRewindResult Confirm = ProjectileServerSideRewind(HitCharacter, TraceStart, InitVelocity, HitTime);

	if (HitCharacter && PartyCharacter && PartyCharacter->GetEquippedWeapon() && Confirm.bHitConfirmed)
	{
		AWeapon* EquippedWeapon = PartyCharacter->GetEquippedWeapon();
		const float Damage = Confirm.bHeadShot ? EquippedWeapon->GetHeadshotDamage() : EquippedWeapon->GetDamage();
		
		UGameplayStatics::ApplyDamage(HitCharacter,
			Damage,
			PartyCharacter->GetController(),
			EquippedWeapon,
			UDamageType::StaticClass()
		);
	}	
}

FShotgunServerSideRewindResult ULagCompensationComponent::ShotgunServerSideRewind(
	const TArray<APartyCharacter*>& HitCharacters,
	const FVector_NetQuantize& TraceStart,
	const TArray<FVector_NetQuantize>& HitLocations,
	float HitTime)
{
	// Pair each snapshot with its character (R-04): the snapshot itself carries
	// no actor identity, but multi-victim validation must know whose boxes to
	// rewind. Invalid lookups keep an empty frame and are skipped downstream.
	TArray<FCharacterFrameSnapshot> FramesToCheck;

	for (APartyCharacter* HitCharacter : HitCharacters)
	{
		FCharacterFrameSnapshot CharacterFrame;
		CharacterFrame.Character = HitCharacter;
		CharacterFrame.Frame = GetFrameToCheck(HitCharacter, HitTime);
		FramesToCheck.Add(MoveTemp(CharacterFrame));
	}

	return ShotgunConfirmHit(FramesToCheck, TraceStart, HitLocations);
}

FShotgunServerSideRewindResult ULagCompensationComponent::ShotgunConfirmHit(
	const TArray<FCharacterFrameSnapshot>& CharacterFrames,
	const FVector_NetQuantize& TraceStart,
	const TArray<FVector_NetQuantize>& HitLocations)
{
	FShotgunServerSideRewindResult ShotgunResult;

	if (GetWorld() == nullptr)
	{
		return FShotgunServerSideRewindResult();
	}

	// Cache every character we rewind so the RAII guard restores all of them on
	// scope exit (hit, miss, or early return). Invalid entries carry a null/stale
	// character or an empty frame and are skipped.
	TArray<APartyCharacter*> RewoundCharacters;
	for (const FCharacterFrameSnapshot& CharacterFrame : CharacterFrames)
	{
		APartyCharacter* Character = CharacterFrame.Character.Get();
		if (Character != nullptr && CharacterFrame.Frame.HitBoxInfo.Num() > 0)
		{
			RewoundCharacters.AddUnique(Character);
		}
	}
	FScopedRewindRestore RestoreGuard(RewoundCharacters);

	// Move boxes to historical transforms and enable head boxes for the head pass.
	for (const FCharacterFrameSnapshot& CharacterFrame : CharacterFrames)
	{
		APartyCharacter* Character = CharacterFrame.Character.Get();
		if (Character == nullptr || CharacterFrame.Frame.HitBoxInfo.Num() == 0)
		{
			continue;
		}

		MoveBoxes(Character, CharacterFrame.Frame);
		EnableCharacterMeshCollision(Character, ECollisionEnabled::NoCollision);

		UBoxComponent* HeadBox = Character->HitCollisionBoxes.FindRef(FName("head"));
		if (HeadBox != nullptr)
		{
			HeadBox->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
			HeadBox->SetCollisionResponseToChannel(ECC_HitBox, ECR_Block);
		}
	}

	// Head pass. Counting is unchanged here; hit-actor identity validation is R-07.
	for (auto& HitLocation : HitLocations)
	{
		FHitResult ConfirmHitResult;
		const FVector TraceEnd = TraceStart + (HitLocation - TraceStart) * 1.25f;

		GetWorld()->LineTraceSingleByChannel(
			ConfirmHitResult,
			TraceStart,
			TraceEnd,
			ECC_HitBox
		);

		if (APartyCharacter* HitPartyCharacter = Cast<APartyCharacter>(ConfirmHitResult.GetActor()))
		{
			if (ShotgunResult.HeadShots.Contains(HitPartyCharacter))
			{
				ShotgunResult.HeadShots[HitPartyCharacter]++;
			}
			else
			{
				ShotgunResult.HeadShots.Emplace(HitPartyCharacter, 1);
			}
		}
	}

	// Enable body boxes (disable head) for the body pass.
	for (const FCharacterFrameSnapshot& CharacterFrame : CharacterFrames)
	{
		APartyCharacter* Character = CharacterFrame.Character.Get();
		if (Character == nullptr || CharacterFrame.Frame.HitBoxInfo.Num() == 0)
		{
			continue;
		}
		
		for (auto& HitBoxPair : Character->HitCollisionBoxes)
		{
			if (HitBoxPair.Value != nullptr)
			{
				HitBoxPair.Value->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
				HitBoxPair.Value->SetCollisionResponseToChannel(ECC_HitBox, ECR_Block);
			}
		}

		UBoxComponent* HeadBox = Character->HitCollisionBoxes.FindRef(FName("head"));
		if (HeadBox != nullptr)
		{
			HeadBox->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		}
	}

	// Body pass. Counting is unchanged here; hit-actor identity validation is R-07.
	for (auto& HitLocation : HitLocations)
	{
		FHitResult ConfirmHitResult;
		const FVector TraceEnd = TraceStart + (HitLocation - TraceStart) * 1.25f;

		GetWorld()->LineTraceSingleByChannel(
			ConfirmHitResult,
			TraceStart,
			TraceEnd,
			ECC_HitBox
		);

		if (APartyCharacter* HitPartyCharacter = Cast<APartyCharacter>(ConfirmHitResult.GetActor()))
		{
			if (ShotgunResult.BodyShots.Contains(HitPartyCharacter))
			{
				ShotgunResult.BodyShots[HitPartyCharacter]++;
			}
			else
			{
				ShotgunResult.BodyShots.Emplace(HitPartyCharacter, 1);
			}
		}
	}

	return ShotgunResult;
}

FServerSideRewindResult ULagCompensationComponent::ServerSideRewind(
	APartyCharacter* HitCharacter,
	const FVector_NetQuantize& TraceStart,
	const FVector_NetQuantize& HitLocation,
	const float HitTime)
{
	const FFrameSnapshot FrameToCheck = GetFrameToCheck(HitCharacter, HitTime);
	return ConfirmHit(FrameToCheck, HitCharacter, TraceStart, HitLocation);
}

void ULagCompensationComponent::ShotgunServerScoreRequest_Implementation(
	const TArray<APartyCharacter*>& HitCharacters,
	const FVector_NetQuantize& TraceStart,
	const TArray<FVector_NetQuantize>& HitLocations,
	float HitTime)
{
	FShotgunServerSideRewindResult Confirm = ShotgunServerSideRewind(HitCharacters, TraceStart, HitLocations, HitTime);

	// Damage stats come from the SHOOTER's weapon, not the victim's.
	if (PartyCharacter == nullptr)
	{
		return;
	}
	AWeapon* ShooterWeapon = PartyCharacter->GetEquippedWeapon();
	if (ShooterWeapon == nullptr)
	{
		return;
	}
	AController* InstigatorController = PartyCharacter->GetController();

	for (APartyCharacter* HitCharacter : HitCharacters)
	{
		if (HitCharacter == nullptr)
		{
			continue;
		}

		// Find() avoids the missing-key assert operator[] would trigger for a victim
		// with only head or only body pellets confirmed. Mapping matches the client:
		// head pellets x HeadshotDamage, body pellets x Damage.
		float TotalDamage = 0.0f;
		if (const uint32* HeadCount = Confirm.HeadShots.Find(HitCharacter))
		{
			TotalDamage += static_cast<float>(*HeadCount) * ShooterWeapon->GetHeadshotDamage();
		}
		if (const uint32* BodyCount = Confirm.BodyShots.Find(HitCharacter))
		{
			TotalDamage += static_cast<float>(*BodyCount) * ShooterWeapon->GetDamage();
		}

		// Skip zero-damage results.
		if (TotalDamage <= 0.0f)
		{
			continue;
		}

		UGameplayStatics::ApplyDamage(
			HitCharacter,
			TotalDamage,
			InstigatorController,
			ShooterWeapon,
			UDamageType::StaticClass()
		);
	}
}

void ULagCompensationComponent::ServerScoreRequest_Implementation(
	APartyCharacter* HitCharacter,
	const FVector_NetQuantize TraceStart,
	const FVector_NetQuantize HitLocation,
	const float HitTime)
{
	const FServerSideRewindResult Confirm = ServerSideRewind(HitCharacter, TraceStart, HitLocation, HitTime);

	if (HitCharacter && PartyCharacter && PartyCharacter->GetEquippedWeapon() && Confirm.bHitConfirmed)
	{
		AWeapon* EquippedWeapon = PartyCharacter->GetEquippedWeapon();
		const float Damage = Confirm.bHeadShot ? EquippedWeapon->GetHeadshotDamage() : EquippedWeapon->GetDamage();
		
		UGameplayStatics::ApplyDamage(HitCharacter,
			Damage,
			PartyCharacter->GetController(),
			EquippedWeapon,
			UDamageType::StaticClass()
		);
	}
}
