// SPDX-License-Identifier: MIT
// What scripts do to the players themselves: input enable layers, the game's menus (the race menu, SPECIAL) and their
// open / close events, the camera's perspective, idles, image space effects. The game module shows them (the
// subsystem's callbacks); with none set, scripts see the menus open and close at once, so none waits forever.
#include "CEScriptState.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldLog.h"
#include "CEData/RecordData.h"
#include "CEData/RenderRecords.h"
#include "Engine/World.h"
#include "CEWorld/CEGameData.h"

static TAutoConsoleVariable<bool> CVarEnbPatches(TEXT("ce.Render.EnbPatches"), false,
	TEXT("Use ENB patches' image space modifiers (they leave the look to an ENB, which isn't run here: night vision showed nothing)."));

using namespace CEScript;

namespace
{
	using SV = FScriptValue;
	using FI = FCEInputDisabled;

	/** InputEnableLayer.Enable<Name> / Is<Name>Enabled, and the control each is for. */
	struct FLayerControl { const TCHAR* Name; uint32 Flag; };
	const FLayerControl LayerControls[] = {
		{ TEXT("Movement"), FI::Movement }, { TEXT("Fighting"), FI::Fighting }, { TEXT("CamSwitch"), FI::CamSwitch },
		{ TEXT("Looking"), FI::Looking }, { TEXT("Sneaking"), FI::Sneaking }, { TEXT("Menu"), FI::Menu },
		{ TEXT("Activate"), FI::Activate }, { TEXT("Journal"), FI::Journal }, { TEXT("VATS"), FI::VATS },
		{ TEXT("Favorites"), FI::Favorites }, { TEXT("Running"), FI::Running }, { TEXT("Sprinting"), FI::Sprinting },
		{ TEXT("Jumping"), FI::Jumping }, { TEXT("FastTravel"), FI::FastTravel }, { TEXT("ZKey"), FI::ZKey },
	};
	/** DisablePlayerControls / EnablePlayerControls: their arguments in order. */
	const uint32 PlayerControlArgs[] = { FI::Movement, FI::Fighting, FI::CamSwitch, FI::Looking, FI::Sneaking, FI::Menu,
		FI::Activate, FI::Journal, FI::VATS, FI::Favorites, FI::Running };
	/** DisablePlayerControls' defaults (as the game declares them). */
	const bool DisableDefaults[] = { true, true, false, false, false, true, true, false, true, true, false };
}

