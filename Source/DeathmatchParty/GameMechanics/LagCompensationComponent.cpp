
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

void ULagCompensationComponent::SaveFramePackage()
{
	FFramePackage ThisFrame;
	SaveFramePackage(ThisFrame);
	FrameHistory.AddHead(ThisFrame);

	float HistoryLength = FrameHistory.GetHead()->GetValue().Time - FrameHistory.GetTail()->GetValue().Time;

	while (HistoryLength > MaxRecordTime)
	{
		FrameHistory.RemoveNode(FrameHistory.GetTail());
		HistoryLength = FrameHistory.GetHead()->GetValue().Time - FrameHistory.GetTail()->GetValue().Time;
	}
}

void ULagCompensationComponent::TickComponent(
	float DeltaTime, ELevelTick TickType,
	FActorComponentTickFunction* ThisTickFunction)
{
	Super::TickComponent(DeltaTime, TickType, ThisTickFunction);

	if (PartyCharacter != nullptr && PartyCharacter->HasAuthority())
	{
		SaveFramePackage();
	}
}

void ULagCompensationComponent::SaveFramePackage(FFramePackage& FramePackage)
{
	PartyCharacter = PartyCharacter == nullptr ? Cast<APartyCharacter>(GetOwner()) : PartyCharacter;

	if (PartyCharacter)
	{
		FramePackage.Time = GetWorld()->GetTimeSeconds();
		FramePackage.PartyCharacter = PartyCharacter;
		for (auto& BoxPair : PartyCharacter->HitCollisionBoxes)
		{
			FBoxInformation BoxInformation;
			BoxInformation.Location = BoxPair.Value->GetComponentLocation();
			BoxInformation.Rotation = BoxPair.Value->GetComponentRotation();
			BoxInformation.BoxExtent = BoxPair.Value->GetScaledBoxExtent();
			
			FramePackage.HitBoxInfo.Add(BoxPair.Key, BoxInformation);
		}
	}
}

