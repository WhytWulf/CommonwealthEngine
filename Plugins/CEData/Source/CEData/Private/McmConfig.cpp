// SPDX-License-Identifier: MIT
#include "CEData/McmConfig.h"
#include "Dom/JsonObject.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

namespace
{
	FString Str(const TSharedPtr<FJsonObject>& O, const TCHAR* Field)
	{
		FString S;
		if (!O) return S;
		const TSharedPtr<FJsonValue> V = O->TryGetField(Field);
		if (!V) return S;
		if (V->Type == EJson::String) return V->AsString();
		if (V->Type == EJson::Number) return FString::SanitizeFloat(V->AsNumber(), 0);
		if (V->Type == EJson::Boolean) return V->AsBool() ? TEXT("true") : TEXT("false");
		return S;
	}

	float Num(const TSharedPtr<FJsonObject>& O, const TCHAR* Field, float Default)
	{
		const TSharedPtr<FJsonValue> V = O ? O->TryGetField(Field) : nullptr;
		if (!V) return Default;
		if (V->Type == EJson::Number) return float(V->AsNumber());
		if (V->Type == EJson::String) return FCString::Atof(*V->AsString());
		return Default;
	}

	/** groupCondition: a number, a list, or {"OR": [...]} / {"AND": [...]} / {"ONLY": [...]}. */
	void ReadCondition(const TSharedPtr<FJsonValue>& V, FMcmControl& C)
	{
		if (!V) return;
		auto AddAll = [&C](const TArray<TSharedPtr<FJsonValue>>& List)
		{
			for (const TSharedPtr<FJsonValue>& Item : List) if (Item && Item->Type == EJson::Number) C.GroupCondition.Add(int32(Item->AsNumber()));
		};
		if (V->Type == EJson::Number) C.GroupCondition.Add(int32(V->AsNumber()));
		else if (V->Type == EJson::Array) { AddAll(V->AsArray()); C.bGroupConditionAll = true; }
		else if (V->Type == EJson::Object)
		{
			for (const TPair<FString, TSharedPtr<FJsonValue>>& Pair : V->AsObject()->Values)
			{
				if (!Pair.Value || Pair.Value->Type != EJson::Array) continue;
				AddAll(Pair.Value->AsArray());
				C.bGroupConditionAll = !Pair.Key.Equals(TEXT("OR"), ESearchCase::IgnoreCase);
			}
		}
	}

	/** JSON as mods write it for MCM: line and block comments and trailing commas dropped (MCM reads those). */
	FString Lenient(const FString& In)
	{
		FString Out;
		Out.Reserve(In.Len());
		bool bString = false;
		for (int32 i = 0; i < In.Len(); ++i)
		{
			const TCHAR C = In[i];
			if (bString)
			{
				Out.AppendChar(C);
				if (C == '\\' && i + 1 < In.Len()) Out.AppendChar(In[++i]);
				else if (C == '"') bString = false;
				continue;
			}
			if (C == '"') { bString = true; Out.AppendChar(C); continue; }
			if (C == '/' && i + 1 < In.Len() && In[i + 1] == '/') { while (i < In.Len() && In[i] != '\n') ++i; Out.AppendChar('\n'); continue; }
			if (C == '/' && i + 1 < In.Len() && In[i + 1] == '*')
			{
				i += 2;
				while (i + 1 < In.Len() && !(In[i] == '*' && In[i + 1] == '/')) ++i;
				++i;
				continue;
			}
			if (C == ']' || C == '}')
			{
				// A comma before the close (whitespace between) goes.
				int32 j = Out.Len() - 1;
				while (j >= 0 && FChar::IsWhitespace(Out[j])) --j;
				if (j >= 0 && Out[j] == ',') Out.RemoveAt(j, 1);
			}
			Out.AppendChar(C);
		}
		return Out;
	}

