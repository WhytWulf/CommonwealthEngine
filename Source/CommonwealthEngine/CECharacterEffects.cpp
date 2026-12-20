// SPDX-License-Identifier: MIT
// Effect shaders on characters (EffectShader.Play from scripts: the cryo residents' frost). The server keeps which play
// (replicated); every machine draws the latest as a membrane: an overlay material over each of the body's meshes,
// faded by the shader's envelopes (CEData/EffectShader.h).
#include "CECharacter.h"
#include "CEData/EffectShader.h"
#include "CEData/FormDatabase.h"
#include "CEData/RecordData.h"
#include "CEWorld/CEAssetCache.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEWorldLog.h"
#include "CEWorld/CEWorldSubsystem.h"
#include "Components/MeshComponent.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "Materials/MaterialInstanceDynamic.h"

namespace
{
	TAutoConsoleVariable<bool> CVarEffectShaders(TEXT("ce.EffectShaders"), true, TEXT("Draws effect shaders (membranes such as frost) on characters."));
	TAutoConsoleVariable<float> CVarMembraneBrightness(TEXT("ce.EffectShaders.Brightness"), 1.f, TEXT("Scales effect shader membranes' light."));
}

void ACECharacter::PlayEffectShader(const FFormKey& Shader, float Seconds)
{
	if (!HasAuthority() || Shader.IsNull()) return;
	PlayingShaders.RemoveAll([&](const FCEPlayingShader& P) { return P.Shader.ToKey() == Shader; });
	if (Seconds != 0.f)
	{
		FCEPlayingShader& P = PlayingShaders.AddDefaulted_GetRef();
		P.Shader = FCEFormRef(Shader);
		P.EndTime = Seconds > 0.f ? float(GetWorld()->GetTimeSeconds() + Seconds) : -1.f;
	}
	ShowEffectShader();
}

void ACECharacter::ShowEffectShader()
{
	const FFormKey Want = PlayingShaders.Num() && CVarEffectShaders.GetValueOnGameThread() ? PlayingShaders.Last().Shader.ToKey() : FFormKey();
	if (Want != ShaderShown)
	{
		ShaderShown = Want;
		ShaderOverlay = nullptr;
		ShaderData.Reset();
		TSharedPtr<FEffectShader> Shader;
		ShaderOverlay = CEEffects::MakeShaderOverlay(this, Want, Shader, *GetScriptReference().ToString());
		if (ShaderOverlay)
		{
			ShaderData = Shader;
			ShaderStarted = GetWorld()->GetTimeSeconds();
		}
	}
	// On every mesh the body has now (parts are remade as the body is rebuilt).
	TInlineComponentArray<UMeshComponent*> Meshes(this);
	for (UMeshComponent* Part : Meshes)
	{
		if (Part->GetOverlayMaterial() != ShaderOverlay) Part->SetOverlayMaterial(ShaderOverlay);
	}
	TickEffectShader();
}

void ACECharacter::TickEffectShader()
{
	if (HasAuthority() && PlayingShaders.Num())
	{
		const float Now = float(GetWorld()->GetTimeSeconds());
		if (PlayingShaders.RemoveAll([Now](const FCEPlayingShader& P) { return P.EndTime >= 0.f && P.EndTime <= Now; }) > 0)
		{
			ShowEffectShader();
			return;
		}
	}
	if (!ShaderOverlay || !ShaderData) return;
	CEEffects::TickShaderOverlay(*ShaderOverlay, *ShaderData, float(GetWorld()->GetTimeSeconds() - ShaderStarted));
}