void UCEScriptSubsystem::RegisterPlayerNatives()
{
	FScriptVM& V = *VM;
	const FName Layer(TEXT("InputEnableLayer")), Game(TEXT("Game")), Actor(TEXT("Actor"));
	auto Bool = [](const FNativeCall& C, int32 i, bool Default) { return C.Args.IsValidIndex(i) ? C.Args[i].AsBool() : Default; };

	// ---------------------------------------------------------------- input enable layers
	// A layer lives while a script holds it: the script's variable is its only strong reference (its object keeps
	// none), so dropping it ("myLayer = None") gives the controls back, as in the game.
	V.RegisterNative(Layer, TEXT("Create"), [this](FNativeCall& C)
	{
		TSharedRef<FScriptGameObject> Object = MakeShared<FScriptGameObject>();
		Object->HostId = NextHostId++;
		Object->NativeClass = TEXT("InputEnableLayer");
		const TSharedPtr<FScriptInstance> Instance = VM->InstanceAs(Object, TEXT("InputEnableLayer"));
		Object->Scripts.Reset();
		FInputLayer& L = InputLayers.AddDefaulted_GetRef();
		L.Object = Object;
		L.Instance = Instance;
		C.Result = SV::MakeObject(Instance);
	});
	auto FindLayer = [this](const FNativeCall& C) -> FInputLayer*
	{
		return InputLayers.FindByPredicate([&](const FInputLayer& L) { return L.Instance.HasSameObject(C.Self.Get()); });
	};
	V.RegisterNative(Layer, TEXT("Delete"), [this](FNativeCall& C)
	{
		InputLayers.RemoveAll([&](const FInputLayer& L) { return L.Instance.HasSameObject(C.Self.Get()); });
		UpdateInputLayers();
	});
	V.RegisterNative(Layer, TEXT("Reset"), [this, FindLayer](FNativeCall& C)
	{
		if (FInputLayer* L = FindLayer(C)) L->Disabled = 0;
		UpdateInputLayers();
	});
	V.RegisterNative(Layer, TEXT("DisablePlayerControls"), [this, FindLayer, Bool](FNativeCall& C)
	{
		FInputLayer* L = FindLayer(C);
		if (!L) return;
		for (int32 i = 0; i < UE_ARRAY_COUNT(PlayerControlArgs); ++i)
		{
			if (Bool(C, i, DisableDefaults[i])) L->Disabled |= PlayerControlArgs[i];
		}
		UpdateInputLayers();
	});
	V.RegisterNative(Layer, TEXT("EnablePlayerControls"), [this, FindLayer, Bool](FNativeCall& C)
	{
		FInputLayer* L = FindLayer(C);
		if (!L) return;
		for (int32 i = 0; i < UE_ARRAY_COUNT(PlayerControlArgs); ++i)
		{
			if (Bool(C, i, true)) L->Disabled &= ~PlayerControlArgs[i];
		}
		UpdateInputLayers();
	});
	for (const FLayerControl& Control : LayerControls)
	{
		const uint32 Flag = Control.Flag;
		V.RegisterNative(Layer, *FString::Printf(TEXT("Enable%s"), Control.Name), [this, FindLayer, Bool, Flag](FNativeCall& C)
		{
			FInputLayer* L = FindLayer(C);
			if (!L) return;
			if (Bool(C, 0, true)) L->Disabled &= ~Flag; else L->Disabled |= Flag;
			UpdateInputLayers();
		});
		V.RegisterNative(Layer, *FString::Printf(TEXT("Is%sEnabled"), Control.Name), [FindLayer, Flag](FNativeCall& C)
		{
			const FInputLayer* L = FindLayer(C);
			C.Result = SV::MakeBool(!L || !(L->Disabled & Flag));
		});
	}

	// ---------------------------------------------------------------- the game's menus
	auto ShowMenu = [this](const FString& Menu)
	{
		if (OpenMenu && OpenMenu(Menu))
		{
			OnMenuOpenClose(Menu, true);
			return;
		}
		// Nothing to show it with: it opens and closes (next frame, as the script carries on first).
		UE_LOG(LogCEWorld, Log, TEXT("Scripts: no %s here; it opens and closes"), *Menu);
		PendingMenuEvents.Add({ Menu, true });
		PendingMenuEvents.Add({ Menu, false });
	};
	// ShowRaceMenu(akMenuTarget, uiMode = 0, akMenuSpouseFemale, akMenuSpouseMale, akVendor): mode 0 is character
	// creation proper (the prologue's mirror), with the sex switch; the others edit the look as it is.
	V.RegisterNative(Game, TEXT("ShowRaceMenu"), [this, ShowMenu](FNativeCall& C)
	{
		RaceMenuMode = C.Args.Num() >= 2 ? C.Args[1].AsInt() : 0;
		ShowMenu(TEXT("LooksMenu"));
	});
	// PlayBink(Filename, Interruptible, MuteAudio, MuteMusic, Letterbox, IsNewGameBink).
	V.RegisterNative(Game, TEXT("PlayBink"), [this](FNativeCall& C)
	{
		const FString Name = C.Args.Num() ? C.Args[0].AsString() : FString();
		UE_LOG(LogCEWorld, Log, TEXT("Scripts: video %s"), *Name);
		// The game stops for a video: the script carries on once it's over (OnMovieFinished), scenes wait too.
		// (The host's own player hears it at once: a video it doesn't show is over before PlayMovie returns.)
		if (!PlayMovie || Name.IsEmpty() || IsMoviePlaying()) return;
		MovieStack = C.StackId;
		MovieStartedAt = FPlatformTime::Seconds();
		bInPlayBink = true;
		const bool bShown = PlayMovie(Name);
		bInPlayBink = false;
		if (!bShown || !IsMoviePlaying())
		{
			MovieStartedAt = -1.0;
			MovieStack = 0;
			return;
		}
		C.bPending = true;
	});
	V.RegisterNative(Game, TEXT("ShowSPECIALMenu"), [ShowMenu](FNativeCall&) { ShowMenu(TEXT("SPECIALMenu")); });
	// SetInChargen(disable saving, disable waiting, show controls-disabled message): the prologue's mirror.
	V.RegisterNative(Game, TEXT("SetInChargen"), [this](FNativeCall& C)
	{
		const bool bWas = bInCharGen;
		bInCharGen = (C.Args.Num() > 0 && C.Args[0].AsBool()) || (C.Args.Num() > 1 && C.Args[1].AsBool());
		if (bInCharGen && !bWas) { CharGenTouched.Reset(); CharGenSides[0].Reset(); CharGenSides[1].Reset(); }
	});
	V.RegisterNative(Game, TEXT("ShowPipboyPlugin"), [](FNativeCall&) {});
	V.RegisterNative(TEXT("ScriptObject"), TEXT("RegisterForMenuOpenCloseEvent"), [this](FNativeCall& C)
	{
		if (C.Args.Num() && C.Self) MenuListeners.FindOrAdd(C.Args[0].AsString().ToLower()).AddUnique(C.Self);
	});
	V.RegisterNative(TEXT("ScriptObject"), TEXT("UnregisterForMenuOpenCloseEvent"), [this](FNativeCall& C)
	{
		if (TArray<TWeakPtr<FScriptInstance>>* L = C.Args.Num() ? MenuListeners.Find(C.Args[0].AsString().ToLower()) : nullptr)
		{
			L->RemoveAll([&](const TWeakPtr<FScriptInstance>& W) { return W.Pin() == C.Self; });
		}
	});
	V.RegisterNative(TEXT("ScriptObject"), TEXT("UnregisterForAllMenuOpenCloseEvents"), [this](FNativeCall& C)
	{
		for (TPair<FString, TArray<TWeakPtr<FScriptInstance>>>& L : MenuListeners)
		{
			L.Value.RemoveAll([&](const TWeakPtr<FScriptInstance>& W) { return W.Pin() == C.Self; });
		}
	});
	// The race menu's camera events (OnLooksMenuEvent: 10 body, 11 face): our character creation moves its own camera.
	V.RegisterNative(TEXT("ScriptObject"), TEXT("RegisterForLooksMenuEvent"), [](FNativeCall&) {});
	V.RegisterNative(TEXT("ScriptObject"), TEXT("UnregisterForLooksMenuEvent"), [](FNativeCall&) {});

	// ---------------------------------------------------------------- the camera, idles, effects
	V.RegisterNative(Game, TEXT("ForceFirstPerson"), [this](FNativeCall&) { if (ForceFirstPerson) ForceFirstPerson(true); });
	V.RegisterNative(Game, TEXT("ForceThirdPerson"), [this](FNativeCall&) { if (ForceFirstPerson) ForceFirstPerson(false); });
	V.RegisterNative(Actor, TEXT("PlayIdle"), [this](FNativeCall& C)
	{
		const FFormKey Idle = C.Args.Num() && C.Args[0].Object ? FormOf(C.Args[0].Object) : FFormKey();
		C.Result = SV::MakeBool(!Idle.IsNull() && PlayCharacterIdle && PlayCharacterIdle(FormOf(C.Self), Idle));
	});
	// The chargen skeleton (the race menu's sliders) and face archetypes (expression sets): not modelled.
	V.RegisterNative(Actor, TEXT("SetHasCharGenSkeleton"), [](FNativeCall&) {});
	V.RegisterNative(Actor, TEXT("ChangeAnimFaceArchetype"), [](FNativeCall&) {});
	// Effect shaders (membranes over a reference: the cryo residents' frost): Play(akObject, afTime = -1) / Stop(akObject).
	// Art objects (VisualEffect): Play(akObject, afTime = -1, akFacingObject), Stop(akObject).
	const FName Visual(TEXT("VisualEffect"));
	V.RegisterNative(Visual, TEXT("Play"), [this](FNativeCall& C)
	{
		const float Seconds = C.Args.Num() >= 2 ? C.Args[1].AsFloat() : -1.f;
		SetArtObject(ArgForm(C, 0), FormOf(C.Self), Seconds > 0.f ? Seconds : -1.f);
	});
	V.RegisterNative(Visual, TEXT("Stop"), [this](FNativeCall& C) { SetArtObject(ArgForm(C, 0), FormOf(C.Self), 0.f); });
	const FName Shader(TEXT("EffectShader"));
	V.RegisterNative(Shader, TEXT("Play"), [this](FNativeCall& C)
	{
		const FFormKey Reference = ArgForm(C, 0), Effect = FormOf(C.Self);
		if (Reference.IsNull() || Effect.IsNull()) return;
		const float Seconds = C.Args.Num() >= 2 ? C.Args[1].AsFloat() : -1.f;
		const double Now = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0;
		EffectShaders.FindOrAdd(Reference).Add(Effect, Seconds > 0.f ? Now + Seconds : -1.0);
		UE_LOG(LogCEWorld, Log, TEXT("Scripts: effect shader %s on %s for %s"), *Effect.ToString(), *Reference.ToString(),
			Seconds > 0.f ? *FString::Printf(TEXT("%.1f s"), Seconds) : TEXT("good"));
		if (PlayEffectShader) PlayEffectShader(Reference, Effect, Seconds > 0.f ? Seconds : -1.f);
	});
	V.RegisterNative(Shader, TEXT("Stop"), [this](FNativeCall& C)
	{
		const FFormKey Reference = ArgForm(C, 0), Effect = FormOf(C.Self);
		if (TMap<FFormKey, double>* On = EffectShaders.Find(Reference)) On->Remove(Effect);
		if (PlayEffectShader && !Reference.IsNull()) PlayEffectShader(Reference, Effect, 0.f);
	});
	// Image space modifiers (night vision, flashes, fades to black): over the view (ApplyImageSpaceModifiers).
	const FName Ism(TEXT("ImageSpaceModifier"));
	// Scripts run for a remote player put them on that player's view alone; others, on everyone's.
	auto Friend = [this]() { const FFormKey P = ActingPlayer(); return P == PlayerReference() ? FFormKey() : P; };
	auto Source = [Friend](const FFormKey& Imad)
	{
		const FFormKey F = Friend();
		return FName(*(TEXT("script:") + Imad.ToString() + (F.IsNull() ? FString() : TEXT("@") + F.ToString())));
	};
	auto Arg = [](const FNativeCall& C, int32 i, float Default) { return C.Args.IsValidIndex(i) ? C.Args[i].AsFloat() : Default; };
	V.RegisterNative(Ism, TEXT("Apply"), [this, Source, Arg, Friend](FNativeCall& C) { const FFormKey Me = FormOf(C.Self); SetImageSpaceModifier(Source(Me), Me, Arg(C, 0, 1.f), 0.f, Friend()); });
	V.RegisterNative(Ism, TEXT("Remove"), [this, Source](FNativeCall& C) { SetImageSpaceModifier(Source(FormOf(C.Self)), FFormKey()); });
	V.RegisterNative(Ism, TEXT("PopTo"), [this, Source, Arg, Friend](FNativeCall& C)
	{
		SetImageSpaceModifier(Source(FormOf(C.Self)), FFormKey());
		const FFormKey To = ArgForm(C, 0);
		if (!To.IsNull()) SetImageSpaceModifier(Source(To), To, Arg(C, 1, 1.f), 0.f, Friend());
	});
	// Cross-fades: from the one cross-faded to before to this one.
	V.RegisterNative(Ism, TEXT("ApplyCrossFade"), [this, Source, Arg, Friend](FNativeCall& C)
	{
		const FFormKey Me = FormOf(C.Self);
		const float Seconds = Arg(C, 0, 1.f);
		FFormKey& Was = CrossFadeModifiers.FindOrAdd(Friend());
		if (!Was.IsNull() && Was != Me) SetImageSpaceModifier(Source(Was), FFormKey(), 1.f, Seconds);
		Was = Me;
		SetImageSpaceModifier(Source(Me), Me, 1.f, Seconds, Friend());
	});
	V.RegisterNative(Ism, TEXT("RemoveCrossFade"), [this, Source, Arg, Friend](FNativeCall& C)
	{
		FFormKey Was;
		if (CrossFadeModifiers.RemoveAndCopyValue(Friend(), Was) && !Was.IsNull()) SetImageSpaceModifier(Source(Was), FFormKey(), 1.f, Arg(C, 0, 1.f));
	});
}