FFramePackage ULagCompensationComponent::FrameInterpolation(
	const FFramePackage& OlderFrame,
	const FFramePackage& YoungerFrame,
	float HitTime)
{
	const float Interval = YoungerFrame.Time - OlderFrame.Time;

	// Normalized alpha across the bracketing interval. A degenerate interval
	// (two frames at the same time) resolves to the younger frame.
	const float Alpha = (Interval <= KINDA_SMALL_NUMBER)
		? 1.0f
		: FMath::Clamp((HitTime - OlderFrame.Time) / Interval, 0.0f, 1.0f);

	FFramePackage InterpolatedFrame;
	InterpolatedFrame.Time = HitTime;

	for (auto& YoungerPair : YoungerFrame.HitBoxInfo)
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

void ULagCompensationComponent::MoveBoxes(
	const APartyCharacter* HitCharacter,
	const FFramePackage& Package)
{
	if (HitCharacter == nullptr)
	{
		return;
	}

	for (auto& HitBoxPair : HitCharacter->HitCollisionBoxes)
	{
		// Safe lookup: skip boxes absent from the snapshot instead of asserting.
		const FBoxInformation* BoxInfo = Package.HitBoxInfo.Find(HitBoxPair.Key);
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

FFramePackage ULagCompensationComponent::GetFrameToCheck(
	APartyCharacter* HitCharacter,
	const float HitTime)
{
	if (HitCharacter == nullptr || !HitCharacter->GetLagCompensationComponent())
	{
		return FFramePackage();
	}

	const TDoubleLinkedList<FFramePackage>& History = HitCharacter->GetLagCompensationComponent()->FrameHistory;
	if (History.GetHead() == nullptr || History.GetTail() == nullptr)
	{
		return FFramePackage();
	}

	const float OldestHistoryTime = History.GetTail()->GetValue().Time;
	const float NewestHistoryTime = History.GetHead()->GetValue().Time;

	// Section 9 out-of-range policy: older than the oldest frame OR newer than the
	// newest frame is invalid in Slice 1 (do not clamp to the newest frame).
	if (HitTime < OldestHistoryTime || HitTime > NewestHistoryTime)
	{
		return FFramePackage();
	}

	// Exact frame match returns that frame directly (covers the single-frame case).
	for (auto It = begin(History); It; ++It)
	{
		if (FMath::IsNearlyEqual((*It).Time, HitTime, KINDA_SMALL_NUMBER))
		{
			FFramePackage ExactFrame = *It;
			ExactFrame.PartyCharacter = HitCharacter;
			return ExactFrame;
		}
	}

	// Bracketing pair: the NEWEST frame with Time <= HitTime is the older partner.
	// History is newest-first, so walking head->tail the first qualifying node is
	// the correct older frame; break immediately (the old code kept overwriting and
	// landed on the oldest eligible frame).
	TDoubleLinkedList<FFramePackage>::TDoubleLinkedListNode* OlderFrame = nullptr;
	for (auto It = begin(History); It; ++It)
	{
		if ((*It).Time <= HitTime)
		{
			OlderFrame = It.GetNode();
			break;
		}
	}

	if (OlderFrame == nullptr)
	{
		return FFramePackage();
	}

	// GetPrevNode points toward the head (newer), giving the younger partner.
	TDoubleLinkedList<FFramePackage>::TDoubleLinkedListNode* YoungerFrame = OlderFrame->GetPrevNode();
	if (YoungerFrame == nullptr)
	{
		// Older is the newest frame with no newer neighbor; exact matches are handled
		// above, so fall back to that frame rather than dereferencing null.
		FFramePackage SingleFrame = OlderFrame->GetValue();
		SingleFrame.PartyCharacter = HitCharacter;
		return SingleFrame;
	}

	FFramePackage FrameToCheck = FrameInterpolation(OlderFrame->GetValue(), YoungerFrame->GetValue(), HitTime);
	FrameToCheck.PartyCharacter = HitCharacter;

	return FrameToCheck;
}

FServerSideRewindResult ULagCompensationComponent::ProjectileServerSideRewind(
	APartyCharacter* HitCharacter,
	const FVector_NetQuantize& TraceStart,
	const FVector_NetQuantize100& InitVelocity,
	float HitTime)
{
	FFramePackage FrameToCheck = GetFrameToCheck(HitCharacter, HitTime);
	return ProjectileConfirmHit(FrameToCheck, HitCharacter, TraceStart, InitVelocity, HitTime);
}

FServerSideRewindResult ULagCompensationComponent::ConfirmHit(
	const FFramePackage& Package,
	const APartyCharacter* HitCharacter,
	const FVector_NetQuantize& TraceStart,
	const FVector_NetQuantize& HitLocation)
{
	// An empty snapshot means an invalid frame lookup (empty/single-frame/out-of-window).
	if (HitCharacter == nullptr || Package.HitBoxInfo.Num() == 0)
	{
		return FServerSideRewindResult();
	}

	// RAII guard restores hitbox transforms + collision and mesh collision on scope
	// exit, including the miss path and any early return. Rewind temporarily mutates
	// the character's boxes, hence the cast away from the nominal const parameter.
	FScopedRewindRestore RestoreGuard(const_cast<APartyCharacter*>(HitCharacter));

	MoveBoxes(HitCharacter, Package);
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
	const FFramePackage& Package,
	const APartyCharacter* HitCharacter,
	const FVector_NetQuantize& TraceStart,
	const FVector_NetQuantize100& InitVelocity,
	float HitTime)
{
	// An empty snapshot means an invalid frame lookup (empty/single-frame/out-of-window).
	if (HitCharacter == nullptr || Package.HitBoxInfo.Num() == 0)
	{
		return FServerSideRewindResult();
	}

	// RAII guard restores hitbox transforms + collision and mesh collision on scope
	// exit, including the miss path and any early return.
	FScopedRewindRestore RestoreGuard(const_cast<APartyCharacter*>(HitCharacter));

	MoveBoxes(HitCharacter, Package);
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
	TArray<FFramePackage> FramesToCheck;

	for (APartyCharacter* HitCharacter : HitCharacters)
	{
		FramesToCheck.Add(GetFrameToCheck(HitCharacter, HitTime));
	}

	return ShotgunConfirmHit(FramesToCheck, TraceStart, HitLocations);
}

FShotgunServerSideRewindResult ULagCompensationComponent::ShotgunConfirmHit(
	const TArray<FFramePackage>& FramePackages,
	const FVector_NetQuantize& TraceStart,
	const TArray<FVector_NetQuantize>& HitLocations)
{
	FShotgunServerSideRewindResult ShotgunResult;

	if (GetWorld() == nullptr)
	{
		return FShotgunServerSideRewindResult();
	}

	// Cache every character we rewind so the RAII guard restores all of them on
	// scope exit (hit, miss, or early return). Invalid frames carry a null character.
	TArray<APartyCharacter*> RewoundCharacters;
	for (const FFramePackage& Frame : FramePackages)
	{
		if (Frame.PartyCharacter != nullptr && Frame.HitBoxInfo.Num() > 0)
		{
			RewoundCharacters.AddUnique(Frame.PartyCharacter);
		}
	}
	FScopedRewindRestore RestoreGuard(RewoundCharacters);

	// Move boxes to historical transforms and enable head boxes for the head pass.
	for (const FFramePackage& Frame : FramePackages)
	{
		if (Frame.PartyCharacter == nullptr || Frame.HitBoxInfo.Num() == 0)
		{
			continue;
		}

		MoveBoxes(Frame.PartyCharacter, Frame);
		EnableCharacterMeshCollision(Frame.PartyCharacter, ECollisionEnabled::NoCollision);

		UBoxComponent* HeadBox = Frame.PartyCharacter->HitCollisionBoxes.FindRef(FName("head"));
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
	for (const FFramePackage& Frame : FramePackages)
	{
		if (Frame.PartyCharacter == nullptr || Frame.HitBoxInfo.Num() == 0)
		{
			continue;
		}
		
		for (auto& HitBoxPair : Frame.PartyCharacter->HitCollisionBoxes)
		{
			if (HitBoxPair.Value != nullptr)
			{
				HitBoxPair.Value->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
				HitBoxPair.Value->SetCollisionResponseToChannel(ECC_HitBox, ECR_Block);
			}
		}

		UBoxComponent* HeadBox = Frame.PartyCharacter->HitCollisionBoxes.FindRef(FName("head"));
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
	const FFramePackage FrameToCheck = GetFrameToCheck(HitCharacter, HitTime);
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
