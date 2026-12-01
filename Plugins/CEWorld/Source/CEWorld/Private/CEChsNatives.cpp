// SPDX-License-Identifier: MIT
// Commonwealth Home Shopping's own F4SE plugin, done by the engine: the shop terminal's menu (homeShoppingUI) calls
// CHS_homeShopping_F4SE natives through f4se.CallGlobalFunctionNoWait, and the plugin answers by calling the menu's
// functions. Worked out from the menu's scripts (what it calls and what it expects called on it), the mod's compiled
// Papyrus, its plugin records and its own help text (translations); nothing of the plugin itself is used.
//
// What the shop does: the Market lists vendors by area (Diamond City, Goodneighbor, Bunker Hill; Far Harbor, Acadia,
// the Children of Atom; Nuka-World; the factions; "mini shops" = any other vendor the player has traded with). An area's
// shops are on the network once the player has found the area (one of its map markers) or traded with the vendor.
// Trading goes through the game's barter menu with the shop's seller standing in for the vendor; what's bought waits
// in the paid-items box until a delivery is asked for (100 caps, free over 2000). The delivery box's contents can be
// sold, minigames earn points that become caps, and a daily deal changes prices or points.
#include "CEScriptState.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEInventory.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldLog.h"
#include "CEData/FormDatabase.h"
#include "CEData/ItemRecords.h"
#include "CEData/LoadOrder.h"
#include "CEData/RecordData.h"
#include "CEScript/ScriptVM.h"

using namespace CEScript;
using CEScriptDetail::Tag;

namespace
{
	using SV = FScriptValue;
	const TCHAR* ChsMenu = TEXT("homeShoppingUI");
	const TCHAR* ChsScript = TEXT("CHS_homeShopping_F4SE");
	const FName ChsPlugin(TEXT("CommonwealthHomeShopping.esp"));

	/** The Market's shop lists (requestViewShopList's index), then the region-only ones. */
	enum EChsCategory : int32
	{
		DiamondCity, Goodneighbor, BunkerHill, FarHarbor, Acadia, ChildrenOfAtom, NukaWorld, Factions, NumCategories
	};
	/** Which location (by editor id) puts a vendor in which list; the first match up a vendor's location chain wins. */
	struct FAreaRule { EChsCategory Category; const TCHAR* Pattern; };
	const FAreaRule AreaRules[] = {
		{ DiamondCity, TEXT("DiamondCity") }, { Goodneighbor, TEXT("Goodneighbor") }, { BunkerHill, TEXT("BunkerHill") },
		{ FarHarbor, TEXT("FarHarborSettlement") }, { Acadia, TEXT("Acadia") }, { ChildrenOfAtom, TEXT("Nucleus") },
		{ NukaWorld, TEXT("NukaWorld") },
		{ Factions, TEXT("Prydwen") }, { Factions, TEXT("RailroadHQ") }, { Factions, TEXT("InstituteLocation") }, { Factions, TEXT("TheCastle") },
		{ Factions, TEXT("BostonAirport") },
	};
	/** The globals counting each list's shops (and the mini shops'). */
	const TCHAR* CountGlobals[] = {
		TEXT("CHS_global_activeShopCount_diamond"), TEXT("CHS_global_activeShopCount_goodneighbor"), TEXT("CHS_global_activeShopCount_bunkerhill"),
		TEXT("CHS_global_activeShopCount_farharbor"), TEXT("CHS_global_activeShopCount_acadia"), TEXT("CHS_global_activeShopCount_childrenofatom"),
		TEXT("CHS_global_activeShopCount_nukaworld"), TEXT("CHS_global_activeShopCount_factions"),
	};
	/** requestPlaySound's indexes (from where the menu plays them: 0 a minesweeper cell opened, 2 a mine, 5 a button...). */
	const TCHAR* Sounds[] = {
		TEXT("CHS_MineTouchSound"), TEXT("CHS_MineClearSound"), TEXT("CHS_MineBombSound"), TEXT("CHS_MineTouchFailSound"), TEXT("CHS_rewardCapsSound"),
		TEXT("CHS_clickSound"), TEXT("CHS_othelloPlaceStoneSound"), TEXT("CHS_othelloPlayerTurnSound"), TEXT("CHS_othelloEndSound"), TEXT("CHS_paybackSound"),
	};
	/** The shop tags (ParentTag): gun, melee, thrown, armor, medicine, chems, food, misc. */
	enum : int32 { TagGun = 1, TagMelee = 2, TagThrow = 4, TagArmor = 8, TagMedic = 16, TagChem = 32, TagFood = 64, TagMisc = 128, TagAll = 255 };

	struct FChsShop
	{
		FFormKey Faction;
		FFormKey Vendor;
		/** EChsCategory, or INDEX_NONE (a mini shop once traded with). */
		int32 Category = INDEX_NONE;
		/** The location that put it in its list (found when a map marker under it is). */
		FFormKey Area;
		FString Location, Name;
		int32 Tags = 0;
	};

	/** Othello: 64 cells, 0 empty, 1 and 2 the stones (3 marks a legal move for the menu). */
	using FBoard = TArray<int32, TInlineAllocator<64>>;
	const int32 Directions[8][2] = { { -1, -1 }, { -1, 0 }, { -1, 1 }, { 0, -1 }, { 0, 1 }, { 1, -1 }, { 1, 0 }, { 1, 1 } };

