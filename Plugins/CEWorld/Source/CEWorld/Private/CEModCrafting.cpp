// SPDX-License-Identifier: MIT
#include "CEWorld/CEModCrafting.h"
#include "CEData/FormDatabase.h"
#include "CEData/RecordData.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEInventory.h"
#include "CEWorld/CEItemEdit.h"
#include "CEWorld/CEWeaponModel.h"
#include "CEWorld/CEWorldLog.h"
#include "Misc/ScopeLock.h"

using CEData::MakeTag;

namespace
{
	/** A record's list of form ids (KWDA, APPR: uint32 each). */
	TArray<FFormKey> ModFormIds(const FRecordData& R, uint32 Tag)
	{
		TArray<FFormKey> Out;
		const TConstArrayView<uint8> B = R.Get(Tag);
		for (int32 i = 0; i + 4 <= B.Num(); i += 4)
		{
			uint32 Id = 0;
			FMemory::Memcpy(&Id, B.GetData() + i, 4);
			if (Id) Out.Add(R.ResolveFormId(Id));
		}
		return Out;
	}

	/** (The one catalog, for the game data it was made from.) */
	FCriticalSection CatalogLock;
	const FCEGameData* CatalogData = nullptr;
	TSharedPtr<const CEModCrafting::FCatalog> CatalogBuilt;
	/** The scripts' record edits it was built with (CEWorld::GetRecordEditRevision). */
	int32 CatalogEdits = -1;

	TSharedRef<const CEModCrafting::FCatalog> BuildModCatalog(const FCEGameData& Data)
	{
		const double Start = FPlatformTime::Seconds();
		TSharedRef<CEModCrafting::FCatalog> C = MakeShared<CEModCrafting::FCatalog>();
		const FFormDatabase& Db = Data.GetDatabase();
		// Scripts' edits: what a recipe makes and where are laid over its record; its components, count and priority
		// are taken from here (CEModCrafting::ApplyRecipeEdit).
		const TSharedRef<const FCERecordEdits> Edits = CEWorld::GetRecordEdits(Data);
		FString Error;
		for (const FFormKey& Form : Db.GetFormsOfType(MakeTag("OMOD")))
		{
			FRecordData R;
			CEModCrafting::FMod M;
			if (!Db.Read(Form, R, Error) || !CEData::DecodeObjectMod(R, M.Info)) continue;
			if (M.Info.FormType != MakeTag("WEAP") && M.Info.FormType != MakeTag("ARMO")) continue;
			M.Mod = Form;
			M.Name = Data.GetDisplayName(Form);
			if (M.Name.IsEmpty()) M.Name = M.Info.EditorId;
			M.Description = Data.GetText(R, MakeTag("DESC"));
			if (!M.Info.AttachPoint.IsNull()) C->ByPoint.FindOrAdd(M.Info.AttachPoint).Add(Form);
			if (!M.Info.LooseMod.IsNull()) C->ModOfLoose.Add(M.Info.LooseMod, Form);
			C->Mods.Add(Form, MoveTemp(M));
		}
		for (const FFormKey& Form : Db.GetFormsOfType(MakeTag("COBJ")))
		{
			FRecordData R;
			if (!Db.Read(Form, R, Error)) continue;
			const FCERecordEdits::FRecipe* Edit = Edits->Recipes.Find(Form);
			const FFormKey Created = Edit && Edit->Created.IsSet() ? Edit->Created.GetValue() : R.GetFormKey(MakeTag("CNAM"));
			if (Created.IsNull()) continue;
			const bool bMod = C->Mods.Contains(Created);
			const FFormKey Workbench = Edit && Edit->Workbench.IsSet() ? Edit->Workbench.GetValue() : R.GetFormKey(MakeTag("BNAM"));
			if (!bMod && Workbench.IsNull()) continue;
			CEModCrafting::FRecipe Recipe;
			Recipe.Recipe = Form;
			Recipe.Mod = Created;
			const TConstArrayView<uint8> B = R.Get(MakeTag("FVPA"));
			for (int32 i = 0; i + 8 <= B.Num(); i += 8)
			{
				uint32 Id = 0, Count = 0;
				FMemory::Memcpy(&Id, B.GetData() + i, 4);
				FMemory::Memcpy(&Count, B.GetData() + i + 4, 4);
				if (Id && Count) Recipe.Components.Emplace(R.ResolveFormId(Id), int32(Count));
			}
			CEData::DecodeConditions(R, Recipe.Conditions);
			uint16 Priority = 0, Count = 1;
			R.Read(MakeTag("INTV"), 2, Priority);
			if (R.Get(MakeTag("INTV")).Num() >= 2) R.Read(MakeTag("INTV"), 0, Count);
			Recipe.Priority = Priority;
			Recipe.Count = FMath::Max<int32>(Count, 1);
			Recipe.Workbench = Workbench;
			const TConstArrayView<uint8> Cats = R.Get(MakeTag("FNAM"));
			for (int32 i = 0; i + 4 <= Cats.Num(); i += 4)
			{
				uint32 Id = 0;
				FMemory::Memcpy(&Id, Cats.GetData() + i, 4);
				if (Id) Recipe.Categories.Add(R.ResolveFormId(Id));
			}
			if (Edit) CEModCrafting::ApplyRecipeEdit(*Edit, Recipe);
			if (bMod) C->Recipes.FindOrAdd(Created).Add(MoveTemp(Recipe));
			else C->ByWorkbench.FindOrAdd(Workbench).Add(MoveTemp(Recipe));
		}
		// (The arrays are done growing: pointers to their recipes hold.)
		for (TPair<FFormKey, TArray<CEModCrafting::FRecipe>>& L : C->Recipes) for (const CEModCrafting::FRecipe& R : L.Value) C->RecipeForms.Add(R.Recipe, &R);
		for (TPair<FFormKey, TArray<CEModCrafting::FRecipe>>& L : C->ByWorkbench) for (const CEModCrafting::FRecipe& R : L.Value) C->RecipeForms.Add(R.Recipe, &R);
		UE_LOG(LogCEWorld, Log, TEXT("Mod crafting: %d mods, %d with recipes, %d attach points, %d crafting bench keywords (%.0f ms)"), C->Mods.Num(), C->Recipes.Num(), C->ByPoint.Num(), C->ByWorkbench.Num(),
			(FPlatformTime::Seconds() - Start) * 1000.0);
		return C;
	}

