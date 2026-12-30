// SPDX-License-Identifier: MIT
#include "CEGraphicsSettings.h"
#include "CESettings.h"
#include "CommonwealthEngine.h"
#include "CEWorld/CECellActor.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "UObject/Class.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UnrealType.h"

namespace
{
	/**
	 * NVIDIA's console variables and Blueprint libraries, by name only (checked against the DLSS 8.9.0 / Streamline
	 * 2.14 plugin sources). Correct them here if a plugin update renames one.
	 */
	namespace Nv
	{
		// DLSS Super Resolution (DLAA when the screen percentage is 100). 0/1, read each frame.
		const TCHAR* DlssEnable = TEXT("r.NGX.DLSS.Enable");
		// DLSS-SR/DLAA model: 0 the plugin's default for the mode, 11 K, 12 L, 13 M (DLSS 4.5's second transformer models).
		const TCHAR* DlssPreset = TEXT("r.NGX.DLSS.Preset");
		// DLSS needs the temporal upscaler path (UDLSSLibrary::EnableDLSS sets both too).
		const TCHAR* TemporalUpscaler = TEXT("r.TemporalAA.Upscaler");
		const TCHAR* TemporalUpsampling = TEXT("r.TemporalAA.Upsampling");
		// Frame generation: 0 off, 1 on (2 auto, 3 dynamic); frames generated per rendered one 1..3 (2x..4x).
		const TCHAR* FrameGenEnable = TEXT("r.Streamline.DLSSG.Enable");
		const TCHAR* FrameGenCount = TEXT("r.Streamline.DLSSG.FramesToGenerate");
		// Reflex: 0/1, mode 0 off / 1 low latency / 2 low latency + boost. (t., not r.)
		const TCHAR* ReflexEnable = TEXT("t.Streamline.Reflex.Enable");
		const TCHAR* ReflexMode = TEXT("t.Streamline.Reflex.Mode");

		// The plugins' Blueprint libraries: static UFUNCTION bool IsXSupported(), which also check the GPU and driver.
		const TCHAR* DlssLibrary = TEXT("/Script/DLSSBlueprint.DLSSLibrary");
		const TCHAR* DlssSupported = TEXT("IsDLSSSupported");
		const TCHAR* FrameGenLibrary = TEXT("/Script/StreamlineDLSSGBlueprint.StreamlineLibraryDLSSG");
		const TCHAR* FrameGenSupported = TEXT("IsDLSSGSupported");
		const TCHAR* ReflexLibrary = TEXT("/Script/StreamlineReflexBlueprint.StreamlineLibraryReflex");
		const TCHAR* ReflexSupported = TEXT("IsReflexSupported");

		const int32 Presets[] = { 0, 11, 12, 13 };
		const TCHAR* PresetNames[] = { TEXT("Default (NVIDIA's pick per mode)"), TEXT("K: transformer (DLSS 4)"), TEXT("L: transformer 2, ultra performance (DLSS 4.5)"), TEXT("M: transformer 2, performance (DLSS 4.5)") };
	}

	IConsoleVariable* Find(const TCHAR* Name) { return IConsoleManager::Get().FindConsoleVariable(Name); }

	/** Sets an int variable if it exists and differs; true if it changed. */
	bool SetInt(const TCHAR* Name, int32 Value, EConsoleVariableFlags Priority)
	{
		IConsoleVariable* Var = Find(Name);
		if (!Var || Var->GetInt() == Value) return false;
		Var->Set(Value, Priority);
		return Var->GetInt() == Value;
	}

	/** A plugin library's static bool UFUNCTION, called by name (false if the plugin isn't loaded). */
	bool CallSupported(const TCHAR* ClassPath, const TCHAR* Function)
	{
		UClass* Class = FindObject<UClass>(nullptr, ClassPath);
		UFunction* Fn = Class ? Class->FindFunctionByName(FName(Function)) : nullptr;
		const FBoolProperty* Return = Fn ? CastField<FBoolProperty>(Fn->GetReturnProperty()) : nullptr;
		if (!Return || Fn->NumParms != 1 || !Fn->HasAnyFunctionFlags(FUNC_Static)) return false;
		TArray<uint8, TInlineAllocator<16>> Params;
		Params.SetNumZeroed(FMath::Max<int32>(Fn->ParmsSize, 1));
		Class->GetDefaultObject()->ProcessEvent(Fn, Params.GetData());
		return Return->GetPropertyValue_InContainer(Params.GetData());
	}

	/** Asked once the engine is up (the libraries refuse before PostEngineInit), then kept. */
	bool Supported(TOptional<bool>& Cache, const TCHAR* CVar, const TCHAR* ClassPath, const TCHAR* Function)
	{
		if (Cache.IsSet()) return *Cache;
		if (IsRunningDedicatedServer() || !Find(CVar)) return false;
		if (!GEngine || !GEngine->IsInitialized()) return false;
		Cache = CallSupported(ClassPath, Function);
		UE_LOG(LogCommonwealth, Log, TEXT("Graphics: %s %s"), Function, *Cache ? TEXT("yes") : TEXT("no (plugin loaded, GPU or driver unsupported)"));
		return *Cache;
	}
	TOptional<bool> DlssCache, FrameGenCache, ReflexCache;
}

