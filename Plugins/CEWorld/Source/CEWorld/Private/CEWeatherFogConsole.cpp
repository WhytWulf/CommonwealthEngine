// SPDX-License-Identifier: MIT
// The game's god rays console command, "gr", which mods send at startup (a script's ExecuteConsoleCommand, an MCM
// action, a start-up command list) to tune the god rays. Taken as an Unreal console command, so it reaches here from
// the console, from APlayerController::ConsoleCommand (UEngine::Exec hands unknown words to the console manager) and
// from scripts. The engine's god rays are the sun's light scattered in the volumetric fog (CEWeatherFog.cpp), so:
//   gr on / gr off     the light shafts on or off (ce.Sky.LightShafts to 0 and back).
//   gr scale <n>       the light shafts' strength: ce.Sky.LightShafts = n (0..4). Public docs: "adjust the intensity
//                      of the light source and increase the size of God Rays and light volumes".
//   gr info            prints the state.
//   gr grid, maxcascade, quality, fog, fogcolor and anything else: accepted and logged once. grid is the tessellation
//   of the game's god rays light-volume mesh and quality its presets; Unreal's froxel fog has neither, and its own
//   quality follows the engine's scalability. maxcascade has no public description.
// Local and visual only: each machine draws its own, nothing is replicated. No rendering here (only a console
// variable is set), so it is safe on a null-RHI or headless run.

#include "CEWorld/CEWeatherFogConsole.h"
#include "CEWorld/CEWorldLog.h"
#include "HAL/IConsoleManager.h"

class UWorld;

FCEGodRaysCommand CEWorld::ParseGodRaysCommand(const TArray<FString>& Args)
{
	FCEGodRaysCommand Out;
	if (Args.IsEmpty()) return Out;
	Out.Sub = Args[0].ToLower();
	if (Out.Sub == TEXT("info") || Out.Sub == TEXT("status") || Out.Sub == TEXT("help")) Out.Kind = FCEGodRaysCommand::EKind::Info;
	else if (Out.Sub == TEXT("on")) Out.Kind = FCEGodRaysCommand::EKind::On;
	else if (Out.Sub == TEXT("off")) Out.Kind = FCEGodRaysCommand::EKind::Off;
	else if (Out.Sub == TEXT("scale"))
	{
		float Value = 0.f;
		if (Args.IsValidIndex(1) && LexTryParseString(Value, *Args[1]) && FMath::IsFinite(Value))
		{
			Out.Kind = FCEGodRaysCommand::EKind::Scale;
			Out.Value = FMath::Clamp(Value, 0.f, 4.f);
		}
		else Out.Kind = FCEGodRaysCommand::EKind::Invalid;
	}
	else Out.Kind = FCEGodRaysCommand::EKind::Ignored;
	return Out;
}

namespace
{
	/** While "gr off": the strength "gr on" brings back (game thread only, like the console). */
	bool bGodRaysOff = false;
	float GodRaysOnStrength = 1.f;
	/** Ignored sub-commands already logged (once each). */
	TSet<FString> LoggedIgnored;

	IConsoleVariable* LightShafts()
	{
		static IConsoleVariable* Var = nullptr;
		if (!Var) Var = IConsoleManager::Get().FindConsoleVariable(TEXT("ce.Sky.LightShafts"));
		return Var;
	}

	void SetLightShafts(float Value)
	{
		if (IConsoleVariable* Var = LightShafts()) Var->Set(Value, ECVF_SetByConsole);
	}

	void RunGodRays(const TArray<FString>& Args, UWorld*, FOutputDevice& Ar)
	{
		const FCEGodRaysCommand Command = CEWorld::ParseGodRaysCommand(Args);
		IConsoleVariable* Var = LightShafts();
		if (!Var)
		{
			UE_LOG(LogCEWorld, Warning, TEXT("gr: ce.Sky.LightShafts isn't there; ignored."));
			return;
		}
		FString Text;
		switch (Command.Kind)
		{
		case FCEGodRaysCommand::EKind::Info:
			break;
		case FCEGodRaysCommand::EKind::On:
			if (bGodRaysOff) SetLightShafts(GodRaysOnStrength);
			bGodRaysOff = false;
			break;
		case FCEGodRaysCommand::EKind::Off:
			if (!bGodRaysOff)
			{
				const float Now = Var->GetFloat();
				GodRaysOnStrength = Now > 0.f ? Now : 1.f;
				bGodRaysOff = true;
			}
			SetLightShafts(0.f);
			break;
		case FCEGodRaysCommand::EKind::Scale:
			// While off, it's the strength they come back at.
			GodRaysOnStrength = Command.Value;
			if (!bGodRaysOff) SetLightShafts(Command.Value);
			break;
		case FCEGodRaysCommand::EKind::Invalid:
			Text = FString::Printf(TEXT("gr %s: needs a number (e.g. gr %s 1)"), *Command.Sub, *Command.Sub);
			UE_LOG(LogCEWorld, Warning, TEXT("%s"), *Text);
			Ar.Log(Text);
			return;
		case FCEGodRaysCommand::EKind::Ignored:
		{
			const FString Line = FString::Join(Args, TEXT(" "));
			bool bSeen = false;
			LoggedIgnored.Add(Command.Sub, &bSeen);
			if (!bSeen) UE_LOG(LogCEWorld, Log, TEXT("gr %s: the engine's god rays have no counterpart; accepted, ignored."), *Line);
			Ar.Log(FString::Printf(TEXT("gr %s: accepted (no effect in this engine)"), *Line));
			return;
		}
		}
		Text = FString::Printf(TEXT("God rays %s, scale %.2f (ce.Sky.LightShafts = %.2f)"), bGodRaysOff ? TEXT("off") : TEXT("on"),
			bGodRaysOff ? GodRaysOnStrength : Var->GetFloat(), Var->GetFloat());
		UE_LOG(LogCEWorld, Log, TEXT("gr: %s"), *Text);
		Ar.Log(Text);
	}

	FAutoConsoleCommandWithWorldArgsAndOutputDevice CmdGodRays(TEXT("gr"),
		TEXT("The game's god rays command: gr on|off, gr scale <n> (ce.Sky.LightShafts), gr info. grid/maxcascade/quality/fog are accepted and ignored."),
		FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic(&RunGodRays));
}