	FString SlotName(const FCEGameData& Data, const FFormKey& Point)
	{
		FRecordData R;
		FString Error;
		if (!Data.GetDatabase().Read(Point, R, Error)) return Point.ToString();
		FString Name = Data.GetText(R, MakeTag("FULL"));
		if (!Name.IsEmpty()) return Name;
		// ap_gun_receiver -> Receiver.
		Name = R.GetString(MakeTag("EDID"));
		int32 Underscore;
		if (Name.FindLastChar(TEXT('_'), Underscore)) Name = Name.Mid(Underscore + 1);
		if (Name.Len()) Name[0] = FChar::ToUpper(Name[0]);
		return Name;
	}

}

TSharedRef<const CEModCrafting::FCatalog> CEModCrafting::GetCatalog(const FCEGameData& Data)
{
	FScopeLock Lock(&CatalogLock);
	// (Built again after scripts edit records: the menus hold the catalog they were given meanwhile.)
	const int32 Edits = CEWorld::GetRecordEditRevision();
	if (CatalogBuilt && CatalogData == &Data && CatalogEdits == Edits) return CatalogBuilt.ToSharedRef();
	if (CatalogBuilt && CatalogData == &Data) UE_LOG(LogCEWorld, Log, TEXT("Mod crafting: scripts edited records; catalog built again"));
	CatalogBuilt = BuildModCatalog(Data);
	CatalogData = &Data;
	CatalogEdits = Edits;
	return CatalogBuilt.ToSharedRef();
}