bool CEGraphics::IsDlssPluginLoaded() { return Find(Nv::DlssEnable) != nullptr; }
bool CEGraphics::IsDlssAvailable() { return Supported(DlssCache, Nv::DlssEnable, Nv::DlssLibrary, Nv::DlssSupported); }
bool CEGraphics::IsFrameGenAvailable() { return Supported(FrameGenCache, Nv::FrameGenEnable, Nv::FrameGenLibrary, Nv::FrameGenSupported); }
bool CEGraphics::IsReflexAvailable() { return Supported(ReflexCache, Nv::ReflexEnable, Nv::ReflexLibrary, Nv::ReflexSupported); }
int32 CEGraphics::NumDlssPresets() { return UE_ARRAY_COUNT(Nv::Presets); }
FString CEGraphics::DlssPresetName(int32 Index) { return Nv::PresetNames[FMath::Clamp(Index, 0, NumDlssPresets() - 1)]; }

void CEGraphics::Apply(const FCESettings& S, UWorld* World)
{
	if (IsRunningDedicatedServer()) return;
	// Below the console, command line and device profile (-dpcvars): a test's own values win.
	constexpr EConsoleVariableFlags Game = ECVF_SetByGameSetting;

	// Lighting: game-style / screen-space GI / Lumen GI (+ its reflections), MegaLights. Re-lights loaded cells.
	bool bRelight = SetInt(TEXT("ce.Lighting"), S.Lighting == 2 ? 1 : 0, Game);
	bRelight |= SetInt(TEXT("ce.Lighting.ScreenGI"), S.Lighting >= 1 ? 1 : 0, Game);
	bRelight |= SetInt(TEXT("ce.Lighting.LumenReflections"), S.bRayTracedReflections ? 1 : 0, Game);
	if (SetInt(TEXT("ce.MegaLights"), S.bMegaLights ? 1 : 0, Game)) bRelight = true; // (its own delegate switches MegaLights)
	if (bRelight && World) ACECellActor::RefreshLighting(World);

	// Anti-aliasing / upscaler. DLSS replaces the temporal upscaler, so the method stays TSR under it.
	const bool bDlss = S.AntiAliasing == AA_DLSS && IsDlssAvailable();
	static const int32 Methods[] = { 4, 2, 1, 0, 4 };
	SetInt(TEXT("r.AntiAliasingMethod"), Methods[FMath::Min<int32>(S.AntiAliasing, AA_Num - 1)], Game);
	if (IsDlssAvailable())
	{
		// Set by code: above the plugin's own (it sets these at command-line priority); the console still wins.
		if (bDlss)
		{
			SetInt(Nv::TemporalUpscaler, 1, ECVF_SetByCode);
			SetInt(Nv::TemporalUpsampling, 1, ECVF_SetByCode);
			SetInt(Nv::DlssPreset, Nv::Presets[FMath::Clamp<int32>(S.DlssPreset, 0, NumDlssPresets() - 1)], ECVF_SetByCode);
		}
		SetInt(Nv::DlssEnable, bDlss ? 1 : 0, ECVF_SetByCode);
	}
	if (IsFrameGenAvailable())
	{
		if (S.FrameGeneration > 0) SetInt(Nv::FrameGenCount, FMath::Clamp<int32>(S.FrameGeneration, 1, 3), ECVF_SetByCode);
		SetInt(Nv::FrameGenEnable, S.FrameGeneration > 0 ? 1 : 0, ECVF_SetByCode);
	}
	if (IsReflexAvailable())
	{
		if (S.Reflex > 0) SetInt(Nv::ReflexMode, FMath::Clamp<int32>(S.Reflex, 1, 2), ECVF_SetByCode);
		SetInt(Nv::ReflexEnable, S.Reflex > 0 ? 1 : 0, ECVF_SetByCode);
	}

	// Textures: how sharp the streamer keeps them (live), the largest side kept (textures loaded from then on) and
	// their share of video memory (the streaming pool adapts within it: CETextureStreaming::UpdateVideoMemory).
	static const int32 MipBias[] = { 2, 1, 0, 0 };
	static const int32 MaxSize[] = { 1024, 2048, 2048, 4096 };
	static const float Budget[] = { 0.3f, 0.35f, 0.4f, 0.4f };
	const int32 Texture = FMath::Clamp<int32>(S.TextureQuality, 0, 3);
	SetInt(TEXT("r.Streaming.MipBias"), MipBias[Texture], Game);
	SetInt(TEXT("ce.Texture.MaxSize"), MaxSize[Texture], Game);
	if (IConsoleVariable* Fraction = Find(TEXT("ce.Texture.BudgetFraction")); Fraction && !FMath::IsNearlyEqual(Fraction->GetFloat(), Budget[Texture]))
	{
		Fraction->Set(Budget[Texture], Game);
	}

	// Carried lights: a bulb (ce.PipboyLight.Style 1) or the records' look; lit lights rebuild with it.
	SetInt(TEXT("ce.PipboyLight.Style"), S.PipboyLightStyle == 0 ? 1 : 0, Game);

	// Frame rate readout: Unreal's own stat fps / stat unit on the game viewport.
	if (UGameViewportClient* Viewport = World ? World->GetGameViewport() : nullptr)
	{
		auto Show = [Viewport](const TCHAR* Stat, const TCHAR* Command, bool bOn)
		{
			if (Viewport->IsStatEnabled(Stat) != bOn) Viewport->ConsoleCommand(Command);
		};
		Show(TEXT("FPS"), TEXT("stat fps"), S.ShowFps >= 1);
		Show(TEXT("Unit"), TEXT("stat unit"), S.ShowFps >= 2);
	}
}
