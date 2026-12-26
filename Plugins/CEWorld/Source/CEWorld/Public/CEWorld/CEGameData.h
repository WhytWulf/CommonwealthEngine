// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/DataVfs.h"
#include "CEData/FormDatabase.h"
#include "CEData/LoadOrder.h"
#include "CEData/RecordFilter.h"
#include "HAL/CriticalSection.h"

/** What scripts have added to leveled lists (LeveledItem/LeveledActor.AddForm), laid into the lists as they are read,
 *  so every spawn and loot roll draws from them. Set from the game thread, read from any. */
class CEWORLD_API FCELeveledInjections : public IRecordFilter
{
public:
	struct FEntry
	{
		FFormKey Form;
		int32 Level = 1;
		int32 Count = 1;
		friend FArchive& operator<<(FArchive& Ar, FEntry& E) { return Ar << E.Form << E.Level << E.Count; }
	};
	void Set(const TMap<FFormKey, TArray<FEntry>>& Lists);
	/** Unleveled World's UnlevelInjections: what scripts add comes in at level 1. */
	bool bUnlevel = false;
	/** The most entries a list may have: the game's 255 (more crash it), or none with Mentats' leveled list fix. */
	int32 MaxEntries = 255;
	virtual void Apply(const FFormDatabase& Database, FRecordData& Record) const override;

private:
	mutable FCriticalSection Lock;
	TSharedPtr<const TMap<FFormKey, TArray<FEntry>>> Lists;
};

/** Record fields scripts have set (Garden of Eden's SetExplosionDamage, SetLightRadius...): bytes laid over a field
 *  of a form's record as it is read, so the engine's own reads see them too. Only fixed-size values (numbers, flags)
 *  are laid in; a field the record doesn't have stays missing. Set from the game thread, read from any. */
class CEWORLD_API FCEFieldEdits : public IRecordFilter
{
public:
	/** Lays Bytes at Offset of the form's Field (its first one) from now on. */
	void Set(const FFormKey& Form, uint32 Field, int32 Offset, TConstArrayView<uint8> Bytes);
	/** Gives the form's Field (form IDs packed in one field: an outfit's INAM) these forms from now on. */
	void SetForms(const FFormKey& Form, uint32 Field, const TArray<FFormKey>& Forms);
	void Reset();
	virtual void Apply(const FFormDatabase& Database, FRecordData& Record) const override;

private:
	struct FEdit { uint32 Field = 0; int32 Offset = 0; TArray<uint8> Bytes; bool bForms = false; TArray<FFormKey> Forms; };
	mutable FCriticalSection Lock;
	TSharedPtr<const TMap<FFormKey, TArray<FEdit>>> Edits;
};

/**
 * Everything read from the player's install that the world needs: load
 * order, form database and the mounted data folder (archives + loose files).
 * Immutable once loaded; safe to read from any thread.
 */
class CEWORLD_API FCEGameData
{
public:
	struct CEWORLD_API FSource
	{
		/** Mod Organizer 2 instance folder and profile (empty = the instance's selected one). */
		FString Mo2Instance;
		FString Mo2Profile;
		/** Or a game installed without MO2 (plain, or with Vortex): the folder with Data in it. */
		FString GameDir;
		/** Where the choice came from, for the log. */
		FString From;

		/**
		 * The first of: the command line (-CEMo2="..." [-CEMo2Profile="..."], or -CEGame="..."); GameData.ini next to
		 * the game (packaged: beside the executable; [Mo2] Instance/Profile or [Game] Path); for development
		 * TestData/testdata.ini; the Fallout 4 the system has installed.
		 */
		static FSource FromCommandLineOrTestData();
		/** The source chosen for this run (Choose), else FromCommandLineOrTestData. Any thread. */
		static FSource Current();
		/** Use this source for the rest of the run (the setup screen's choice); before the game data starts loading. */
		static void Choose(const FSource& Source);
		static bool IsChosen();
		/** The same setup's game alone: its game folder, the base game, official add-ons and Creation Club content,
		 * no mods and no plugins.txt. Empty if this has no game folder to go on. */
		FSource BaseGame() const;
		/** Whether the command line named the setup (-CEMo2= / -CEGame=). */
		static bool FromCommandLine();
		bool IsSet() const { return !Mo2Instance.IsEmpty() || !GameDir.IsEmpty(); }
		/** No mods: the base game, its add-ons and Creation Club plugins only (from GameDir). */
		bool bBaseGameOnly = false;
		/** The setup it names, read (mods, profile, game folder). */
		bool Open(struct FMo2Instance& Out, FString& OutError) const;
	};