void CEModCrafting::ApplyRecipeEdit(const FCERecordEdits::FRecipe& Edit, FRecipe& Recipe)
{
	if (Edit.Components.IsSet())
	{
		Recipe.Components.Reset();
		for (const TPair<FFormKey, int32>& P : Edit.Components.GetValue()) if (!P.Key.IsNull() && P.Value > 0) Recipe.Components.Add(P);
	}
	if (Edit.Count.IsSet()) Recipe.Count = FMath::Max(Edit.Count.GetValue(), 1);
	if (Edit.Priority.IsSet()) Recipe.Priority = Edit.Priority.GetValue();
	if (Edit.Created.IsSet()) Recipe.Mod = Edit.Created.GetValue();
	if (Edit.Workbench.IsSet()) Recipe.Workbench = Edit.Workbench.GetValue();
}

CEModCrafting::EBench CEModCrafting::BenchType(const FCEGameData& Data, const FFormKey& Furniture)
{
	FRecordData R;
	FString Error;
	if (Furniture.IsNull() || !Data.GetDatabase().Read(Furniture, R, Error) || R.Type != MakeTag("FURN")) return EBench::None;
	const TConstArrayView<uint8> B = R.Get(MakeTag("WBDT"));
	if (B.IsEmpty()) return EBench::None;
	switch (B[0])
	{
	case uint8(EBench::Weapons): return EBench::Weapons;
	case uint8(EBench::Armor): return EBench::Armor;
	case uint8(EBench::Alchemy): return EBench::Alchemy;
	case uint8(EBench::CreateObject): return EBench::CreateObject;
	default: return EBench::None;
	}
}

TArray<const CEModCrafting::FRecipe*> CEModCrafting::RecipesAt(const FCEGameData& Data, const FCatalog& Catalog, const FFormKey& Furniture)
{
	TArray<const FRecipe*> Out;
	FRecordData R;
	FString Error;
	if (Furniture.IsNull() || !Data.GetDatabase().Read(Furniture, R, Error)) return Out;
	const TConstArrayView<uint8> K = R.Get(MakeTag("KWDA"));
	for (int32 i = 0; i + 4 <= K.Num(); i += 4)
	{
		uint32 Id = 0;
		FMemory::Memcpy(&Id, K.GetData() + i, 4);
		if (const TArray<FRecipe>* At = Id ? Catalog.ByWorkbench.Find(R.ResolveFormId(Id)) : nullptr)
		{
			for (const FRecipe& Recipe : *At) Out.AddUnique(&Recipe);
		}
	}
	return Out;
}

bool CEModCrafting::IsForBench(const FCEGameData& Data, const FFormKey& Item, EBench Bench)
{
	FRecordData R;
	FString Error;
	if (!Data.GetDatabase().Read(Item, R, Error) || (R.Flags & 0x4) != 0) return false;
	return (Bench == EBench::Weapons && R.Type == MakeTag("WEAP")) || (Bench == EBench::Armor && R.Type == MakeTag("ARMO"));
}

TArray<FFormKey> CEModCrafting::WithMod(const FCEGameData& Data, TConstArrayView<FFormKey> Chosen, const FFormKey& Mod)
{
	TArray<FFormKey> Out(Chosen.GetData(), Chosen.Num());
	const FFormKey One[] = { Mod };
	CEWorld::AttachMods(Data, Out, One);
	return Out;
}

TArray<FFormKey> CEModCrafting::FittedMods(const FCEGameData& Data, const FFormKey& Item, TConstArrayView<FFormKey> Chosen)
{
	FItemRecordInfo Info;
	if (!CEWorld::ReadItem(Data, Item, Info)) return {};
	TArray<FFormKey> Top = Info.DefaultMods;
	CEWorld::AttachMods(Data, Top, Chosen);
	TArray<FFormKey> Out;
	TFunction<void(const FFormKey&, int32)> Expand = [&](const FFormKey& Mod, int32 Depth)
	{
		if (Depth > 8 || Out.Contains(Mod)) return;
		FRecordData R;
		FObjectModInfo M;
		FString Error;
		if (!Data.GetDatabase().Read(Mod, R, Error) || !CEData::DecodeObjectMod(R, M)) return;
		if (M.bCollection)
		{
			if (M.Includes.Num()) Expand(M.Includes[0].Mod, Depth + 1);
			return;
		}
		Out.Add(Mod);
		for (const FObjectModInfo::FInclude& Include : M.Includes) if (!Include.bOptional) Expand(Include.Mod, Depth + 1);
	};
	for (const FFormKey& Mod : Top) Expand(Mod, 0);
	return Out;
}