	FMcmAction ReadAction(const TSharedPtr<FJsonObject>& A)
	{
		FMcmAction Out;
		Out.Type = Str(A, TEXT("type"));
		Out.Form = Str(A, TEXT("form"));
		Out.Script = Str(A, TEXT("scriptName"));
		if (Out.Script.IsEmpty()) Out.Script = Str(A, TEXT("script"));
		Out.Function = Str(A, TEXT("function"));
		Out.Command = Str(A, TEXT("command"));
		const TArray<TSharedPtr<FJsonValue>>* Params = nullptr;
		if (A->TryGetArrayField(TEXT("params"), Params))
		{
			for (const TSharedPtr<FJsonValue>& P : *Params)
			{
				if (!P) continue;
				if (P->Type == EJson::Number) Out.Params.Add(FString::SanitizeFloat(P->AsNumber(), 0));
				else if (P->Type == EJson::Boolean) Out.Params.Add(P->AsBool() ? TEXT("true") : TEXT("false"));
				else Out.Params.Add(P->AsString());
			}
		}
		return Out;
	}

	FMcmControl ReadControl(const TSharedPtr<FJsonObject>& O)
	{
		FMcmControl C;
		C.Type = Str(O, TEXT("type"));
		C.Id = Str(O, TEXT("id"));
		C.Text = Str(O, TEXT("text"));
		C.Help = Str(O, TEXT("help"));
		bool bHtml = false;
		C.bHtml = O->TryGetBoolField(TEXT("html"), bHtml) && bHtml;
		bool bRefresh = false;
		C.bRefreshMenu = O->TryGetBoolField(TEXT("refreshMenu"), bRefresh) && bRefresh;
		C.GroupControl = int32(Num(O, TEXT("groupControl"), 0.f));
		ReadCondition(O->TryGetField(TEXT("groupCondition")), C);
		const TSharedPtr<FJsonObject>* Values = nullptr;
		if (O->TryGetObjectField(TEXT("valueOptions"), Values) && Values && *Values)
		{
			const TSharedPtr<FJsonObject>& V = *Values;
			C.SourceType = Str(V, TEXT("sourceType"));
			C.SourceForm = Str(V, TEXT("sourceForm"));
			C.PropertyName = Str(V, TEXT("propertyName"));
			C.ScriptName = Str(V, TEXT("scriptName"));
			C.Min = Num(V, TEXT("min"), 0.f);
			C.Max = Num(V, TEXT("max"), 1.f);
			C.Step = Num(V, TEXT("step"), 1.f);
			const TArray<TSharedPtr<FJsonValue>>* Options = nullptr;
			if (V->TryGetArrayField(TEXT("options"), Options))
			{
				for (const TSharedPtr<FJsonValue>& Option : *Options) C.Options.Add(Option ? Option->AsString() : FString());
			}
		}
		const TSharedPtr<FJsonObject>* TextSource = nullptr;
		if (O->TryGetObjectField(TEXT("textFromStringProperty"), TextSource) && TextSource && *TextSource)
		{
			C.TextForm = Str(*TextSource, TEXT("form"));
			C.TextScript = Str(*TextSource, TEXT("scriptName"));
			C.TextProperty = Str(*TextSource, TEXT("propertyName"));
		}
		const TSharedPtr<FJsonObject>* Action = nullptr;
		if (O->TryGetObjectField(TEXT("action"), Action) && Action && *Action)
		{
			C.bHasAction = true;
			C.Action = ReadAction(*Action);
		}
		return C;
	}

	void ReadContent(const TSharedPtr<FJsonObject>& O, FMcmPage& Page, FMcmMod& Mod)
	{
		const TArray<TSharedPtr<FJsonValue>>* Content = nullptr;
		if (!O->TryGetArrayField(TEXT("content"), Content)) return;
		for (const TSharedPtr<FJsonValue>& Item : *Content)
		{
			const TSharedPtr<FJsonObject> Control = Item && Item->Type == EJson::Object ? Item->AsObject() : nullptr;
			if (!Control) continue;
			if (Mod.LanguageFile.IsEmpty()) Mod.LanguageFile = Str(Control, TEXT("$fallUILanguageFile"));
			Page.Controls.Add(ReadControl(Control));
		}
	}
}

