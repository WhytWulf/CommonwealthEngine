// SPDX-License-Identifier: MIT
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldLog.h"
#include "CEScript/ScriptVM.h"

using namespace CEScript;
using SV = FScriptValue;

void UCEScriptSubsystem::RegisterSoundNatives()
{
	FScriptVM& V = *VM;
	const FName Sound(TEXT("Sound"));
	auto Self = [this](const FNativeCall& C) { return FormOf(C.Self); };
	// int Play(ObjectReference akSource): an instance id the script can stop or turn down.
	V.RegisterNative(Sound, TEXT("Play"), [this, Self](FNativeCall& C)
	{
		C.Result = SV::MakeInt(PlaySound ? PlaySound(Self(C), ArgForm(C, 0), nullptr) : 0);
	});
	// bool PlayAndWait(ObjectReference akSource): returns once it has finished.
	V.RegisterNative(Sound, TEXT("PlayAndWait"), [this, Self](FNativeCall& C)
	{
		if (!PlaySound)
		{
			C.Result = SV::MakeBool(false);
			return;
		}
		const uint64 Stack = C.StackId;
		TWeakObjectPtr<UCEScriptSubsystem> WeakThis(this);
		const int32 Instance = PlaySound(Self(C), ArgForm(C, 0), [WeakThis, Stack]()
		{
			if (WeakThis.IsValid() && WeakThis->VM) WeakThis->VM->Resume(Stack, SV::MakeBool(true));
		});
		if (Instance) C.bPending = true;
		else C.Result = SV::MakeBool(false);
	});
	V.RegisterNative(Sound, TEXT("StopInstance"), [this](FNativeCall& C)
	{
		if (StopSound && C.Args.Num()) StopSound(C.Args[0].AsInt());
	});
	V.RegisterNative(Sound, TEXT("SetInstanceVolume"), [this](FNativeCall& C)
	{
		if (SetSoundVolume && C.Args.Num() >= 2) SetSoundVolume(C.Args[0].AsInt(), C.Args[1].AsFloat());
	});

	const FName Music(TEXT("MusicType"));
	V.RegisterNative(Music, TEXT("Add"), [this, Self](FNativeCall& C) { if (ChangeMusic) ChangeMusic(Self(C), true); });
	V.RegisterNative(Music, TEXT("Remove"), [this, Self](FNativeCall& C) { if (ChangeMusic) ChangeMusic(Self(C), false); });

	// Sound categories: mute, pause, volume, frequency, for the ears of the player the script runs for (the audio
	// subsystem applies them to every sound in the category or under it).
	const FName Category(TEXT("SoundCategory"));
	auto Control = [this](FNativeCall& C, TFunctionRef<void(FSoundCategoryControl&)> Change) { ControlSoundCategory(FormOf(C.Self), Change); };
	auto Number = [](const FNativeCall& C) { return C.Args.IsValidIndex(0) ? C.Args[0].AsFloat() : 1.f; };
	V.RegisterNative(Category, TEXT("Mute"), [Control](FNativeCall& C) { Control(C, [](FSoundCategoryControl& S) { S.bMuted = true; }); });
	V.RegisterNative(Category, TEXT("UnMute"), [Control](FNativeCall& C) { Control(C, [](FSoundCategoryControl& S) { S.bMuted = false; }); });
	V.RegisterNative(Category, TEXT("Pause"), [Control](FNativeCall& C) { Control(C, [](FSoundCategoryControl& S) { S.bPaused = true; }); });
	V.RegisterNative(Category, TEXT("UnPause"), [Control](FNativeCall& C) { Control(C, [](FSoundCategoryControl& S) { S.bPaused = false; }); });
	V.RegisterNative(Category, TEXT("SetVolume"), [Control, Number](FNativeCall& C) { const float To = FMath::Clamp(Number(C), 0.f, 1.f); Control(C, [To](FSoundCategoryControl& S) { S.Volume = To; }); });
	V.RegisterNative(Category, TEXT("SetFrequency"), [Control, Number](FNativeCall& C) { const float To = FMath::Clamp(Number(C), 0.1f, 4.f); Control(C, [To](FSoundCategoryControl& S) { S.Frequency = To; }); });
	const FName Snapshot(TEXT("SoundCategorySnapshot"));
	V.RegisterNative(Snapshot, TEXT("Push"), [](FNativeCall& C) { C.Result = SV::MakeBool(true); });
	V.RegisterNative(Snapshot, TEXT("Remove"), [](FNativeCall&) {});
}

void UCEScriptSubsystem::ControlSoundCategory(const FFormKey& Me, TFunctionRef<void(FSoundCategoryControl&)> Change)
{
	const FFormKey Acting = ActingPlayer();
	if (Me.IsNull()) return;
	const FFormKey Player = Acting == PlayerReference() ? FFormKey() : Acting;
	FSoundCategoryControl* Found = SoundCategoryControls.FindByPredicate([&](const FSoundCategoryControl& S) { return S.Player == Player && S.Category == Me; });
	if (!Found)
	{
		Found = &SoundCategoryControls.AddDefaulted_GetRef();
		Found->Player = Player;
		Found->Category = Me;
	}
	Change(*Found);
	++SoundCategoryRevision;
	UE_LOG(LogCEWorld, Verbose, TEXT("Sound category %s%s: volume %.2f%s%s, frequency %.2f"), *Me.ToString(), Player.IsNull() ? TEXT("") : *(TEXT(" for ") + Player.ToString()),
		Found->Volume, Found->bMuted ? TEXT(", muted") : TEXT(""), Found->bPaused ? TEXT(", paused") : TEXT(""), Found->Frequency);
}