namespace CEEffects
{
	UMaterialInstanceDynamic* MakeShaderOverlay(UObject* Outer, const FFormKey& Want, TSharedPtr<FEffectShader>& OutShader, const TCHAR* OnWhat)
	{
		OutShader.Reset();
		UWorld* WorldObj = Outer ? Outer->GetWorld() : nullptr;
		UCEWorldSubsystem* World = WorldObj && WorldObj->GetGameInstance() ? WorldObj->GetGameInstance()->GetSubsystem<UCEWorldSubsystem>() : nullptr;
		UCEAssetCache* Cache = World ? World->GetAssetCache() : nullptr;
		FString Error;
		const TSharedPtr<const FCEGameData> Data = World ? World->GetGameData(Error) : nullptr;
		FRecordData Record;
		TSharedPtr<FEffectShader> Shader = MakeShared<FEffectShader>();
		if (Want.IsNull() || !Cache || !Data || !Data->GetDatabase().Read(Want, Record, Error) || !CEData::DecodeEffectShader(Record, *Shader)
			|| (Shader->Flags & FEffectShader::NoMembrane))
		{
			if (!Want.IsNull()) UE_LOG(LogCEWorld, Warning, TEXT("Effect shader %s on %s: not drawn (unreadable or no membrane) %s"), *Want.ToString(), OnWhat, *Error);
			return nullptr;
		}
		const TCHAR* Base = Shader->IsAdditive() ? TEXT("/CEWorld/Materials/M_CE_Membrane.M_CE_Membrane")
			: TEXT("/CEWorld/Materials/M_CE_MembraneTranslucent.M_CE_MembraneTranslucent");
		UMaterialInterface* Material = LoadObject<UMaterialInterface>(nullptr, Base);
		if (!Material)
		{
			UE_LOG(LogCEWorld, Error, TEXT("Base material %s missing - run Scripts\\CreateMaterials.ps1 -Only M_CE_Membrane"), Base);
			return nullptr;
		}
		TArray<FString> Textures;
		if (!Shader->FillTexture.IsEmpty()) Textures.Add(Shader->FillTexture);
		if (!Shader->PaletteTexture.IsEmpty()) Textures.Add(Shader->PaletteTexture);
		FCEAssetLoadStats Stats;
		Cache->LoadTextures(Textures, {}, Stats);
		UTexture2D* Fill = Cache->FindTexture(Shader->FillTexture);
		UTexture2D* Palette = Cache->FindTexture(Shader->PaletteTexture);
		UMaterialInstanceDynamic* Overlay = UMaterialInstanceDynamic::Create(Material, Outer);
		if (Fill) Overlay->SetTextureParameterValue(TEXT("Fill"), Fill);
		if (Palette) Overlay->SetTextureParameterValue(TEXT("Palette"), Palette);
		Overlay->SetVectorParameterValue(TEXT("UVAnim"), FLinearColor(Shader->FillUVSpeed.X, Shader->FillUVSpeed.Y,
			Shader->FillUVScale.X != 0.f ? Shader->FillUVScale.X : 1.f, Shader->FillUVScale.Y != 0.f ? Shader->FillUVScale.Y : 1.f));
		const bool bPalette = Palette != nullptr;
		Overlay->SetVectorParameterValue(TEXT("MembraneFlags"), FLinearColor(Shader->EdgeFalloff, (Shader->Flags & FEffectShader::EdgeInverse) ? 1.f : 0.f,
			bPalette && (Shader->Flags & FEffectShader::MembraneGrayscaleColor) ? 1.f : 0.f, bPalette && (Shader->Flags & FEffectShader::MembraneGrayscaleAlpha) ? 1.f : 0.f));
		Overlay->SetScalarParameterValue(TEXT("Brightness"), CVarMembraneBrightness.GetValueOnGameThread());
		UE_LOG(LogCEWorld, Log, TEXT("Effect shader %s on %s: fill %s%s, palette %s%s, flags 0x%x, %s"), *Want.ToString(), OnWhat,
			*Shader->FillTexture, Fill ? TEXT("") : TEXT(" (missing)"), *Shader->PaletteTexture, Palette || Shader->PaletteTexture.IsEmpty() ? TEXT("") : TEXT(" (missing)"),
			Shader->Flags, Shader->IsAdditive() ? TEXT("added") : TEXT("blended"));
		OutShader = Shader;
		return Overlay;
	}

	void TickShaderOverlay(UMaterialInstanceDynamic& Overlay, const FEffectShader& Shader, float T)
	{
		FLinearColor Fill = Shader.FillColorAt(T);
		Fill.A = Shader.Fill.At(T);
		FLinearColor Edge = FLinearColor(Shader.EdgeColor);
		Edge.A = Shader.Edge.At(T);
		Overlay.SetVectorParameterValue(TEXT("FillColor"), Fill);
		Overlay.SetVectorParameterValue(TEXT("EdgeColor"), Edge);
	}

	bool AreShadersOn() { return CVarEffectShaders.GetValueOnGameThread(); }
}