	/** Any thread. OnStatus (optional) hears each stage as it starts, from the loading thread. */
	/**
	 * Where this setup keeps what the player makes (saves, mod settings, scripts' own files): Saved/Setups/<MO2
	 * instance>-<profile>, or Saved/Setups/Fallout4 for a game without MO2, so one copy of the engine can play several
	 * modlists without their saves and settings mixing. The first setup to run takes a copy of what an older build kept
	 * straight in Saved (nothing is moved or deleted). Any thread; worked out once.
	 */
	static FString SavedDir();
	/** The same for a given source (SavedDir is the current source's). */
	static FString SavedDirFor(const FSource& Source);

	static TSharedPtr<FCEGameData> Load(const FSource& Source, FString& OutError, TFunction<void(const FString&)> OnStatus = nullptr);

	const FLoadOrder& GetLoadOrder() const { return LoadOrder; }
	const FFormDatabase& GetDatabase() const { return Database; }
	const FDataVfs& GetVfs() const { return Vfs; }
	/** Whether an F4SE plugin is installed (Data/F4SE/Plugins/<Dll>). What a DLL mod does that the engine has built in
	 *  is done only when its DLL is there, as in the game. */
	bool HasF4sePlugin(const FString& Dll) const;
	/** A DLL mod's ini (Data/F4SE/Plugins/<File>) as "section.key" (lower case) -> value; empty if it has none. */
	TMap<FString, FString> ReadF4sePluginIni(const FString& File) const;
	/** How many entries a leveled list may grow to by patching: 255, the game's limit, unless Mentats (MentatsF4SE.dll,
	 *  its bLeveledListCrashFix on) lets lists past it. */
	int32 MaxLeveledEntries() const;
	/** Bullet Counted Reload (BulletCountedReload.dll): whether a weapon loads a round at a time, each of its reload's
	 *  reloadComplete marks one round in. Its list is every BCR/<Plugin>.ini's [Weapons] form IDs (in that plugin). */
	bool IsBulletCountedReload(const FFormKey& Weapon) const;
	/** The game's own settings (Fallout4_Default.ini, then the profile's Fallout4.ini, Fallout4Prefs.ini and
	 *  Fallout4Custom.ini over it): "section.key" in lower case ("display.fdefaultworldfov"). */
	float GetGameIniFloat(const FString& Key, float Default) const { const FString* V = FindGameIni(Key); return V && !V->IsEmpty() ? FCString::Atof(**V) : Default; }
	/** The same setting's text, null if no ini has it (a script's Utility.SetINI* value over the files'). */
	const FString* FindGameIni(const FString& Key) const { const FString* Set = GameIniSet.Find(Key); return Set ? Set : GameIni.Find(Key); }
	/** A script's Utility.SetINIFloat/Int/Bool/String: the setting changed for this session (the game writes no file;
	 *  mods set theirs again as each game loads). Key as GetGameIniFloat's. Game thread only. */
	void SetGameIni(const FString& Key, const FString& Value) const { GameIniSet.Add(Key, Value); }
	/** Every game ini setting ("section.key", lower case) with its value, scripts' settings over the files'. */
	void ForEachGameIni(TFunctionRef<void(const FString& Key, const FString& Value)> Visit) const
	{
		for (const TPair<FString, FString>& P : GameIniSet) Visit(P.Key, P.Value);
		for (const TPair<FString, FString>& P : GameIni) if (!GameIniSet.Contains(P.Key)) Visit(P.Key, P.Value);
	}
	/** An ini file's text as "section.key" (lower case) -> value, later keys over earlier ones. */
	static void ParseIni(const FString& Text, TMap<FString, FString>& Out);
	/** Scripts' leveled list additions (kept by the script subsystem, which sets them here). */
	FCELeveledInjections& GetLeveledInjections() const { return *LeveledInjections; }
	FCEFieldEdits& GetFieldEdits() const { return *FieldEdits; }
	/** The game's own Data folder (under the mods), for files read by path that a mod's version can't stand in for. */
	const FString& GetGameDataDir() const { return GameDataDir; }
	/** The idle trees (every IDLE read and ordered), built on first use. */
	const class FCEIdleTree& GetIdleTree() const;