	TArray<int32> OthelloFlips(const FBoard& B, int32 Cell, int32 Color)
	{
		TArray<int32> Flips;
		if (B[Cell] != 0) return Flips;
		const int32 Row = Cell / 8, Col = Cell % 8, Other = 3 - Color;
		for (const auto& D : Directions)
		{
			TArray<int32, TInlineAllocator<8>> Line;
			int32 R = Row + D[0], C = Col + D[1];
			while (R >= 0 && R < 8 && C >= 0 && C < 8 && B[R * 8 + C] == Other) { Line.Add(R * 8 + C); R += D[0]; C += D[1]; }
			if (Line.Num() && R >= 0 && R < 8 && C >= 0 && C < 8 && B[R * 8 + C] == Color) Flips.Append(Line);
		}
		return Flips;
	}
	TArray<int32> OthelloMoves(const FBoard& B, int32 Color)
	{
		TArray<int32> Moves;
		for (int32 i = 0; i < 64; ++i) if (B[i] == 0 && OthelloFlips(B, i, Color).Num()) Moves.Add(i);
		return Moves;
	}
	FBoard OthelloPlay(const FBoard& B, int32 Cell, int32 Color)
	{
		FBoard Out = B;
		for (int32 F : OthelloFlips(B, Cell, Color)) Out[F] = Color;
		Out[Cell] = Color;
		return Out;
	}
	/** Corners best, the squares next to them worst, edges good: the classic weights, plus mobility. */
	int32 OthelloScore(const FBoard& B, int32 Color)
	{
		static const int32 Weights[64] = {
			100, -20, 10, 5, 5, 10, -20, 100,  -20, -50, -2, -2, -2, -2, -50, -20,  10, -2, 1, 1, 1, 1, -2, 10,  5, -2, 1, 0, 0, 1, -2, 5,
			5, -2, 1, 0, 0, 1, -2, 5,  10, -2, 1, 1, 1, 1, -2, 10,  -20, -50, -2, -2, -2, -2, -50, -20,  100, -20, 10, 5, 5, 10, -20, 100 };
		int32 Score = 0, Empty = 0, Mine = 0, Theirs = 0;
		for (int32 i = 0; i < 64; ++i)
		{
			if (B[i] == Color) { Score += Weights[i]; ++Mine; }
			else if (B[i] == 3 - Color) { Score -= Weights[i]; ++Theirs; }
			else ++Empty;
		}
		if (Empty == 0) return (Mine - Theirs) * 1000;
		return Score + 5 * (OthelloMoves(B, Color).Num() - OthelloMoves(B, 3 - Color).Num());
	}
	int32 OthelloSearch(const FBoard& B, int32 Color, int32 ToMove, int32 Depth, int32 Alpha, int32 Beta)
	{
		const TArray<int32> Moves = OthelloMoves(B, ToMove);
		if (Depth <= 0) return OthelloScore(B, Color);
		if (Moves.IsEmpty())
		{
			if (OthelloMoves(B, 3 - ToMove).IsEmpty()) return OthelloScore(B, Color);
			return OthelloSearch(B, Color, 3 - ToMove, Depth - 1, Alpha, Beta);
		}
		const bool bMine = ToMove == Color;
		for (int32 Move : Moves)
		{
			const int32 V = OthelloSearch(OthelloPlay(B, Move, ToMove), Color, 3 - ToMove, Depth - 1, Alpha, Beta);
			if (bMine) Alpha = FMath::Max(Alpha, V); else Beta = FMath::Min(Beta, V);
			if (Alpha >= Beta) break;
		}
		return bMine ? Alpha : Beta;
	}
	FBoard ParseBoard(const FString& Text)
	{
		TArray<FString> Parts;
		Text.ParseIntoArray(Parts, TEXT("/"), false);
		FBoard B;
		B.SetNumZeroed(64);
		for (int32 i = 0; i < 64 && i < Parts.Num(); ++i)
		{
			const int32 V = FCString::Atoi(*Parts[i]);
			B[i] = V == 1 || V == 2 ? V : 0;
		}
		return B;
	}
}

/** What the shop's plugin keeps between calls (what lasts goes to the save as PluginValues "CHS.*"). */
struct FCEChsState
{
	bool bBuilt = false;
	TArray<FChsShop> Shops;
	/** The terminal's delivery box (openShoppingMenu's). */
	FFormKey Box;
	/** sendMiniShopDatas: the mini shops the quest keeps. */
	TArray<FFormKey> MiniFactions;
	TArray<FString> MiniLocations, MiniNames;
	/** Othello: the board and whose turn getOtelloGameBoard was last given, its legal moves. */
	FBoard Board;
	int32 Turn = 1;
	TArray<int32> Moves;
};