bool CEData::ReadMcmConfig(const FString& Json, FMcmMod& Out, FString& OutError)
{
	TSharedPtr<FJsonObject> Root;
	const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Lenient(Json));
	if (!FJsonSerializer::Deserialize(Reader, Root) || !Root)
	{
		OutError = Reader->GetErrorMessage();
		return false;
	}
	Out.ModName = Str(Root, TEXT("modName"));
	Out.DisplayName = Str(Root, TEXT("displayName"));
	if (Out.ModName.IsEmpty())
	{
		OutError = TEXT("no modName");
		return false;
	}
	if (Out.DisplayName.IsEmpty()) Out.DisplayName = Out.ModName;
	const TArray<TSharedPtr<FJsonValue>>* Plugins = nullptr;
	if (Root->TryGetArrayField(TEXT("pluginRequirements"), Plugins))
	{
		for (const TSharedPtr<FJsonValue>& P : *Plugins) if (P) Out.PluginRequirements.Add(P->AsString());
	}
	FMcmPage Landing;
	ReadContent(Root, Landing, Out);
	if (Landing.Controls.Num() > 0) Out.Pages.Add(MoveTemp(Landing));
	const TArray<TSharedPtr<FJsonValue>>* Pages = nullptr;
	if (Root->TryGetArrayField(TEXT("pages"), Pages))
	{
		for (const TSharedPtr<FJsonValue>& Item : *Pages)
		{
			const TSharedPtr<FJsonObject> P = Item && Item->Type == EJson::Object ? Item->AsObject() : nullptr;
			if (!P) continue;
			FMcmPage& Page = Out.Pages.AddDefaulted_GetRef();
			Page.Name = Str(P, TEXT("pageDisplayName"));
			ReadContent(P, Page, Out);
		}
	}
	return true;
}

FString CEData::McmPlainText(const FString& Text)
{
	FString Out;
	Out.Reserve(Text.Len());
	for (int32 i = 0; i < Text.Len(); ++i)
	{
		if (Text[i] == '<')
		{
			const int32 End = Text.Find(TEXT(">"), ESearchCase::CaseSensitive, ESearchDir::FromStart, i);
			if (End == INDEX_NONE) { Out += Text.Mid(i); break; }
			const FString Tag = Text.Mid(i + 1, End - i - 1).TrimStartAndEnd().ToLower();
			if (Tag.StartsWith(TEXT("br")) || Tag == TEXT("/p") || Tag.StartsWith(TEXT("li"))) Out += TEXT("\n");
			i = End;
			continue;
		}
		Out.AppendChar(Text[i]);
	}
	Out.ReplaceInline(TEXT("&nbsp;"), TEXT(" "));
	Out.ReplaceInline(TEXT("&lt;"), TEXT("<"));
	Out.ReplaceInline(TEXT("&gt;"), TEXT(">"));
	Out.ReplaceInline(TEXT("&quot;"), TEXT("\""));
	Out.ReplaceInline(TEXT("&amp;"), TEXT("&"));
	Out.ReplaceInline(TEXT("\r"), TEXT(""));
	TArray<FString> Lines;
	Out.ParseIntoArray(Lines, TEXT("\n"), false);
	for (FString& Line : Lines)
	{
		while (Line.ReplaceInline(TEXT("  "), TEXT(" ")) > 0) {}
		Line.TrimStartAndEndInline();
	}
	while (Lines.Num() && Lines.Last().IsEmpty()) Lines.Pop();
	while (Lines.Num() && Lines[0].IsEmpty()) Lines.RemoveAt(0);
	return FString::Join(Lines, TEXT("\n"));
}

