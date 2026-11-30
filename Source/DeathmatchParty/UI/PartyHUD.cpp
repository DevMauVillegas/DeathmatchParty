#include "UI/PartyHUD.h"

#include "Blueprint/UserWidget.h"
#include "Components/HorizontalBox.h"
#include "Blueprint/WidgetLayoutLibrary.h"
#include "Components/CanvasPanelSlot.h"
#include "Components/ProgressBar.h"
#include "Components/TextBlock.h"
#include "GameState/PartyGameState.h"
#include "Kismet/GameplayStatics.h"
#include "PartyTypes/Announcements.h"
#include "PlayerController/PartyPlayerController.h"
#include "PlayerState/PartyPlayerState.h"
#include "UI/CharacterOverlay.h"
#include "UI/ElimAnnouncement.h"
#include "UI/WarmupAnnouncement.h"

void APartyHUD::BeginPlay()
{
	Super::BeginPlay();

	PartyPlayerController = Cast<APartyPlayerController>(GetOwningPlayerController());
	if (PartyPlayerController == nullptr)
	{
		return;
	}
	
	CharacterOverlay = CreateWidget<UCharacterOverlay>(PartyPlayerController, CharacterOverlayClass);
}

void APartyHUD::DrawHUD()
{
	Super::DrawHUD();

	if (GEngine == nullptr)
	{
		return;
	}
	
	FVector2D ViewPortSize;
	GEngine->GameViewport->GetViewportSize(ViewPortSize);

	const FVector2D ViewPortCenter(ViewPortSize.X / 2.f, ViewPortSize.Y / 2.f);

	float SpreadScaled = CrosshairSpreadMax * HUDPackage.CrosshairSpread;
	
	/*if (HUDPackage.CrosshairCenter)
	{
		FVector2D Spread(0.f, 0.f);
		DrawCrosshair(HUDPackage.CrosshairCenter, ViewPortCenter, Spread, HUDPackage.CrosshairColor);
	}*/
	if (HUDPackage.CrosshairTop)
	{
		FVector2D Spread(0.f, 0.f);
		Spread.Y = -SpreadScaled;
		DrawCrosshair(HUDPackage.CrosshairTop, ViewPortCenter, Spread, HUDPackage.CrosshairColor);
	}
	if (HUDPackage.CrosshairBottom)
	{
		FVector2D Spread(0.f, 0.f);
		Spread.Y = SpreadScaled;
		DrawCrosshair(HUDPackage.CrosshairBottom, ViewPortCenter, Spread, HUDPackage.CrosshairColor);
	}
	if (HUDPackage.CrosshairLeft)
	{
		FVector2D Spread(0.f, 0.f);
		Spread.X = -SpreadScaled;
		DrawCrosshair(HUDPackage.CrosshairLeft, ViewPortCenter, Spread, HUDPackage.CrosshairColor);
	}
	if (HUDPackage.CrosshairRight)
	{
		FVector2D Spread(0.f, 0.f);
		Spread.X = SpreadScaled;
		DrawCrosshair(HUDPackage.CrosshairRight, ViewPortCenter, Spread, HUDPackage.CrosshairColor);
	}
}

void APartyHUD::AddCharacterOverlay()
{
	if (CharacterOverlay)
	{
		CharacterOverlay->AddToViewport();

		// WarmupWidget only exists if AddAnnouncement ran during WaitingToStart.
		// A mid-game join (match already InProgress) never creates it, so guard
		// the dereference instead of crashing.
		if (WarmupWidget)
		{
			WarmupWidget->SetVisibility(ESlateVisibility::Hidden);
		}
	}
}

void APartyHUD::AddAnnouncement()
{
	APlayerController* PlayerController = GetOwningPlayerController();
	if (PlayerController && WarmupWidgetClass)
	{
		WarmupWidget = CreateWidget<UWarmupAnnouncement>(PlayerController, WarmupWidgetClass);
		if (WarmupWidget)
		{
			WarmupWidget->AddToViewport();
		}
	}
}

void APartyHUD::AddElimAnnouncement(const FString& AttackerName, const FString& VictimName)
{
	if (PartyPlayerController && ElimAnnouncementClass)
	{
		if (UElimAnnouncement* ElimAnnouncementWidget = CreateWidget<UElimAnnouncement>(PartyPlayerController, ElimAnnouncementClass))
		{
			ElimAnnouncementWidget->SetElimAnnouncementText(AttackerName, VictimName);
			ElimAnnouncementWidget->AddToViewport();

			for (const auto Element : ElimElements)
			{
				if (Element && Element->ElimHorizontalBox)
				{
					if (UCanvasPanelSlot* CanvasPanelSlot = UWidgetLayoutLibrary::SlotAsCanvasSlot(Cast<UWidget>(Element->ElimHorizontalBox)))
					{
						const FVector2D Position = CanvasPanelSlot->GetPosition();
						const FVector2D NewPosition(Position.X, Position.Y - CanvasPanelSlot->GetSize().Y);

						CanvasPanelSlot->SetPosition(NewPosition);
					}
				}
			}

			ElimElements.Add(ElimAnnouncementWidget);
			
			FTimerHandle ElimAnnouncementTimer;
			FTimerDelegate ElimElementDelegate;
			ElimElementDelegate.BindUFunction(this, FName("ElimAnnouncementTimerFinished"),ElimAnnouncementWidget);

			GetWorldTimerManager().SetTimer(
				ElimAnnouncementTimer,
				ElimElementDelegate,
				ElimAnnouncementTime,
				false);
		}
		
	}
}