void UCEScriptSubsystem::RegisterChsNatives()
{
	FScriptVM& V = *VM;
	const FName Chs(ChsScript);
	TSharedRef<FCEChsState> S = MakeShared<FCEChsState>();
	TWeakObjectPtr<UCEScriptSubsystem> WeakThis(this);

	auto Invoke = [this](const TCHAR* Path, TArray<SV> Args = {})
	{
		if (InvokeMenu) InvokeMenu(ChsMenu, Path, Args);
	};
	auto Form = [this](uint32 Type, const TCHAR* EditorId) -> FFormKey
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		return Data ? Data->GetDatabase().FindByEditorId(Type, EditorId) : FFormKey();
	};
	auto Global = [this, Form](const TCHAR* EditorId) -> float
	{
		const FFormKey G = Form(Tag("GLOB"), EditorId);
		return G.IsNull() ? 0.f : GlobalValue(G);
	};
	auto SetGlobal = [this, Form](const TCHAR* EditorId, float Value)
	{
		const FFormKey G = Form(Tag("GLOB"), EditorId);
		if (!G.IsNull()) State->Globals.Add(G, Value);
	};
	auto Value = [this](const TCHAR* Key) -> FString
	{
		const FString* Found = State->PluginValues.Find(Key);
		return Found ? *Found : FString();
	};
	auto RuntimeId = [this](const FFormKey& F) -> int32
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		return Data ? int32(Data->GetLoadOrder().ToRuntimeId(F)) : 0;
	};
	auto Caps = [this]() { return CountCharacterItem ? CountCharacterItem(PlayerReference(), FFormKey(FName(TEXT("Fallout4.esm")), 0x00000F)) : 0; };
	auto Sound = [this, Form](int32 Index)
	{
		if (!PlaySound || Index < 0 || Index >= int32(UE_ARRAY_COUNT(Sounds))) return;
		const FFormKey Descriptor = Form(Tag("SNDR"), Sounds[Index]);
		if (!Descriptor.IsNull()) PlaySound(Descriptor, PlayerReference(), nullptr);
	};
	// Today's deal (0..5; 99 the credit card buyback while the player has a card to sell; 98 once sold) and the daily
	// banner rewards, rolled again each game day.
	auto NewDay = [this, Value, SetGlobal, Global, Form]()
	{
		const int64 Day = VM ? int64(VM->GetGameHours() / 24.0) : 0;
		if (Value(TEXT("CHS.Day")) == LexToString(Day)) return;
		State->PluginValues.Add(TEXT("CHS.Day"), LexToString(Day));
		SetGlobal(TEXT("CHS_global_canBannerReward01"), 1.f);
		SetGlobal(TEXT("CHS_global_canBannerReward02"), 1.f);
		const FFormKey Card = Form(Tag("MISC"), TEXT("ChargeCard"));
		const bool bCard = !Card.IsNull() && CountCharacterItem && CountCharacterItem(PlayerReference(), Card) > 0;
		const int32 Promo = bCard && Global(TEXT("CHS_global_promoAlreadySaleCard")) < 0.5f ? 99 : FMath::RandRange(0, 5);
		SetGlobal(TEXT("CHS_global_promoType"), float(Promo));
		UE_LOG(LogCEWorld, Log, TEXT("Home shopping: day %lld's deal is %d"), Day, Promo);
	};
	auto Promo = [Global]() { return FMath::RoundToInt(Global(TEXT("CHS_global_promoType"))); };

	// ---- the shops: every vendor faction with a placed member, in the list its home's location puts it in
	auto Build = [this, S]()
	{
		if (S->bBuilt) return;
		S->bBuilt = true;
		const TSharedPtr<const FCEGameData> Data = GameData();
		if (!Data) return;
		const double Start = FPlatformTime::Seconds();
		const FFormDatabase& Db = Data->GetDatabase();
		TSet<FFormKey> VendorFactions;
		TArray<FFormKey> Npcs;
		Db.ForEachForm([&](const FFormKey& Key, const FFormDatabase::FLocation& Where)
		{
			if (Where.bDeleted || Key.Plugin == ChsPlugin) return;
			if (Where.Type == Tag("FACT")) VendorFactions.Add(Key);
			else if (Where.Type == Tag("NPC_")) Npcs.Add(Key);
		});
		for (auto It = VendorFactions.CreateIterator(); It; ++It)
		{
			FRecordData R;
			if (!ReadRecord(*It, R) || R.GetFormKey(Tag("VENC")).IsNull()) It.RemoveCurrent();
		}
		auto EditorIdOf = [&Db](const FFormKey& F)
		{
			FRecordData R;
			FString Error;
			return Db.Read(F, R, Error) ? R.GetString(Tag("EDID")) : FString();
		};
		auto TagsOf = [&](const FFormKey& Faction)
		{
			FRecordData R;
			if (!ReadRecord(Faction, R)) return int32(TagAll);
			const TConstArrayView<uint8> Venv = R.Get(Tag("VENV"));
			const bool bNotInList = Venv.Num() > 9 && Venv[9] != 0;
			int32 Listed = 0;
			FRecordData List;
			if (ReadRecord(R.GetFormKey(Tag("VEND")), List))
			{
				for (int32 i = 0; i < List.Count(Tag("LNAM")); ++i)
				{
					uint32 Id = 0;
					if (!List.Read(Tag("LNAM"), 0, Id, i)) continue;
					const FFormKey K = List.ResolveFormId(Id);
					const FString E = EditorIdOf(K);
					if (E.Contains(TEXT("NoSale"))) continue;
					if (E.Contains(TEXT("Weapon")) || E.Contains(TEXT("Gun"))) Listed |= TagGun | TagMelee | TagThrow;
					else if (E.Contains(TEXT("Armor")) || E.Contains(TEXT("Cloth")) || E.Contains(TEXT("Apparel"))) Listed |= TagArmor;
					else if (E.Contains(TEXT("Chem")) || E.Contains(TEXT("Med")) || E.Contains(TEXT("Stim"))) Listed |= TagMedic | TagChem;
					else if (E.Contains(TEXT("Food")) || E.Contains(TEXT("Drink"))) Listed |= TagFood;
					else Listed |= TagMisc;
				}
			}
			return bNotInList ? (Listed == TagAll ? int32(TagMisc) : (TagAll & ~Listed)) : (Listed ? Listed : int32(TagMisc));
		};
		struct FMember { FFormKey Ref, Npc; int32 Category = INDEX_NONE; FFormKey Area, Location; };
		TMap<FFormKey, TArray<FMember>> Members;
		for (const FFormKey& Npc : Npcs)
		{
			FRecordData R;
			if (!ReadRecord(Npc, R)) continue;
			for (int32 i = 0; i < R.Count(Tag("SNAM")); ++i)
			{
				uint32 Id = 0;
				if (!R.Read(Tag("SNAM"), 0, Id, i)) continue;
				const FFormKey Faction = R.ResolveFormId(Id);
				if (!VendorFactions.Contains(Faction)) continue;
				for (const FFormKey& Ref : PlacedActorsOf(Npc))
				{
					FMember M;
					M.Ref = Ref;
					M.Npc = Npc;
					M.Location = ReferenceLocation(Ref);
					FFormKey L = M.Location;
					for (int32 Up = 0; Up < 8 && !L.IsNull() && M.Category == INDEX_NONE; ++Up)
					{
						const FString E = EditorIdOf(L);
						for (const FAreaRule& Rule : AreaRules)
						{
							if (E.Contains(Rule.Pattern)) { M.Category = Rule.Category; M.Area = L; break; }
						}
						FRecordData Loc;
						L = ReadRecord(L, Loc) ? Loc.GetFormKey(Tag("PNAM")) : FFormKey();
					}
					Members.FindOrAdd(Faction).Add(M);
				}
			}
		}
		for (const TPair<FFormKey, TArray<FMember>>& P : Members)
		{
			// Its list: where its members live, when they agree (factions spread over many places, like settlement
			// vendors, are in none).
			int32 Category = INDEX_NONE;
			bool bMixed = false;
			const FMember* Best = nullptr;
			for (const FMember& M : P.Value)
			{
				if (M.Category == INDEX_NONE) continue;
				if (Category != INDEX_NONE && Category != M.Category) bMixed = true;
				Category = M.Category;
				// The vendor rather than its guards or pack brahmin.
				const FString Who = EditorIdOf(M.Npc);
				if (!Best || (!Who.Contains(TEXT("Guard")) && !Who.Contains(TEXT("Brahmin")) && (EditorIdOf(Best->Npc).Contains(TEXT("Guard")) || EditorIdOf(Best->Npc).Contains(TEXT("Brahmin"))))) Best = &M;
			}
			if (bMixed || !Best) continue;
			FChsShop Shop;
			Shop.Faction = P.Key;
			Shop.Vendor = Best->Ref;
			Shop.Category = Category;
			Shop.Area = Best->Area;
			Shop.Name = Data->GetDisplayName(Best->Npc);
			Shop.Location = Data->GetDisplayName(Best->Location);
			if (Shop.Location.IsEmpty()) Shop.Location = Data->GetDisplayName(Best->Area);
			Shop.Tags = TagsOf(P.Key);
			if (Shop.Name.IsEmpty()) continue;
			S->Shops.Add(MoveTemp(Shop));
		}
		S->Shops.Sort([](const FChsShop& A, const FChsShop& B) { return A.Category != B.Category ? A.Category < B.Category : A.Location != B.Location ? A.Location < B.Location : A.Name < B.Name; });
		UE_LOG(LogCEWorld, Log, TEXT("Home shopping: %d shops from %d vendor factions (%.2f s)"), S->Shops.Num(), VendorFactions.Num(), FPlatformTime::Seconds() - Start);
	};
	// Shops on the network: their area found (a discovered map marker in it) or traded with.
	auto ActiveList = [Form]() { return Form(Tag("FLST"), TEXT("CHS_currentActiveShopList")); };
	auto Active = [this, S, ActiveList]()
	{
		TSet<FFormKey> Found;
		for (const FFormKey& Marker : State->DiscoveredMarkers)
		{
			FFormKey L = ReferenceLocation(Marker);
			for (int32 Up = 0; Up < 8 && !L.IsNull(); ++Up)
			{
				Found.Add(L);
				FRecordData Loc;
				L = ReadRecord(L, Loc) ? Loc.GetFormKey(Tag("PNAM")) : FFormKey();
			}
		}
		const TArray<FFormKey>* Traded = State->ListAdded.Find(ActiveList());
		TArray<const FChsShop*> Out;
		for (const FChsShop& Shop : S->Shops)
		{
			if (Found.Contains(Shop.Area) || (Traded && Traded->Contains(Shop.Faction))) Out.Add(&Shop);
		}
		return Out;
	};
	auto Show = [this, S, Invoke, RuntimeId](TFunctionRef<bool(const FChsShop&)> Which, TArrayView<const FChsShop* const> Shops)
	{
		TArray<SV> Flat;
		for (const FChsShop* Shop : Shops)
		{
			if (!Which(*Shop)) continue;
			Flat.Append({ SV::MakeInt(RuntimeId(Shop->Faction)), SV::MakeString(Shop->Location), SV::MakeString(Shop->Name), SV::MakeInt(Shop->Tags) });
		}
		Invoke(TEXT("root1.parentBrowser.parentMarket.parentShopList.populateShopDatas"), MoveTemp(Flat));
	};

	V.RegisterNative(Chs, TEXT("checkExternalEventRegistered"), [this](FNativeCall& C)
	{
		const FString Lower = TEXT("chs_shopping_barter");
		C.Result = SV::MakeBool(State && State->ExternalListeners.ContainsByPredicate([&Lower](const FCEScriptState::FExternalListener& L) { return L.Event == Lower && L.Listener.IsValid(); }));
	});
	V.RegisterNative(Chs, TEXT("openShoppingMenu"), [this, S, Build, Active, NewDay, Value, SetGlobal, Global, Invoke](FNativeCall& C)
	{
		S->Box = ArgForm(C, 0);
		Build();
		NewDay();
		const TArray<const FChsShop*> Shops = Active();
		// Shops new on the network since the terminal was last opened, and each list's count.
		TArray<FString> Known;
		Value(TEXT("CHS.Known")).ParseIntoArray(Known, TEXT(","));
		TArray<FString> New;
		int32 Counts[NumCategories] = {};
		for (const FChsShop* Shop : Shops)
		{
			++Counts[Shop->Category];
			const FString Key = Shop->Faction.ToString();
			if (!Known.Contains(Key)) { Known.Add(Key); New.Add(FString::Printf(TEXT("%s (%s)"), *Shop->Name, *Shop->Location)); }
		}
		State->PluginValues.Add(TEXT("CHS.Known"), FString::Join(Known, TEXT(",")));
		for (int32 i = 0; i < NumCategories; ++i) SetGlobal(CountGlobals[i], float(Counts[i]));
		SetGlobal(TEXT("CHS_global_activeShopCount_minishops"), float(S->MiniFactions.Num()));
		const TSharedPtr<const FCEGameData> Data = GameData();
		const FString* Given = State->FormNames.Find(PlayerReference());
		const FString Name = Given ? *Given : Data ? Data->GetDisplayName(ReferenceBase(PlayerReference())) : FString();
		// Language, first page, the member card (name, caps traded), today's deal, the new shops.
		const int32 Traded = FMath::RoundToInt(Global(TEXT("CHS_global_allBuyCaps")) + Global(TEXT("CHS_global_allSellCaps")));
		Invoke(TEXT("root1.swfVariableInit"), { SV::MakeString(TEXT("en")), SV::MakeInt(0), SV::MakeString(Name), SV::MakeInt(Traded),
			SV::MakeInt(FMath::RoundToInt(Global(TEXT("CHS_global_promoType")))), SV::MakeString(FString::Join(New, TEXT(", "))) });
		UE_LOG(LogCEWorld, Log, TEXT("Home shopping: terminal opened, %d shops on the network (%d new; %d map markers found), delivery box %s"), Shops.Num(), New.Num(), State->DiscoveredMarkers.Num(), *S->Box.ToString());
		C.Result = SV::MakeBool(true);
	});
	V.RegisterNative(Chs, TEXT("closeShoppingMenu"), [S](FNativeCall&) { S->Box = FFormKey(); });
	V.RegisterNative(Chs, TEXT("requestPlaySound"), [Sound](FNativeCall& C) { Sound(C.Args.Num() ? C.Args[0].AsInt() : -1); });
	for (const TCHAR* Quiet : { TEXT("clickMainMenu"), TEXT("clickHomeButton"), TEXT("testBarter"), TEXT("testRemove"), TEXT("setOthelloDifficult") })
	{
		V.RegisterNative(Chs, Quiet, [](FNativeCall&) {});
	}
	// The Market: a region (0 the Commonwealth's towns, 1 Far Harbor's, 2 Nuka-World, 3 the factions, 4 mini shops)
	// or one town's list.
	V.RegisterNative(Chs, TEXT("clickMarketRegion"), [this, S, Build, Active, Show, RuntimeId, Invoke](FNativeCall& C)
	{
		Build();
		const int32 Region = C.Args.Num() ? C.Args[0].AsInt() : 0;
		if (Region == 4)
		{
			TArray<SV> Flat;
			for (int32 i = 0; i < S->MiniFactions.Num(); ++i)
			{
				const FChsShop* Known = S->Shops.FindByPredicate([&](const FChsShop& Shop) { return Shop.Faction == S->MiniFactions[i]; });
				Flat.Append({ SV::MakeInt(RuntimeId(S->MiniFactions[i])), SV::MakeString(S->MiniLocations.IsValidIndex(i) ? S->MiniLocations[i] : FString()),
					SV::MakeString(S->MiniNames.IsValidIndex(i) ? S->MiniNames[i] : FString()), SV::MakeInt(Known ? Known->Tags : int32(TagAll)) });
			}
			Invoke(TEXT("root1.parentBrowser.parentMarket.parentShopList.populateShopDatas"), MoveTemp(Flat));
			return;
		}
		const TArray<const FChsShop*> Shops = Active();
		Show([Region](const FChsShop& Shop)
		{
			switch (Region)
			{
			case 0: return Shop.Category <= BunkerHill;
			case 1: return Shop.Category >= FarHarbor && Shop.Category <= ChildrenOfAtom;
			case 2: return Shop.Category == NukaWorld;
			default: return Shop.Category == Factions;
			}
		}, Shops);
	});
	V.RegisterNative(Chs, TEXT("requestViewShopList"), [Build, Active, Show](FNativeCall& C)
	{
		Build();
		const int32 Category = C.Args.Num() ? C.Args[0].AsInt() : 0;
		Show([Category](const FChsShop& Shop) { return Shop.Category == Category; }, Active());
	});
	V.RegisterNative(Chs, TEXT("sendMiniShopDatas"), [this, S](FNativeCall& C)
	{
		S->MiniFactions.Reset();
		S->MiniLocations.Reset();
		S->MiniNames.Reset();
		auto Items = [&C](int32 i) { return C.Args.IsValidIndex(i) && C.Args[i].Array ? C.Args[i].Array->Items : TArray<SV>(); };
		for (const SV& F : Items(0)) S->MiniFactions.Add(F.Object ? FormOf(F.Object) : FFormKey());
		for (const SV& L : Items(1)) S->MiniLocations.Add(L.AsString());
		for (const SV& N : Items(2)) S->MiniNames.Add(N.AsString());
	});

	// ---- trading: the seller (CHS_npc_ShoppingSeller, placed by the quest's requestBarterMenu) stands in for the vendor
	auto Trade = [this, WeakThis, S, Form, Global, SetGlobal, Promo, Sound, Invoke](const FFormKey& Faction, float BuyMult, bool bNoSelling, const FString& Name)
	{
		TSharedPtr<FCEBarterDeal> Deal = MakeShared<FCEBarterDeal>();
		Deal->SellerBase = Form(Tag("NPC_"), TEXT("CHS_npc_ShoppingSeller"));
		Deal->Faction = Faction;
		Deal->Name = Name;
		// The service's 20% on every trade (its help says so), and the day's deal.
		Deal->BuyMult = BuyMult * 1.2f * (Promo() == 2 ? 0.9f : 1.f);
		Deal->SellMult = 0.8f * (Promo() == 3 ? 1.1f : 1.f);
		Deal->bNoSelling = bNoSelling;
		Deal->DeliverTo = Form(Tag("REFR"), TEXT("CHS_cont_paidItemContRef"));
		Deal->OnTrade = [WeakThis, Global, SetGlobal, Promo, Sound](int64 Paid, int64 Earned)
		{
			UCEScriptSubsystem* Me = WeakThis.Get();
			if (!Me) return;
			UE_LOG(LogCEWorld, Log, TEXT("Home shopping: paid %lld, got %lld"), Paid, Earned);
			SetGlobal(TEXT("CHS_global_currentPaidCaps"), Global(TEXT("CHS_global_currentPaidCaps")) + float(Paid));
			SetGlobal(TEXT("CHS_global_allBuyCaps"), Global(TEXT("CHS_global_allBuyCaps")) + float(Paid));
			SetGlobal(TEXT("CHS_global_allSellCaps"), Global(TEXT("CHS_global_allSellCaps")) + float(Earned));
			// Lucky chance: a quarter back in minigame points, now and then.
			if (Promo() == 4 && Paid > 0 && FMath::FRand() < 0.25f)
			{
				SetGlobal(TEXT("CHS_global_miniGamePoint"), Global(TEXT("CHS_global_miniGamePoint")) + float(Paid / 4));
				Sound(9);
			}
		};
		Deal->OnClose = [WeakThis]()
		{
			if (UCEScriptSubsystem* Me = WeakThis.Get()) Me->CallGlobalFunction(ChsScript, TEXT("closeBarterMenu"), {});
		};
		BarterDeal = Deal;
		UE_LOG(LogCEWorld, Log, TEXT("Home shopping: trading as %s (%s), x%.2f buying, x%.2f selling, delivered to %s"), *Faction.ToString(), *Name, Deal->BuyMult, Deal->SellMult, *Deal->DeliverTo.ToString());
		SendExternalEvent(TEXT("CHS_SHOPPING_BARTER"), {});
	};
	V.RegisterNative(Chs, TEXT("prebuildBarterMenu"), [this, S, Trade](FNativeCall& C)
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		const FFormKey Faction = Data && C.Args.Num() ? Data->GetLoadOrder().FromRuntimeId(uint32(C.Args[0].AsInt())) : FFormKey();
		if (Faction.IsNull()) return;
		const FChsShop* Shop = S->Shops.FindByPredicate([&Faction](const FChsShop& Sh) { return Sh.Faction == Faction; });
		const int32 Mini = S->MiniFactions.IndexOfByKey(Faction);
		Trade(Faction, 1.f, false, Shop ? Shop->Name : S->MiniNames.IsValidIndex(Mini) ? S->MiniNames[Mini] : FString());
	});
	// Custom order: everything whose name has the search in it, at ten times the price.
	V.RegisterNative(Chs, TEXT("preBuildCustomOrder"), [this, Form, Trade, Invoke](FNativeCall& C)
	{
		const FString Search = C.Args.Num() ? C.Args[0].AsString().TrimStartAndEnd() : FString();
		const TSharedPtr<const FCEGameData> Data = GameData();
		if (!Data) return;
		TArray<FFormKey> Found;
		if (!Search.IsEmpty())
		{
			const uint32 Types[] = { Tag("WEAP"), Tag("AMMO"), Tag("ARMO"), Tag("ALCH"), Tag("MISC"), Tag("BOOK") };
			Data->GetDatabase().ForEachForm([&](const FFormKey& Key, const FFormDatabase::FLocation& Where)
			{
				if (Where.bDeleted || Found.Num() > 200) return;
				bool bType = false;
				for (uint32 T : Types) bType |= Where.Type == T;
				if (!bType) return;
				FRecordData R;
				FItemRecordInfo Info;
				if (!ReadRecord(Key, R) || !CEData::DecodeItem(R, Info) || Info.bNonPlayable || Info.Value <= 0) return;
				if (Data->GetDisplayName(Key).Contains(Search)) Found.Add(Key);
			});
		}
		if (Found.IsEmpty()) { Invoke(TEXT("root1.notice_noNameSearch")); return; }
		if (Found.Num() > 200) { Invoke(TEXT("root1.notice_tooManySearch")); return; }
		const FFormKey Chest = Form(Tag("REFR"), TEXT("CHS_cont_customOrderRef"));
		for (const FCEInventoryItem& Old : GetReferenceItems(Chest)) ChangeReferenceItem(Chest, Old.Item.ToKey(), -Old.Count);
		for (const FFormKey& Item : Found) ChangeReferenceItem(Chest, Item, FormType(Item) == Tag("AMMO") ? 100 : 1);
		UE_LOG(LogCEWorld, Log, TEXT("Home shopping: custom order for '%s', %d items"), *Search, Found.Num());
		Invoke(TEXT("root1.setStageVisible"), { SV::MakeBool(false) });
		Trade(Form(Tag("FACT"), TEXT("CHS_faction_customOrderFaction")), 10.f, true, FString::Printf(TEXT("\"%s\""), *Search));
	});
	// Any trade anywhere: the vendor's shop joins the network, or becomes a mini shop.
	OnBarterTraded.Add(Chs, [WeakThis, S, Build, Form, ActiveList](const FFormKey& Vendor, const FFormKey& Faction)
	{
		UCEScriptSubsystem* Me = WeakThis.Get();
		if (!Me || Faction.IsNull() || Me->ReferenceBase(Vendor) == Form(Tag("NPC_"), TEXT("CHS_npc_ShoppingSeller"))) return;
		Build();
		const FChsShop* Shop = S->Shops.FindByPredicate([&Faction](const FChsShop& Sh) { return Sh.Faction == Faction; });
		if (Shop)
		{
			Me->State->ListAdded.FindOrAdd(ActiveList()).AddUnique(Faction);
			return;
		}
		if (S->MiniFactions.Contains(Faction)) return;
		const TSharedPtr<const FCEGameData> Data = Me->GameData();
		if (!Data) return;
		const FString Name = Data->GetDisplayName(Me->ReferenceBase(Vendor));
		const FString Location = Data->GetDisplayName(Me->ReferenceLocation(Vendor));
		S->MiniFactions.Add(Faction);
		S->MiniLocations.Add(Location);
		S->MiniNames.Add(Name);
		// The quest's addMiniShop takes the faction from the hand-over list's first entry.
		TArray<FFormKey>& HandOver = Me->State->ListAdded.FindOrAdd(Form(Tag("FLST"), TEXT("CHS_forSendDataList")));
		HandOver.Reset();
		HandOver.Add(Faction);
		Me->CallGlobalFunction(ChsScript, TEXT("addMiniShop"), { SV::MakeString(Location), SV::MakeString(Name) });
		UE_LOG(LogCEWorld, Log, TEXT("Home shopping: %s (%s) is a mini shop now"), *Name, *Location);
	});

	// ---- the delivery box and the member card
	auto PaidItems = [this, Form]()
	{
		int32 N = 0;
		for (const FCEInventoryItem& Item : GetReferenceItems(Form(Tag("REFR"), TEXT("CHS_cont_paidItemContRef")))) N += FMath::Max(0, Item.Count);
		return N;
	};
	V.RegisterNative(Chs, TEXT("requestDelivery"), [PaidItems, Global, SetGlobal, Promo, Caps, Invoke](FNativeCall&)
	{
		UE_LOG(LogCEWorld, Log, TEXT("Home shopping: delivery asked for, %d items paid for (%.0f caps)"), PaidItems(), Global(TEXT("CHS_global_currentPaidCaps")));
		if (PaidItems() <= 0) { Invoke(TEXT("root1.notice_noDeliveryItem")); return; }
		const int32 Paid = FMath::RoundToInt(Global(TEXT("CHS_global_currentPaidCaps")));
		const bool bFree = Paid >= 2000 || Promo() == 5;
		if (!bFree && Caps() < 100) { Invoke(TEXT("root1.notice_notEnoughCaps")); return; }
		if (Global(TEXT("CHS_global_needNoticeFirstBuy")) > 0.5f)
		{
			SetGlobal(TEXT("CHS_global_needNoticeFirstBuy"), 0.f);
			Invoke(TEXT("root1.showFirstBuyConfirmBox"), { SV::MakeInt(Paid) });
		}
		else Invoke(TEXT("root1.showBuyConfirmBox"), { SV::MakeInt(Paid) });
	});
	// What the delivery box's contents sell for.
	auto SellValue = [this, S, Promo]()
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		if (!Data || S->Box.IsNull()) return 0;
		double Total = 0;
		for (const FCEInventoryItem& Item : GetReferenceItems(S->Box))
		{
			FRecordData R;
			FItemRecordInfo Info;
			const FFormKey Key = Item.Item.ToKey();
			if (Item.Count <= 0 || Key == FFormKey(FName(TEXT("Fallout4.esm")), 0x00000F) || !ReadRecord(Key, R) || !CEData::DecodeItem(R, Info)) continue;
			Total += double(Info.Value) * Item.Count;
		}
		return int32(FMath::Min(Total * 0.8 * (Promo() == 3 ? 1.1 : 1.0), 1.0e9));
	};
	V.RegisterNative(Chs, TEXT("getSellItemValue"), [SellValue](FNativeCall& C) { C.Result = SV::MakeInt(SellValue()); });
	V.RegisterNative(Chs, TEXT("requestSellItem"), [SellValue, Invoke](FNativeCall&)
	{
		const int32 Worth = SellValue();
		if (Worth <= 0) Invoke(TEXT("root1.notice_noSellItem"));
		else Invoke(TEXT("root1.showSellConfirmBox"), { SV::MakeInt(Worth) });
	});
	V.RegisterNative(Chs, TEXT("requestSellCreditCard"), [this, Form, Promo, Invoke](FNativeCall&)
	{
		const FFormKey Card = Form(Tag("MISC"), TEXT("ChargeCard"));
		const bool bCard = !Card.IsNull() && CountCharacterItem && CountCharacterItem(PlayerReference(), Card) > 0;
		if (bCard && Promo() == 99) Invoke(TEXT("root1.showSellCardConfirmBox"));
		else Invoke(TEXT("root1.notice_noCreditCard"));
	});
	V.RegisterNative(Chs, TEXT("requestClaimRewards"), [this, Global, Sound, Invoke](FNativeCall&)
	{
		if (Global(TEXT("CHS_global_miniGamePoint")) < 1.f) { Invoke(TEXT("root1.notice_noMiniGamePoint")); return; }
		Sound(4);
		Invoke(TEXT("root1.requestCloseMenu"), { SV::MakeBool(false) });
		CallGlobalFunction(ChsScript, TEXT("processClaimRewards"), {});
	});
	// Hover text: 0 paid (waiting for delivery), 1 the delivery box's worth, 2 minigame points, 3 caps traded.
	V.RegisterNative(Chs, TEXT("requestHoverInfo"), [Global, SellValue, Invoke](FNativeCall& C)
	{
		int32 Shown = 0;
		switch (C.Args.Num() ? C.Args[0].AsInt() : -1)
		{
		case 0: Shown = FMath::RoundToInt(Global(TEXT("CHS_global_currentPaidCaps"))); break;
		case 1: Shown = SellValue(); break;
		case 2: Shown = FMath::RoundToInt(Global(TEXT("CHS_global_miniGamePoint"))); break;
		case 3: Shown = FMath::RoundToInt(Global(TEXT("CHS_global_allBuyCaps")) + Global(TEXT("CHS_global_allSellCaps"))); break;
		default: return;
		}
		Invoke(TEXT("root1.showHoverInfo"), { SV::MakeString(LexToString(Shown)) });
	});
	// The main screen's banners: 5 points once a day each (three times that on banner day).
	V.RegisterNative(Chs, TEXT("clickBanner"), [Global, SetGlobal, Promo, Sound, Invoke](FNativeCall& C)
	{
		const int32 Banner = C.Args.Num() ? C.Args[0].AsInt() : 0;
		if (Banner != 1 && Banner != 2) return;
		const TCHAR* Flag = Banner == 1 ? TEXT("CHS_global_canBannerReward01") : TEXT("CHS_global_canBannerReward02");
		if (Global(Flag) < 0.5f) return;
		SetGlobal(Flag, 0.f);
		const int32 Points = Promo() == 0 ? 15 : 5;
		SetGlobal(TEXT("CHS_global_miniGamePoint"), Global(TEXT("CHS_global_miniGamePoint")) + float(Points));
		Sound(4);
		Invoke(TEXT("root1.createFloatingTextonCursor"), { SV::MakeString(FString::Printf(TEXT("+%d"), Points)) });
	});
	V.RegisterNative(Chs, TEXT("addedMiniGamePoint"), [Global, SetGlobal, Promo](FNativeCall& C)
	{
		const int32 Points = (C.Args.Num() ? C.Args[0].AsInt() : 0) * (Promo() == 1 ? 2 : 1);
		if (Points > 0) SetGlobal(TEXT("CHS_global_miniGamePoint"), Global(TEXT("CHS_global_miniGamePoint")) + float(Points));
	});

	// ---- Othello (Nanako): the board after each move; its legal moves; the computer's move
	const TCHAR* OthelloPath = TEXT("root1.parentBrowser.parentPlay.othelloBoard");
	V.RegisterNative(Chs, TEXT("getOtelloGameBoard"), [S, Invoke, OthelloPath](FNativeCall& C)
	{
		S->Board = ParseBoard(C.Args.Num() ? C.Args[0].AsString() : FString());
		S->Turn = C.Args.Num() > 1 && C.Args[1].AsInt() == 2 ? 2 : 1;
		S->Moves = OthelloMoves(S->Board, S->Turn);
		UE_LOG(LogCEWorld, Verbose, TEXT("Home shopping: Othello board %s, %d to move, %d moves"), C.Args.Num() ? *C.Args[0].AsString() : TEXT(""), S->Turn, S->Moves.Num());
		TArray<SV> Cells;
		for (int32 i = 0; i < 64; ++i) Cells.Add(SV::MakeInt(S->Moves.Contains(i) ? 3 : S->Board[i]));
		Invoke(*FString::Printf(TEXT("%s.updateGameBoard"), OthelloPath), MoveTemp(Cells));
	});
	V.RegisterNative(Chs, TEXT("getOtelloCanLocations"), [S, Invoke, OthelloPath](FNativeCall&)
	{
		TArray<SV> Cells;
		for (int32 Move : S->Moves) Cells.Add(SV::MakeInt(Move));
		Invoke(*FString::Printf(TEXT("%s.processGameBoard"), OthelloPath), MoveTemp(Cells));
	});
	V.RegisterNative(Chs, TEXT("getOthelloComputerLocation"), [Invoke, OthelloPath](FNativeCall& C)
	{
		const FBoard Board = ParseBoard(C.Args.Num() ? C.Args[0].AsString() : FString());
		const int32 Depth = C.Args.Num() > 1 ? FMath::Clamp(C.Args[1].AsInt(), 0, 6) : 3;
		// The computer plays 2 (the menu's player colour is 1); it may open the game, before any board update.
		const int32 Color = 2;
		const TArray<int32> Moves = OthelloMoves(Board, Color);
		if (Moves.IsEmpty()) return;
		int32 Best = Moves[FMath::RandRange(0, Moves.Num() - 1)];
		if (Depth > 0)
		{
			int32 BestScore = TNumericLimits<int32>::Lowest();
			for (int32 Move : Moves)
			{
				const int32 Score = OthelloSearch(OthelloPlay(Board, Move, Color), Color, 3 - Color, Depth - 1, TNumericLimits<int32>::Lowest(), TNumericLimits<int32>::Max());
				if (Score > BestScore || (Score == BestScore && FMath::RandBool())) { BestScore = Score; Best = Move; }
			}
		}
		UE_LOG(LogCEWorld, Verbose, TEXT("Home shopping: Othello computer (%d, depth %d) plays %d"), Color, Depth, Best);
		Invoke(*FString::Printf(TEXT("%s.waitingCpuTurn"), OthelloPath), { SV::MakeInt(Best) });
	});
}
