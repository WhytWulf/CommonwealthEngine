// SPDX-License-Identifier: MIT
#pragma once

#include "CEUI/SwfMovie.h"

namespace CEUI
{
	/**
	 * The interface movies of one data folder: loads them through a reader (the game data's virtual file system),
	 * keeps them, and resolves what they share — font libraries (Interface/FontConfig.txt: `fontlib` files and the
	 * `map` of font classes such as $MAIN_Font to faces) and translations ($KEY strings, Interface/Translate_xx.txt).
	 */
	class CEUI_API FSwfLibrary
	{
	public:
		using FReader = TFunction<bool(const FString& Path, TArray<uint8>& OutBytes)>;

		explicit FSwfLibrary(FReader InReader) : Reader(MoveTemp(InReader)) {}

		/** A movie by data path (e.g. "Interface/HUDMenu.swf"), loaded once; null when missing or unreadable. */
		TSharedPtr<const FSwfMovie> Load(const FString& Path);
		/** Reads the font config and the translations for a language (en, fr, ...). */
		void LoadInterfaceConfig(const FString& Language = TEXT("en"));

		struct FFontRef
		{
			const FSwfMovie* Movie = nullptr;
			const FSwfFont* Font = nullptr;
			explicit operator bool() const { return Font != nullptr; }
		};
		/** The font for a text field: its HTML face, its font class ($MAIN_Font...) or its font character. */
		FFontRef FindFont(const FSwfMovie& From, uint16 FontId, const FString& FontClass, const FString& Face, bool bBold) const;

		/** "$KEY" to the translated text (unchanged when not a known key). */
		FString Translate(const FString& Text) const;
		bool HasTranslations() const { return Translations.Num() > 0; }
		/** More "$KEY" strings (mods' Interface/Translations files, which the game reads after its own); they win. */
		void AddTranslations(const TMap<FString, FString>& More)
		{
			for (const TPair<FString, FString>& T : More) { Translations.Add(T.Key, T.Value); Translations.Add(T.Key.ToLower(), T.Value); }
		}

	private:
		FFontRef FindFace(const FString& Face, bool bBold) const;

		FReader Reader;
		TMap<FString, TSharedPtr<const FSwfMovie>> Movies;
		TSet<FString> Missing;
		TArray<TSharedPtr<const FSwfMovie>> FontLibraries;
		/** Font class (lower case, e.g. "$main_font") to face and whether it's the bold one. */
		TMap<FString, TPair<FString, bool>> FontMap;
		TMap<FString, FString> Translations;
	};
}