const FImageSpaceModifier* UCEScriptSubsystem::ImageSpaceModifierRecord(const FFormKey& Form)
{
	if (const TSharedPtr<const FImageSpaceModifier>* Found = ImageSpaceModifierRecords.Find(Form)) return Found->Get();
	TSharedPtr<FImageSpaceModifier> Made;
	FRecordData R;
	FImageSpaceModifier M;
	bool bRead = ReadRecord(Form, R);
	// An ENB's patch of it (a plugin named for one) undoes its look for the ENB to draw instead; there's no ENB here,
	// so the version before the patch (ce.Render.EnbPatches 1 keeps the patch's).
	if (bRead && !CVarEnbPatches.GetValueOnGameThread() && R.Plugin.ToString().Contains(TEXT("ENB")))
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		const TArray<FRecordData> Versions = Data ? Data->GetDatabase().ReadAllVersions(Form) : TArray<FRecordData>();
		for (int32 i = Versions.Num() - 1; i >= 0; --i)
		{
			if (Versions[i].Plugin.ToString().Contains(TEXT("ENB"))) continue;
			UE_LOG(LogCEWorld, Log, TEXT("Image space modifier %s: %s's version, not %s's (an ENB patch)"), *Form.ToString(), *Versions[i].Plugin.ToString(), *R.Plugin.ToString());
			R = Versions[i];
			break;
		}
	}
	if (bRead && CEData::DecodeImageSpaceModifier(R, M))
	{
		Made = MakeShared<FImageSpaceModifier>(MoveTemp(M));
		UE_LOG(LogCEWorld, Log, TEXT("Image space modifier %s: %s %.2f s, saturation x%.2f, brightness x%.2f+%.2f, contrast x%.2f+%.2f, tint %s"), *Made->EditorId,
			Made->bAnimated ? TEXT("plays") : TEXT("holds"), Made->Duration, Made->Mult[0x11].Eval(0.f, 1.f), Made->Mult[0x12].Eval(0.f, 1.f), Made->Add[0x12].Eval(0.f, 0.f),
			Made->Mult[0x13].Eval(0.f, 1.f), Made->Add[0x13].Eval(0.f, 0.f), *FImageSpaceModifier::EvalColor(Made->Tint, 0.f, FLinearColor(1, 1, 1, 0)).ToString());
	}
	ImageSpaceModifierRecords.Add(Form, Made);
	return Made.Get();
}

