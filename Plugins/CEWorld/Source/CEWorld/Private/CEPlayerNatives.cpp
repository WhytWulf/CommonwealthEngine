// SPDX-License-Identifier: MIT
// What scripts do to the players themselves: input enable layers, the game's menus (the race menu, SPECIAL) and their
// open / close events, the camera's perspective, idles, image space effects. The game module shows them (the
// subsystem's callbacks); with none set, scripts see the menus open and close at once, so none waits forever.
#include "CEScriptState.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldLog.h"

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
	V.RegisterNative(Game, TEXT("ShowRaceMenu"), [ShowMenu](FNativeCall&) { ShowMenu(TEXT("LooksMenu")); });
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
	// Image space modifiers (blinding light, blur): not drawn yet; known so scripts using them run on.
	const FName Ism(TEXT("ImageSpaceModifier"));
	for (const TCHAR* Name : { TEXT("Apply"), TEXT("ApplyCrossFade"), TEXT("PopTo"), TEXT("Remove") })
	{
		V.RegisterNative(Ism, Name, [](FNativeCall&) {});
	}
	V.RegisterNative(Ism, TEXT("RemoveCrossFade"), [](FNativeCall&) {});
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
	if (!VM || Actor.IsNull()) return;
	UE_LOG(LogCEWorld, Log, TEXT("Scripts: %s %s %s"), *Actor.ToString(), bSat ? TEXT("sits in") : TEXT("gets up from"), *Furniture.ToString());
	SendRefEvent(Actor, bSat ? FName(TEXT("OnSit")) : FName(TEXT("OnGetUp")), { FormValue(Furniture, TEXT("ObjectReference")) });
}

void UCEScriptSubsystem::OnMenuOpenClose(const FString& Menu, bool bOpening)
{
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