	/**
	 * A record's text field (FULL, DESC...): inline in a plain plugin, or looked up in a localized plugin's string
	 * tables (read on first use; -CELanguage=, default en). Empty if there's none.
	 */
	FString GetText(const struct FRecordData& Record, uint32 Tag) const;
	/** The same for one field (by index in Record.Fields: records with many texts, like terminals). */
	FString GetFieldText(const struct FRecordData& Record, int32 Field) const;
	/** A race's face sculpt regions for a sex (its regions file, read on first use); null if it has none. */
	TSharedPtr<const TArray<struct FFaceRegion>> GetFaceRegions(const FString& RaceEditorId, bool bFemale) const;
	/**
	 * Every LooksMenu skin overlay (tattoos and the like) whose plugin is loaded, names translated (read on first use,
	 * F4SE/Plugins/F4EE/Overlays/<plugin>/overlays.json), in load order.
	 */
	const TArray<struct FLooksOverlay>& GetLooksOverlays() const;
	/** An overlay by FLooksOverlay::Key (null if there's none). */
	const struct FLooksOverlay* FindLooksOverlay(const FString& Key) const;
	/**
	 * Every LooksMenu body slider whose plugin is loaded (F4SE/Plugins/F4EE/Sliders/<plugin>/sliders.json), names
	 * translated, in load order; a morph offered twice keeps its first slider.
	 */
	const TArray<struct FLooksSlider>& GetBodySliders() const;
	/**
	 * Every LooksMenu skin override whose plugin is loaded (F4SE/Plugins/F4EE/Skin/<plugin>/skin.json), names
	 * translated, in load order.
	 */
	const TArray<struct FLooksSkin>& GetLooksSkins() const;
	/** A skin override by FLooksSkin::Key, or by its id alone (as presets name them); null if there's none. */
	const struct FLooksSkin* FindLooksSkin(const FString& KeyOrId) const;
	/** Every LooksMenu preset (F4SE/Plugins/F4EE/Presets/*.json), by name, then the player's own (UserLooksPresetsDir;
	 *  one named as a mod's stands in for it). */
	const TArray<struct FLooksPreset>& GetLooksPresets() const;
	/** Where presets saved in character creation go: this setup's Saved/Setups/<setup>/F4SE/Plugins/F4EE/Presets/
	 *  (the game data folder is never written). */
	static FString UserLooksPresetsDir();
	/**
	 * Writes a preset there as <Name>.json (the name made a valid file name) and lists it: in place of one of the same
	 * name, else last (other presets keep their index). Its index in GetLooksPresets, or INDEX_NONE and OutError.
	 */
	int32 SaveLooksPreset(const struct FLooksPreset& Preset, FString& OutError) const;
	/** BodyGen's templates and rules from loaded plugins' folders (F4SE/Plugins/F4EE/BodyGen/<plugin>/), in load order. */
	const struct FBodyGen& GetBodyGen() const;
	/** The interface translation files ("$key" to text), all merged as the game's interface sees them. */
	const TMap<FString, FString>& GetTranslations() const;
	/** "$key" text translated (as is if it isn't a key; without the '$' if no file has it). */
	FString Translate(const FString& Text) const;
	/** A string id in a localized plugin's string tables (empty if it has none). */
	FString GetLocalizedString(FName Plugin, uint32 Id) const;
	/** A form's display name (FULL), falling back to its editor id. */
	FString GetDisplayName(const FFormKey& Form) const;

private:
	mutable FCriticalSection StringsLock;
	/** Per plugin: its tables' strings (all three files merged; their ids don't overlap). */
	mutable TMap<FName, TSharedPtr<TMap<uint32, FString>>> Strings;
	mutable FCriticalSection FaceRegionsLock;
	mutable TMap<FString, TSharedPtr<const TArray<struct FFaceRegion>>> FaceRegionFiles;
	mutable FCriticalSection OverlaysLock;
	mutable TSharedPtr<TArray<struct FLooksOverlay>> Overlays;
	mutable TSharedPtr<TArray<struct FLooksSlider>> BodySliders;
	mutable TSharedPtr<struct FBodyGen> BodyGen;
	mutable TSharedPtr<TArray<struct FLooksPreset>> LooksPresets;
	mutable TSharedPtr<TArray<struct FLooksSkin>> LooksSkins;
	mutable TSharedPtr<TMap<FString, FString>> Translations;
	/** The loaded plugin a LooksMenu folder is named for (its name as loaded), or None. */
	FName LoadedPlugin(const FString& Folder) const;
	mutable FCriticalSection PluginIniLock;
	mutable TMap<FString, TMap<FString, FString>> PluginInis;
	mutable TOptional<TSet<FFormKey>> BulletCountedWeapons;
	TMap<FString, FString> GameIni;
	mutable TMap<FString, FString> GameIniSet;
	mutable FCriticalSection IdleTreeLock;
	mutable TSharedPtr<class FCEIdleTree> IdleTree;
	TSharedRef<FCELeveledInjections> LeveledInjections = MakeShared<FCELeveledInjections>();
	TSharedRef<FCEFieldEdits> FieldEdits = MakeShared<FCEFieldEdits>();
	FLoadOrder LoadOrder;
	FFormDatabase Database;
	FDataVfs Vfs;
	FString GameDataDir;
};