void UCEScriptSubsystem::SetImageSpaceModifier(FName Source, const FFormKey& Imad, float Strength, float FadeSeconds, const FFormKey& ForPlayer)
{
	const double Now = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0;
	if (Imad.IsNull())
	{
		for (int32 i = ImageSpaceModifiers.Num() - 1; i >= 0; --i)
		{
			FActiveImageSpaceModifier& M = ImageSpaceModifiers[i];
			if (M.Source != Source) continue;
			if (FadeSeconds > 0.f) { if (M.FadeOutStart < 0.0) { M.FadeOutStart = Now; M.FadeOut = FadeSeconds; } }
			else ImageSpaceModifiers.RemoveAt(i);
		}
		return;
	}
	if (!ImageSpaceModifierRecord(Imad)) return;
	ImageSpaceModifiers.RemoveAll([&](const FActiveImageSpaceModifier& M) { return M.Source == Source; });
	FActiveImageSpaceModifier& M = ImageSpaceModifiers.AddDefaulted_GetRef();
	M.Source = Source;
	M.Form = Imad;
	M.Player = ForPlayer == PlayerReference() ? FFormKey() : ForPlayer;
	M.Start = Now;
	M.Strength = FMath::Clamp(Strength, 0.f, 1.f);
	M.FadeIn = FadeSeconds;
	UE_LOG(LogCEWorld, Log, TEXT("Image space modifier %s on (%s, strength %.2f, fade %.1f s)"), *Imad.ToString(), *Source.ToString(), M.Strength, FadeSeconds);
}

