// SPDX-License-Identifier: MIT
// Power grids for scripts: Workshop Framework's two DLLs (WSFWIdentifier, PowerGridTools) and F4SE's
// ObjectReference.TransmitConnectedPower / HasSharedPowerGrid, from their published script declarations (the DLLs are
// never used). The game keeps each settlement's grids as a structure of its own that can go bad (nodes left behind by
// scrapped objects, grids that stop carrying power); those DLLs find and repair that. Here grids aren't kept: they're
// worked out from what's built and its wires whenever asked (UCEWorkshopSubsystem::PowerGridsAt), so every grid is
// good, there are no invalid nodes, and fixing or resetting one just works power out again.
#include "CEScriptState.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorkshopSubsystem.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEWorldLog.h"
#include "CEScript/ScriptVM.h"
#include "Engine/World.h"

using namespace CEScript;

void UCEScriptSubsystem::RegisterPowerGridNatives()
{
	using SV = FScriptValue;
	FScriptVM& V = *VM;
	auto Self = [this](const FNativeCall& C) { return FormOf(C.Self); };
	auto Workshops = [this]() { return GetWorld() ? GetWorld()->GetSubsystem<UCEWorkshopSubsystem>() : nullptr; };
	auto Grids = [this, Workshops](const FNativeCall& C) { UCEWorkshopSubsystem* W = Workshops(); return W ? W->PowerGridsAt(ArgForm(C, 0)) : TMap<FFormKey, int32>(); };
	auto CountOf = [](const TMap<FFormKey, int32>& G) { int32 N = 0; for (const TPair<FFormKey, int32>& P : G) N = FMath::Max(N, P.Value + 1); return N; };
	auto IntArray = [](const TArray<int32>& Items)
	{
		TSharedPtr<CEScript::FScriptArray> A = MakeShared<CEScript::FScriptArray>();
		A->ElementType = TEXT("Int");
		for (int32 I : Items) A->Items.Add(SV::MakeInt(I));
		return SV::MakeArray(A);
	};
	auto Recompute = [Workshops]() { if (UCEWorkshopSubsystem* W = Workshops()) W->RecomputePower(); };
	const FName Id(TEXT("WSFWIdentifier")), Tools(TEXT("PowerGridTools")), Ref(TEXT("ObjectReference"));

	// ---------------------------------------------------------------- WSFWIdentifier
	V.RegisterNative(Id, TEXT("GetPowerGridCount"), [Grids, CountOf](FNativeCall& C) { C.Result = SV::MakeInt(CountOf(Grids(C))); });
	V.RegisterNative(Id, TEXT("GetGoodPowerGridIndices"), [Grids, CountOf, IntArray](FNativeCall& C)
	{
		TArray<int32> All;
		for (int32 i = 0, N = CountOf(Grids(C)); i < N; ++i) All.Add(i);
		C.Result = IntArray(All);
	});
	V.RegisterNative(Id, TEXT("GetBadPowerGridIndices"), [IntArray](FNativeCall& C) { C.Result = IntArray({}); });
	V.RegisterNative(Id, TEXT("GetInvalidNodeFormIDs"), [IntArray](FNativeCall& C) { C.Result = IntArray({}); });
	// RemoveNodesFromPowerGrid(workshop, form ids): the ids it took out; there are no stale nodes to take.
	V.RegisterNative(Id, TEXT("RemoveNodesFromPowerGrid"), [IntArray, Recompute](FNativeCall& C) { Recompute(); C.Result = IntArray({}); });
	V.RegisterNative(Id, TEXT("GetPowerGridIndexForObject"), [this, Grids](FNativeCall& C)
	{
		const int32* Grid = Grids(C).Find(ArgForm(C, 1));
		C.Result = SV::MakeInt(Grid ? *Grid : -1);
	});
	// CheckAndFixPowerGridWithFilter(workshop, fix, grid filter): PowerGridStatistics.
	V.RegisterNative(Id, TEXT("CheckAndFixPowerGridWithFilter"), [this, Grids, CountOf, Recompute](FNativeCall& C)
	{
		if (C.Args.IsValidIndex(1) && C.Args[1].AsInt() != 0) Recompute();
		const TMap<FFormKey, int32> G = Grids(C);
		SV Stats = VM->NewStruct(TEXT("WSFWIdentifier#PowerGridStatistics"));
		auto Set = [&Stats](const TCHAR* Name, SV Value) { if (SV* M = FScriptVM::StructMember(Stats, Name)) *M = Value; };
		Set(TEXT("checked"), SV::MakeBool(true));
		Set(TEXT("broken"), SV::MakeBool(false));
		Set(TEXT("totalGrids"), SV::MakeInt(CountOf(G)));
		Set(TEXT("numBadGrids"), SV::MakeInt(0));
		Set(TEXT("totalNodes"), SV::MakeInt(G.Num()));
		Set(TEXT("validNodes"), SV::MakeInt(G.Num()));
		Set(TEXT("invalidNodes"), SV::MakeInt(0));
		C.Result = Stats;
	});
	V.RegisterNative(Id, TEXT("ScanPowerGridWithFilter"), [Recompute](FNativeCall& C) { Recompute(); C.Result = SV::MakeBool(true); });
	V.RegisterNative(Id, TEXT("ResetPowerGrid"), [Recompute](FNativeCall& C) { Recompute(); C.Result = SV::MakeBool(true); });
	// GetReferenceName(ref): its name as shown (a given name first), else its base's.
	V.RegisterNative(Id, TEXT("GetReferenceName"), [this](FNativeCall& C)
	{
		const FFormKey R = ArgForm(C, 0);
		const FString* Given = State ? State->FormNames.Find(R) : nullptr;
		if (!Given && State) Given = State->FormNames.Find(ReferenceBase(R));
		const TSharedPtr<const FCEGameData> Data = GameData();
		C.Result = SV::MakeString(Given ? *Given : Data && !R.IsNull() ? Data->GetDisplayName(ReferenceBase(R)) : FString());
	});

	// ---------------------------------------------------------------- PowerGridTools
	V.RegisterNative(Tools, TEXT("FixPowerGrids"), [Recompute](FNativeCall& C) { Recompute(); C.Result = SV::MakeBool(true); });
	V.RegisterNative(Tools, TEXT("HasBadPowerGrids"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	// Scrap / Store(ref, workshop): as the player would in workshop mode (wires on it go too).
	for (const bool bStore : { false, true })
	{
		V.RegisterNative(Tools, bStore ? TEXT("Store") : TEXT("Scrap"), [this, Workshops, bStore](FNativeCall& C)
		{
			UCEWorkshopSubsystem* W = Workshops();
			C.Result = SV::MakeBool(W && W->HostScrapOrStore(ArgForm(C, 0), ArgForm(C, 1), bStore));
		});
	}

	// ---------------------------------------------------------------- F4SE ObjectReference
	V.RegisterNative(Ref, TEXT("TransmitConnectedPower"), [Recompute](FNativeCall& C) { Recompute(); C.Result = SV::MakeBool(true); });
	// HasSharedPowerGrid(akCompare): both built at one workbench and on one grid.
	V.RegisterNative(Ref, TEXT("HasSharedPowerGrid"), [this, Self, Workshops](FNativeCall& C)
	{
		UCEWorkshopSubsystem* W = Workshops();
		const FFormKey A = Self(C), B = ArgForm(C, 0);
		const FCEWorkshopItem* Item = W ? W->GetItems().Find(A) : nullptr;
		bool bShared = false;
		if (Item && !B.IsNull())
		{
			const TMap<FFormKey, int32> G = W->PowerGridsAt(Item->Workbench);
			const int32* GA = G.Find(A);
			const int32* GB = G.Find(B);
			bShared = GA && GB && *GA == *GB;
		}
		C.Result = SV::MakeBool(bShared);
	});
}
