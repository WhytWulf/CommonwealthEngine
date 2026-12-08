// SPDX-License-Identifier: MIT
#include "CEUI/SwfLibrary.h"

#include "Misc/FileHelper.h"

namespace CEUI
{
	namespace
	{
		/** Text files in the interface folder: UTF-16 with a BOM, or UTF-8/ANSI. */
		FString DecodeText(const TArray<uint8>& Bytes)
		{
			FString Out;
			FFileHelper::BufferToString(Out, Bytes.GetData(), Bytes.Num());
			return Out;
		}

		FString Normalize(FString Path)
		{
			Path.ReplaceInline(TEXT("\\"), TEXT("/"));
			return Path.ToLower();
		}
	}

	TSharedPtr<const FSwfMovie> FSwfLibrary::Load(const FString& InPath)
	{
		const FString Path = Normalize(InPath);
		if (const TSharedPtr<const FSwfMovie>* Found = Movies.Find(Path))
		{
			return *Found;
		}
		if (Missing.Contains(Path))
		{
			return nullptr;
		}
		TArray<uint8> Bytes;
		FString Error;
		TSharedPtr<FSwfMovie> Movie;
		if (Reader && Reader(Path, Bytes))
		{
			Movie = FSwfMovie::Parse(Bytes, Error);
		}
		else
		{
			Error = TEXT("not found");
		}
		if (!Movie)
		{
			UE_LOG(LogCEUI, Warning, TEXT("Interface movie %s: %s"), *Path, *Error);
			Missing.Add(Path);
			return nullptr;
		}
		Movie->Path = Path;
		UE_LOG(LogCEUI, Log, TEXT("Interface movie %s: %d characters, %d sprites, %d shapes, %d fonts, %d classes, stage %.0fx%.0f"),
			*Path, Movie->Characters.Num(), Movie->Sprites.Num(), Movie->Shapes.Num(), Movie->Fonts.Num(), Movie->Classes.Num(),
			Movie->StageSize.X, Movie->StageSize.Y);
		Movies.Add(Path, Movie);
		return Movie;
	}

	void FSwfLibrary::LoadInterfaceConfig(const FString& Language)
	{
		TArray<uint8> Bytes;
		if (Reader && Reader(TEXT("interface/fontconfig.txt"), Bytes))
		{
			TArray<FString> Lines;
			DecodeText(Bytes).ParseIntoArrayLines(Lines);
			for (const FString& Raw : Lines)
			{
				const FString Line = Raw.TrimStartAndEnd();
				TArray<FString> Quoted;
				Line.ParseIntoArray(Quoted, TEXT("\""), false);
				if (Line.StartsWith(TEXT("fontlib")) && Quoted.Num() >= 2)
				{
					if (TSharedPtr<const FSwfMovie> Lib = Load(Quoted[1]))
					{
						FontLibraries.Add(Lib);
					}
				}
				else if (Line.StartsWith(TEXT("map")) && Quoted.Num() >= 4)
				{
					// map "$MAIN_Font_Bold" = "Roboto Condensed" Bold
					FontMap.Add(Quoted[1].ToLower(), TPair<FString, bool>(Quoted[3], Quoted.Num() >= 5 && Quoted[4].Contains(TEXT("Bold"))));
				}
			}
		}
		Bytes.Reset();
		if (Reader && Reader(FString::Printf(TEXT("interface/translate_%s.txt"), *Language.ToLower()), Bytes))
		{
			TArray<FString> Lines;
			DecodeText(Bytes).ParseIntoArrayLines(Lines);
			for (const FString& Line : Lines)
			{
				int32 Tab;
				if (Line.StartsWith(TEXT("$")) && Line.FindChar('\t', Tab))
				{
					const FString Key = Line.Left(Tab), Value = Line.Mid(Tab + 1).TrimEnd();
					Translations.Add(Key, Value);
					Translations.FindOrAdd(Key.ToLower(), Value);
				}
			}
		}
		UE_LOG(LogCEUI, Log, TEXT("Interface: %d font libraries, %d font classes, %d translations (%s)"), FontLibraries.Num(), FontMap.Num(),
			Translations.Num(), *Language);
	}