bool UCEScriptSubsystem::IsScriptImageSpaceSource(FName Source)
{
	return Source.ToString().StartsWith(TEXT("script:"));
}

TArray<UCEScriptSubsystem::FActiveImageSpaceModifier> UCEScriptSubsystem::GetScriptImageSpaceModifiers() const
{
	TArray<FActiveImageSpaceModifier> Out;
	for (const FActiveImageSpaceModifier& M : ImageSpaceModifiers) if (!M.bFromHost && (IsScriptImageSpaceSource(M.Source) || !M.Player.IsNull())) Out.Add(M);
	return Out;
}

void UCEScriptSubsystem::SetHostImageSpaceModifiers(TArray<FActiveImageSpaceModifier>&& Modifiers)
{
	ImageSpaceModifiers.RemoveAll([](const FActiveImageSpaceModifier& M) { return M.bFromHost; });
	for (FActiveImageSpaceModifier& M : Modifiers)
	{
		if (!ImageSpaceModifierRecord(M.Form)) continue;
		M.bFromHost = true;
		ImageSpaceModifiers.Add(MoveTemp(M));
	}
}

void UCEScriptSubsystem::ApplyImageSpaceModifiers(FImageSpace& Space)
{
	const double Now = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0;
	for (int32 i = ImageSpaceModifiers.Num() - 1; i >= 0; --i)
	{
		const FActiveImageSpaceModifier& M = ImageSpaceModifiers[i];
		const FImageSpaceModifier* Record = ImageSpaceModifierRecord(M.Form);
		const float Seconds = float(Now - M.Start);
		// Played through (a flash, a fade), or faded out: gone.
		if (!Record || (Record->bAnimated && Seconds > Record->Duration) || (M.FadeOutStart >= 0.0 && Now - M.FadeOutStart >= M.FadeOut))
		{
			ImageSpaceModifiers.RemoveAt(i);
			continue;
		}
	}
	for (const FActiveImageSpaceModifier& M : ImageSpaceModifiers)
	{
		if (!M.Player.IsNull() && M.Player != ViewingPlayer) continue; // (on another player's view)
		float Strength = M.Strength;
		if (M.FadeIn > 0.f) Strength *= FMath::Clamp(float(Now - M.Start) / M.FadeIn, 0.f, 1.f);
		if (M.FadeOutStart >= 0.0 && M.FadeOut > 0.f) Strength *= 1.f - FMath::Clamp(float(Now - M.FadeOutStart) / M.FadeOut, 0.f, 1.f);
		ImageSpaceModifierRecord(M.Form)->ApplyTo(Space, float(Now - M.Start), Strength);
	}
}