TArray<CEModCrafting::FSlot> CEModCrafting::SlotsOf(const FCEGameData& Data, const FCatalog& Catalog, const FFormKey& Item, TConstArrayView<FFormKey> Chosen,
	TFunctionRef<bool(const FFormKey& Loose)> Carried)
{
	TArray<FSlot> Out;
	FRecordData R;
	FString Error;
	if (!Data.GetDatabase().Read(Item, R, Error)) return Out;
	const uint32 Type = R.Type;
	const TArray<FFormKey> Keywords = ModFormIds(R, MakeTag("KWDA"));
	const TArray<FFormKey> Fitted = FittedMods(Data, Item, Chosen);
	// The slots: the item's, then those its mods open (in that order, as the menu lists them).
	TArray<FFormKey> Points = ModFormIds(R, MakeTag("APPR"));
	TMap<FFormKey, FFormKey> CurrentAt;
	for (const FFormKey& Mod : Fitted)
	{
		const FMod* M = Catalog.FindMod(Mod);
		if (!M) continue;
		for (const FFormKey& P : M->Info.AttachParentSlots) Points.AddUnique(P);
		if (!M->Info.AttachPoint.IsNull()) CurrentAt.Add(M->Info.AttachPoint, Mod);
	}
	for (const FFormKey& Point : Points)
	{
		const TArray<FFormKey>* Candidates = Catalog.ByPoint.Find(Point);
		if (!Candidates) continue;
		FSlot Slot;
		Slot.Point = Point;
		Slot.Current = CurrentAt.FindRef(Point);
		for (const FFormKey& Mod : *Candidates)
		{
			const FMod& M = Catalog.Mods[Mod];
			if (M.Info.FormType != Type) continue;
			bool bFits = M.Info.TargetKeywords.IsEmpty();
			for (const FFormKey& K : M.Info.TargetKeywords) if (Keywords.Contains(K)) { bFits = true; break; }
			if (!bFits) continue;
			if (Mod == Slot.Current || Catalog.Recipes.Contains(Mod) || (!M.Info.LooseMod.IsNull() && Carried(M.Info.LooseMod))) Slot.Options.Add(Mod);
		}
		if (!Slot.Current.IsNull()) Slot.Options.AddUnique(Slot.Current);
		if (Slot.Options.Num() == 0 || (Slot.Options.Num() == 1 && Slot.Options[0] == Slot.Current)) continue;
		// By recipe priority, then name (the game's order).
		Slot.Options.Sort([&Catalog](const FFormKey& A, const FFormKey& B)
		{
			const FRecipe* RA = Catalog.FirstRecipe(A);
			const FRecipe* RB = Catalog.FirstRecipe(B);
			const int32 PA = RA ? RA->Priority : 0, PB = RB ? RB->Priority : 0;
			return PA != PB ? PA < PB : Catalog.Mods[A].Name < Catalog.Mods[B].Name;
		});
		Slot.Name = SlotName(Data, Point);
		Out.Add(MoveTemp(Slot));
	}
	return Out;
}

TArray<FFormKey> CEModCrafting::ItemKeywords(const FCEGameData& Data, const FCatalog& Catalog, const FFormKey& Item, TConstArrayView<FFormKey> Chosen)
{
	FRecordData R;
	FString Error;
	TArray<FFormKey> Out;
	if (Data.GetDatabase().Read(Item, R, Error)) Out = ModFormIds(R, MakeTag("KWDA"));
	for (const FFormKey& Mod : FittedMods(Data, Item, Chosen))
	{
		const FMod* M = Catalog.FindMod(Mod);
		if (!M) continue;
		for (const FObjectModInfo::FProperty& P : M->Info.Properties)
		{
			if (P.Form.IsNull()) continue;
			FRecordData K;
			if (!Data.GetDatabase().Read(P.Form, K, Error) || K.Type != MakeTag("KYWD")) continue;
			if (P.Function == 1) Out.Remove(P.Form); else Out.AddUnique(P.Form);
		}
	}
	return Out;
}