TArray<TPair<TCHAR, FString>> CEData::McmActionParams(const TArray<FString>& Params, const FString& Value)
{
	TArray<TPair<TCHAR, FString>> Out;
	for (FString P : Params)
	{
		TCHAR Type = 0;
		// A leading {i} / {f} / {b} / {s} types the rest.
		if (P.Len() >= 3 && P[0] == '{' && P[2] == '}' && FCString::Strchr(TEXT("ifbsIFBS"), P[1]))
		{
			Type = FChar::ToLower(P[1]);
			P.RightChopInline(3);
		}
		P.ReplaceInline(TEXT("{value}"), *Value, ESearchCase::IgnoreCase);
		Out.Add({ Type, P });
	}
	return Out;
}

bool CEData::ReadMcmKeybinds(const FString& Json, FString& OutModName, TArray<FMcmKeybind>& Out, FString& OutError)
{
	TSharedPtr<FJsonObject> Root;
	const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Lenient(Json));
	if (!FJsonSerializer::Deserialize(Reader, Root) || !Root) { OutError = Reader->GetErrorMessage(); return false; }
	OutModName = Str(Root, TEXT("modName"));
	const TArray<TSharedPtr<FJsonValue>>* List = nullptr;
	if (!Root->TryGetArrayField(TEXT("keybinds"), List)) { OutError = TEXT("no keybinds"); return false; }
	for (const TSharedPtr<FJsonValue>& V : *List)
	{
		const TSharedPtr<FJsonObject> O = V ? V->AsObject() : nullptr;
		if (!O) continue;
		FMcmKeybind K;
		K.Id = Str(O, TEXT("id"));
		K.Desc = Str(O, TEXT("desc"));
		const TSharedPtr<FJsonObject>* Action = nullptr;
		if (O->TryGetObjectField(TEXT("action"), Action) && Action && *Action) K.Action = ReadAction(*Action);
		if (!K.Id.IsEmpty()) Out.Add(MoveTemp(K));
	}
	return true;
}

bool CEData::ReadMcmKeyBindings(const FString& Json, TArray<FMcmKeyBinding>& Out)
{
	TSharedPtr<FJsonObject> Root;
	const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Lenient(Json));
	const TArray<TSharedPtr<FJsonValue>>* List = nullptr;
	if (!FJsonSerializer::Deserialize(Reader, Root) || !Root || !Root->TryGetArrayField(TEXT("keybinds"), List)) return false;
	for (const TSharedPtr<FJsonValue>& V : *List)
	{
		const TSharedPtr<FJsonObject> O = V ? V->AsObject() : nullptr;
		if (!O) continue;
		FMcmKeyBinding B;
		B.Id = Str(O, TEXT("id"));
		B.ModName = Str(O, TEXT("modName"));
		B.KeyCode = int32(Num(O, TEXT("keycode"), 0.f));
		B.Modifiers = int32(Num(O, TEXT("modifiers"), 0.f));
		if (!B.Id.IsEmpty() && B.KeyCode > 0) Out.Add(MoveTemp(B));
	}
	return true;
}

FString CEData::WriteMcmKeyBindings(TConstArrayView<FMcmKeyBinding> Bindings)
{
	FString Out = TEXT("{\"keybinds\":[");
	for (int32 i = 0; i < Bindings.Num(); ++i)
	{
		const FMcmKeyBinding& B = Bindings[i];
		Out += FString::Printf(TEXT("%s{\"id\":\"%s\",\"keycode\":%d,\"modName\":\"%s\",\"modifiers\":%d}"), i ? TEXT(",") : TEXT(""),
			*B.Id.ReplaceCharWithEscapedChar(), B.KeyCode, *B.ModName.ReplaceCharWithEscapedChar(), B.Modifiers);
	}
	return Out + TEXT("],\"version\":1}");
}