void APartyHUD::DrawCrosshair(UTexture2D* Texture, FVector2D ViewportCenter, FVector2D Spread, FLinearColor CrosshairColor)
{
	const float TextureWidth = Texture->GetSizeX();
	const float TextureHeight = Texture->GetSizeY();
	const FVector2D TextureDrawPoint(
		ViewportCenter.X - (TextureWidth / 2.f) + Spread.X,
		ViewportCenter.Y - (TextureHeight / 2.f) + Spread.Y);

	DrawTexture(
		Texture,
		TextureDrawPoint.X,
		TextureDrawPoint.Y,
		TextureWidth,
		TextureHeight,
		0.f,
		0.f,
		1.f,
		1.f,
		CrosshairColor);
}

void APartyHUD::ElimAnnouncementTimerFinished(UElimAnnouncement* ElementToRemove)
{
	if (ElementToRemove)
	{
		ElementToRemove->RemoveFromParent();
	}
}

void APartyHUD::SetShield(const float Current, const float Max)
{
	// The overlay is created in BeginPlay; guard writes that arrive before it
	// exists (same late-widget hazard as the Q-001 warmup guards).
	if (CharacterOverlay == nullptr)
	{
		return;
	}

	const float ShieldPercent = Max > 0.0f ? Current / Max : 0.0f;
	CharacterOverlay->ShieldBar->SetPercent(ShieldPercent);
	
	const int32 CeilShield = FMath::CeilToInt(Current);
	CharacterOverlay->ShieldText->SetText(FText::AsNumber(CeilShield));
}

void APartyHUD::SetHealth(const float Current, const float Max)
{
	if (CharacterOverlay == nullptr)
	{
		return;
	}

	const float HealthPercent = Max > 0.0f ? Current / Max : 0.0f;
	CharacterOverlay->HealthBar->SetPercent(HealthPercent);
	
	const int32 CeilHealth = FMath::CeilToInt(Current);
	CharacterOverlay->HealthText->SetText(FText::AsNumber(CeilHealth));
}

void APartyHUD::SetMatchTime(float NewTimerValue)
{
	if (CharacterOverlay == nullptr)
	{
		return;
	}

	if (NewTimerValue < 0.0f)
	{
		CharacterOverlay->TimerCountdown->SetText(FText());
		return;
	}
		
	const int32 Minutes = FMath::FloorToInt(NewTimerValue / 60);
	const int32 Seconds = NewTimerValue - Minutes * 60;

	const FString CountdownText = FString::Printf(TEXT("%02d:%02d"), Minutes, Seconds);
	CharacterOverlay->TimerCountdown->SetText(FText::FromString(CountdownText));
}

void APartyHUD::HandleCooldown()
{
	if (CharacterOverlay)
	{
		CharacterOverlay->RemoveFromParent();
	}
	if (WarmupWidget && WarmupWidget->WarmupText)
	{
		WarmupWidget->SetVisibility(ESlateVisibility::Visible);
		FString WarmupText = Announcements::NewMatchStartsIn;
		WarmupWidget->WarmupText->SetText(FText::FromString(WarmupText));

		APartyGameState* PGS = Cast<APartyGameState>(UGameplayStatics::GetGameState(this));
		if (PGS)
		{
			TArray<APartyPlayerState*> TopPlayers = PGS->TopScoringPlayers;

			const FString MVPText = bShowTeamScores ? GetTeamInfoText(PGS) : GetInfoText(TopPlayers);

			WarmupWidget->ScoreAnnouncement->SetText(FText::FromString(MVPText));
		}
	}
}

void APartyHUD::DisplayConnectionWarning(const bool bDisplayConnectionWarning)
{
	if (CharacterOverlay == nullptr)
	{
		return;
	}

	bDisplayConnectionWarning ?
		CharacterOverlay->PlayConnectionWarningAnimation() :
		CharacterOverlay->StopConnectionWarningAnimation();
}

void APartyHUD::ShowTeamScoresUpdated(const bool NewShowTeamScores)
{
	bShowTeamScores = NewShowTeamScores;

	if (bShowTeamScores)
	{
		// Initialize from the replicated GameState scores, not hardcoded zeros: a
		// mid-game joiner must see the current score, and the initial score
		// rep-notifies may have been lost before the HUD was ready.
		int32 RedScore = 0;
		int32 BlueScore = 0;
		if (const APartyGameState* PGS = Cast<APartyGameState>(UGameplayStatics::GetGameState(this)))
		{
			RedScore = static_cast<int32>(PGS->RedTeamScore);
			BlueScore = static_cast<int32>(PGS->BlueTeamScore);
		}
		SetRedTeamScore(RedScore);
		SetBlueTeamScore(BlueScore);

		// Restore visibility in case the team box was collapsed earlier (e.g. the
		// flag replicated after the match state and HideTeamUIElements ran first).
		if (CharacterOverlay && CharacterOverlay->TeamHorizontalBox)
		{
			CharacterOverlay->TeamHorizontalBox->SetVisibility(ESlateVisibility::Visible);
		}
	}
	else
	{
		HideTeamUIElements();
	}
}