void UCEScriptSubsystem::UpdateInputLayers()
{
	InputLayers.RemoveAll([](const FInputLayer& L) { return !L.Instance.IsValid(); });
	FCEInputDisabled Now;
	for (const FInputLayer& L : InputLayers) Now.Flags |= L.Disabled;
	if (Now == InputDisabled) return;
	InputDisabled = Now;
	UE_LOG(LogCEWorld, Log, TEXT("Scripts: player controls disabled: 0x%x (%d layers)"), Now.Flags, InputLayers.Num());
	if (SetInputDisabled) SetInputDisabled(Now);
}

TArray<TPair<FFormKey, float>> UCEScriptSubsystem::GetArtObjects(const FFormKey& Reference) const
{
	TArray<TPair<FFormKey, float>> Out;
	const double Now = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0;
	if (const TMap<FFormKey, double>* On = ArtObjects.Find(Reference))
	{
		for (const TPair<FFormKey, double>& S : *On)
		{
			if (S.Value < 0.0) Out.Emplace(S.Key, -1.f);
			else if (S.Value > Now) Out.Emplace(S.Key, float(S.Value - Now));
		}
	}
	return Out;
}

void UCEScriptSubsystem::SetArtObject(const FFormKey& Reference, const FFormKey& Art, float Seconds)
{
	if (Reference.IsNull() || Art.IsNull()) return;
	const double Now = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0;
	if (Seconds == 0.f)
	{
		if (TMap<FFormKey, double>* On = ArtObjects.Find(Reference)) { On->Remove(Art); if (On->IsEmpty()) ArtObjects.Remove(Reference); }
	}
	else ArtObjects.FindOrAdd(Reference).Add(Art, Seconds > 0.f ? Now + Seconds : -1.0);
	UE_LOG(LogCEWorld, Log, TEXT("Scripts: art object %s %s %s%s"), *Art.ToString(), Seconds == 0.f ? TEXT("off") : TEXT("on"), *Reference.ToString(),
		Seconds > 0.f ? *FString::Printf(TEXT(" for %.1f s"), Seconds) : TEXT(""));
	if (PlayArtObject) PlayArtObject(Reference, Art, Seconds);
}

TArray<TPair<FFormKey, float>> UCEScriptSubsystem::GetEffectShaders(const FFormKey& Reference) const
{
	TArray<TPair<FFormKey, float>> Out;
	const double Now = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0;
	if (const TMap<FFormKey, double>* On = EffectShaders.Find(Reference))
	{
		for (const TPair<FFormKey, double>& S : *On)
		{
			if (S.Value < 0.0) Out.Emplace(S.Key, -1.f);
			else if (S.Value > Now) Out.Emplace(S.Key, float(S.Value - Now));
		}
	}
	return Out;
}

