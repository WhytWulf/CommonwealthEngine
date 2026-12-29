// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEScript/ScriptVM.h"
#include "InputCoreTypes.h"

class ACEPlayerController;
class UCEScriptSubsystem;
namespace CEUI::As3 { class FMoviePlayer; class FVm; struct FValue; }

/**
 * Mods' own Flash menus (F4SE UI.RegisterCustomMenu) shown for the local player: each its movie run by the ActionScript
 * player (CEUI::As3::FMoviePlayer) and drawn over the game, with the `f4se` code object F4SE gives menus
 * (SendExternalEvent, CallGlobalFunctionNoWait, GetDirectoryListing...). Menus that use the cursor take the mouse and
 * keys while open; a menu that doesn't hear Escape closes on it.
 */
class FCECustomMenus
{
public:
	explicit FCECustomMenus(ACEPlayerController* InOwner);
	~FCECustomMenus();

	/** Shows a registered menu (its path as registered: "AnimatedTentaclesMenu", "WheelMenu/WheelMenu"). */
	bool Open(const FString& Name, const FString& Path, int32 MenuFlags, int32 Depth);
	bool Close(const FString& Name);
	void CloseAll();
	bool IsOpen(const FString& Name) const;
	/** A menu open now takes the keys and mouse. */
	bool TakesInput() const;
	/** Debug: a key down and up on a menu. */
	void DebugKey(const FString& Name, int32 KeyCode);
	void DebugText(const FString& Name, const FString& Text);
	/** Debug: logs a value of a custom menu's movie by its dotted path ("root1.x.y"). */
	void DebugGet(const FString& Name, const FString& Path);
	/** Debug: a click on a menu at a point of its stage (Mode 1: a right click; 2: only say what's there). */
	void DebugClick(const FString& Name, float X, float Y, int32 Mode);

	// Papyrus UI.Get / Set / Invoke.
	TOptional<CEScript::FScriptValue> Get(const FString& Menu, const FString& Path);
	bool Set(const FString& Menu, const FString& Path, const CEScript::FScriptValue& Value);
	TOptional<CEScript::FScriptValue> Invoke(const FString& Menu, const FString& Path, const TArray<CEScript::FScriptValue>& Args);
	/** UI.Load: a movie loaded into the display object at Source; Done(success, its path) when it has. */
	bool Load(const FString& Menu, const FString& Source, const FString& Asset, TFunction<void(bool, const FString&)> Done);

	/** The game's own menus run this way (the barter menu): an open menu's movie, keys it takes before the movie
	 *  (true: handled), and what to do when it closes (however it's closed). */
	CEUI::As3::FMoviePlayer* GetPlayer(const FString& Name) const;
	void SetKeyHook(const FString& Name, TFunction<bool(const FKey&)> Hook);
	/** Every key down (repeats too), key up, typed character and mouse button on a menu, before the movie and the
	 *  key hook (true: handled, the movie doesn't get it): menus whose host reads the keys itself (the Screen Archer
	 *  Menu, CESamMenu.cpp). */
	struct FRawInput
	{
		FKey Key;
		uint32 KeyCode = 0;  // Windows virtual-key code (0 for mouse buttons and characters)
		uint32 CharCode = 0; // the character typed (bChar)
		bool bDown = false, bRepeat = false, bChar = false, bShift = false, bCtrl = false, bAlt = false;
	};
	void SetRawInputHook(const FString& Name, TFunction<bool(const FRawInput&)> Hook);
	/** A key's Windows virtual-key code (key events made by code, `presskey`, carry none): 0 if it has none. */
	static uint32 KeyCodeOf(const FKey& Key);
	/** A key the controller heard while a menu takes input (a background window's keys, sent to the controller
	 *  straight): to the top menu that takes input, as its widget would have. True if a menu had it. */
	bool InputKey(const FKey& Key, bool bDown, bool bRepeat = false);
	/** A key pressed in the newest open menu with a key hook (as the keyboard would; debug scripts). */
	bool PressKey(const FKey& Key);
	void SetOnClose(const FString& Name, TFunction<void()> OnClose);
	/** The scripts' side of the HUD (FCEHudFramework's player, HUDMenu its path root): Papyrus UI.Get / Set / Invoke /
	 *  Load on "HUDMenu" go there while no custom menu has that name. */
	void SetHudScripts(const TWeakPtr<CEUI::As3::FMoviePlayer>& Player) { HudScripts = Player; }

	struct FMenu;

	/** Values between Papyrus and a menu's movie, as F4SE passes them (forms as their game form ids). */
	static CEUI::As3::FValue ScriptToFlash(CEUI::As3::FVm& Vm, const CEScript::FScriptValue& Value, const UCEScriptSubsystem* Scripts);
	static CEScript::FScriptValue FlashToScript(CEUI::As3::FVm& Vm, const CEUI::As3::FValue& Value, UCEScriptSubsystem* Scripts);
private:
	FMenu* Find(const FString& Name) const;
	/** The movie UI.* on a menu reach: an open custom menu's, else the HUD's for "HUDMenu"; null if none. */
	CEUI::As3::FMoviePlayer* ScriptPlayer(const FString& Name) const;
	TWeakPtr<CEUI::As3::FMoviePlayer> HudScripts;
	void UpdateInput();
	void MakeCodeObject(FMenu& Menu);

	TWeakObjectPtr<ACEPlayerController> Owner;
	TArray<TSharedPtr<FMenu>> Menus;
	bool bHadInput = false;
};