void APartyHUD::SetScore(const int32 NewScore)
{
	if (CharacterOverlay == nullptr)
	{
		return;
	}

	CharacterOverlay->Score->SetText(FText::AsNumber(NewScore));
}

void APartyHUD::SetDefeats(const int32 NewDefeats)
{
	if (CharacterOverlay == nullptr)
	{
		return;
	}

	CharacterOverlay->Defeat->SetText(FText::AsNumber(NewDefeats));
}

void APartyHUD::SetWeaponAmmo(const int32 NewWeaponAmmo)
{
	if (CharacterOverlay == nullptr)
	{
		return;
	}

	CharacterOverlay->WeaponAmmo->SetText(FText::AsNumber(NewWeaponAmmo));
}

void APartyHUD::SetCarriedAmmo(const int32 NewCarriedAmmo)
{
	if (CharacterOverlay == nullptr)
	{
		return;
	}

	CharacterOverlay->TotalAmmo->SetText(FText::AsNumber(NewCarriedAmmo));
}

void APartyHUD::SetRedTeamScore(const int32 NewRedTeamScore)
{
	if (CharacterOverlay == nullptr)
	{
		return;
	}

	CharacterOverlay->RedTeamScore->SetText(FText::AsNumber(NewRedTeamScore));
}

void APartyHUD::SetBlueTeamScore(const int32 NewBlueTeamScore)
{
	if (CharacterOverlay == nullptr)
	{
		return;
	}

	CharacterOverlay->BlueTeamScore->SetText(FText::AsNumber(NewBlueTeamScore));
}

void APartyHUD::HideTeamUIElements()
{
	if (CharacterOverlay && CharacterOverlay->TeamHorizontalBox)
	{
		CharacterOverlay->TeamHorizontalBox->SetVisibility(ESlateVisibility::Collapsed);
	}
}

void APartyHUD::SetAnnouncementCountdown(const float NewAnnouncementCountdownTime)
{
	// A mid-game joiner never creates WarmupWidget (AddAnnouncement only runs in
	// WaitingToStart), yet the per-second countdown still ticks during Cooldown.
	// Guard the widget so that path cannot null-deref.
	if (WarmupWidget == nullptr)
	{
		return;
	}

	if (NewAnnouncementCountdownTime < 0.0f)
	{
		WarmupWidget->WarmupCountdown->SetText(FText());
		return;
	}
		
	const int32 Minutes = FMath::FloorToInt(NewAnnouncementCountdownTime / 60);
	const int32 Seconds = NewAnnouncementCountdownTime - Minutes * 60;

	const FString CountdownText = FString::Printf(TEXT("%02d:%02d"), Minutes, Seconds);
	WarmupWidget->WarmupCountdown->SetText(FText::FromString(CountdownText));
}

FString APartyHUD::GetTeamInfoText(const APartyGameState* PartyGameState)
{
	if (PartyGameState == nullptr)
	{
		return FString();
	}

	FString InfoString; 

	const int32 RedTeamScore = PartyGameState->RedTeamScore;
	const int32 BlueTeamScore = PartyGameState->BlueTeamScore;

	if (RedTeamScore == 0 && BlueTeamScore == 0)
	{
		InfoString = Announcements::ThereIsNoWinner;
	}

	else if (RedTeamScore == BlueTeamScore)
	{
		InfoString = Announcements::TeamsTie;
		InfoString.Append(Announcements::RedTeam);
		InfoString.Append(TEXT("\n"));
		InfoString.Append(Announcements::BlueTeam);
	}
	
	else if (RedTeamScore > BlueTeamScore)
	{
		InfoString = Announcements::WinnerTeam;
		InfoString.Append(Announcements::RedTeam);
	}

	else
	{
		InfoString = Announcements::WinnerTeam;
		InfoString.Append(Announcements::BlueTeam);
	}

	return InfoString;
}

FString APartyHUD::GetInfoText(const TArray<APartyPlayerState*>& PlayerStates)
{
	FString MVPText;
	if (PlayerStates.Num() == 0)
	{
		MVPText = Announcements::ThereIsNoWinner;
	}
	else if (PlayerStates.Num() == 1)
	{
		MVPText = FString::Printf(TEXT("MVP: \n%s"), *PlayerStates[0]->GetPlayerName());
	}
	else
	{
		MVPText = Announcements::MultipleWinners;
		for (auto TiedPlayer : PlayerStates)
		{
			MVPText.Append(FString::Printf(TEXT("%s\n"), *TiedPlayer->GetPlayerName()));
		}
	}

	return MVPText;
}