void UCEScriptSubsystem::NotifyFurniture(const FFormKey& Actor, const FFormKey& Furniture, bool bSat)
{
	NotifyPclEvent(EPclEvent::Furniture, Actor, Furniture, FFormKey(), bSat ? 1 : 0);
	if (!VM || Actor.IsNull()) return;
	UE_LOG(LogCEWorld, Log, TEXT("Scripts: %s %s %s"), *Actor.ToString(), bSat ? TEXT("sits in") : TEXT("gets up from"), *Furniture.ToString());
	SendRefEvent(Actor, bSat ? FName(TEXT("OnSit")) : FName(TEXT("OnGetUp")), { FormValue(Furniture, TEXT("ObjectReference")) });
	// F4SE's OnFurnitureEvent to those registered (the filter: the actor, the furniture or its base, or a list holding one).
	for (int32 i = FurnitureWatches.Num() - 1; i >= 0; --i)
	{
		const TSharedPtr<FScriptInstance> L = FurnitureWatches[i].Listener.Pin();
		if (!L) { FurnitureWatches.RemoveAt(i); continue; }
		bool bFor = FurnitureWatches[i].Filter.IsEmpty();
		const FFormKey Base = ReferenceBase(Furniture);
		for (const FFormKey& F : FurnitureWatches[i].Filter)
		{
			if (bFor) break;
			bFor = F == Actor || F == Furniture || F == Base;
			FRecordData List;
			if (!bFor && FormType(F) == CEData::MakeTag("FLST") && ReadRecord(F, List))
			{
				for (int32 k = 0; k < List.Count(CEData::MakeTag("LNAM")) && !bFor; ++k)
				{
					uint32 Id = 0;
					const FFormKey In = List.Read(CEData::MakeTag("LNAM"), 0, Id, k) && Id ? List.ResolveFormId(Id) : FFormKey();
					bFor = !In.IsNull() && (In == Actor || In == Furniture || In == Base);
				}
			}
		}
		if (bFor) VM->Call(L, TEXT("OnFurnitureEvent"), { FormValue(Actor, TEXT("Actor")), FormValue(Furniture, TEXT("ObjectReference")), SV::MakeBool(!bSat) });
	}
}

void UCEScriptSubsystem::OnMenuOpenClose(const FString& Menu, bool bOpening)
{
	NotifyPclEvent(EPclEvent::Menu, FFormKey(), FFormKey(), FFormKey(), bOpening ? 1 : 0, 0, Menu);
	if (!VM) return;
	UE_LOG(LogCEWorld, Log, TEXT("Scripts: menu %s %s"), *Menu, bOpening ? TEXT("opens") : TEXT("closes"));
	if (bOpening) OpenMenus.Add(Menu.ToLower()); else OpenMenus.Remove(Menu.ToLower());
	const TArray<TWeakPtr<FScriptInstance>>* Listeners = MenuListeners.Find(Menu.ToLower());
	if (!Listeners) return;
	for (const TWeakPtr<FScriptInstance>& Weak : TArray<TWeakPtr<FScriptInstance>>(*Listeners))
	{
		if (const TSharedPtr<FScriptInstance> Listener = Weak.Pin())
		{
			VM->Call(Listener, TEXT("OnMenuOpenCloseEvent"), { SV::MakeString(Menu), SV::MakeBool(bOpening) });
		}
	}
}

void UCEScriptSubsystem::TickPlayerNatives()
{
	if (PendingMenuEvents.Num())
	{
		TArray<TPair<FString, bool>> Events = MoveTemp(PendingMenuEvents);
		for (const TPair<FString, bool>& E : Events) OnMenuOpenClose(E.Key, E.Value);
	}
	// Layers dropped by their scripts since.
	if (InputLayers.ContainsByPredicate([](const FInputLayer& L) { return !L.Instance.IsValid(); })) UpdateInputLayers();
}

void UCEScriptSubsystem::OnMovieFinished()
{
	if (!IsMoviePlaying()) return;
	UE_LOG(LogCEWorld, Log, TEXT("Scripts: video over after %.1f s"), FPlatformTime::Seconds() - MovieStartedAt);
	MovieStartedAt = -1.0;
	const uint64 Stack = MovieStack;
	MovieStack = 0;
	if (VM && Stack && !bInPlayBink) VM->Resume(Stack, SV());
}