	FSwfLibrary::FFontRef FSwfLibrary::FindFace(const FString& Face, bool bBold) const
	{
		const FString Key = Face.ToLower();
		for (const TSharedPtr<const FSwfMovie>& Lib : FontLibraries)
		{
			const uint16* Id = bBold ? Lib->FontNames.Find(Key + TEXT(" bold")) : nullptr;
			if (!Id) Id = Lib->FontNames.Find(Key);
			if (!Id && !bBold) Id = Lib->FontNames.Find(Key + TEXT(" bold"));
			if (const FSwfCharacter* C = Id ? Lib->Find(*Id) : nullptr; C && C->Type == ESwfCharacter::Font)
			{
				return FFontRef{ Lib.Get(), &Lib->Fonts[C->Index] };
			}
		}
		return FFontRef();
	}

	FSwfLibrary::FFontRef FSwfLibrary::FindFont(const FSwfMovie& From, uint16 FontId, const FString& FontClass, const FString& Face, bool bBold) const
	{
		if (!Face.IsEmpty())
		{
			// A face may itself be a font class ($MAIN_Font) or a real name.
			if (const TPair<FString, bool>* Mapped = FontMap.Find(Face.ToLower()))
			{
				if (FFontRef Ref = FindFace(Mapped->Key, Mapped->Value || bBold)) return Ref;
			}
			if (FFontRef Ref = FindFace(Face, bBold)) return Ref;
		}
		if (!FontClass.IsEmpty())
		{
			for (const TSharedPtr<const FSwfMovie>& Lib : FontLibraries)
			{
				if (const FSwfCharacter* C = Lib->Find(Lib->FindClass(FontClass)); C && C->Type == ESwfCharacter::Font)
				{
					const FSwfFont* Font = &Lib->Fonts[C->Index];
					// Bold HTML runs in a regular field use the bold face of the same family.
					if (bBold && !Font->bBold)
					{
						if (FFontRef Bold = FindFace(Font->Name, true)) return Bold;
					}
					return FFontRef{ Lib.Get(), Font };
				}
			}
			if (const TPair<FString, bool>* Mapped = FontMap.Find(FontClass.ToLower()))
			{
				if (FFontRef Ref = FindFace(Mapped->Key, Mapped->Value || bBold)) return Ref;
			}
		}
		if (FontId != 0)
		{
			if (const FSwfCharacter* C = From.Find(FontId); C && C->Type == ESwfCharacter::Font)
			{
				return FFontRef{ &From, &From.Fonts[C->Index] };
			}
		}
		// Anything readable rather than nothing.
		if (FFontRef Ref = FindFace(TEXT("Roboto Condensed"), bBold)) return Ref;
		return FFontRef();
	}

	FString FSwfLibrary::Translate(const FString& Text) const
	{
		// (Keys may come with spaces around them: " $INVENTORY".)
		const FString Key = Text.TrimStartAndEnd();
		if (!Key.StartsWith(TEXT("$")))
		{
			return Text;
		}
		const FString* Found = Translations.Find(Key);
		if (!Found) Found = Translations.Find(Key.ToLower());
		if (Found) return *Found;
		// "$$FACE 01" (the race menu's preset, built in script): a key and what follows it, kept as it is.
		if (Key.StartsWith(TEXT("$$")))
		{
			FString Token = Key.Mid(1), Rest;
			if (int32 Space; Token.FindChar(' ', Space)) { Rest = Token.Mid(Space); Token.LeftInline(Space); }
			const FString* Part = Translations.Find(Token);
			if (!Part) Part = Translations.Find(Token.ToLower());
			return (Part ? *Part : Token) + Rest;
		}
		return Text;
	}
}
