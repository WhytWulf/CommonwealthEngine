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

	// Sound categories (mute, pause, volume) and mix snapshots: accepted, without a mixer to change yet.
	const FName Category(TEXT("SoundCategory"));
	for (const TCHAR* Name : { TEXT("Mute"), TEXT("UnMute"), TEXT("Pause"), TEXT("UnPause"), TEXT("SetVolume"), TEXT("SetFrequency") })
	{
		V.RegisterNative(Category, Name, [](FNativeCall&) {});
	}
	const FName Snapshot(TEXT("SoundCategorySnapshot"));
	V.RegisterNative(Snapshot, TEXT("Push"), [](FNativeCall& C) { C.Result = SV::MakeBool(true); });
	V.RegisterNative(Snapshot, TEXT("Remove"), [](FNativeCall&) {});
}
