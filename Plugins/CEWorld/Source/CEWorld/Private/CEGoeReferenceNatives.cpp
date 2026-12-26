// SPDX-License-Identifier: MIT
// Garden of Eden's reference functions, from its published declarations: model nodes (rest pose, as PCL's NetImmerse
// gives them), bounds, load doors (laid over the reference's XTEL, so travel follows edits), enable parents, aliases,
// scripts, keywords, workshop helpers and searches near a reference.
// - Node edits (SetNthNode*), collision, LOD and visibility switches are kept and given back; the drawn model doesn't
//   follow them.
#include "CEScriptState.h"
#include "CEWorld/CECoordinates.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEQuests.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldLog.h"
#include "CEData/NifFile.h"
#include "CEData/QuestRecords.h"
#include "CEData/RecordData.h"
#include "CEScript/ScriptVM.h"

using namespace CEScript;
using CEScriptDetail::Tag;

namespace
{
	using SV = FScriptValue;
	using EType = FScriptValue::EType;

	SV GoeRefArray(FName Type, TArray<SV> Items)
	{
		TSharedPtr<CEScript::FScriptArray> A = MakeShared<CEScript::FScriptArray>();
		A->ElementType = Type;
		A->Items = MoveTemp(Items);
		if (A->Items.Num() > 128) A->Items.SetNum(128);
		return SV::MakeArray(A);
	}
	SV GoeRefFloats(TConstArrayView<float> In)
	{
		TArray<SV> Out;
		for (float F : In) Out.Add(SV::MakeFloat(F));
		return GoeRefArray(TEXT("Float"), MoveTemp(Out));
	}
}

void UCEScriptSubsystem::RegisterGoeReferenceNatives()
{
	FScriptVM& V = *VM;
	auto Reg = [&V](const TCHAR* Name, FNativeFunction Fn)
	{
		for (const TCHAR* Script : { TEXT("GardenOfEden"), TEXT("GardenOfEden2"), TEXT("GardenOfEden3") }) V.RegisterNative(Script, Name, Fn);
	};
	auto Int = [](const FNativeCall& C, int32 i, int32 Default = 0) { return C.Args.IsValidIndex(i) ? C.Args[i].AsInt() : Default; };
	auto Float = [](const FNativeCall& C, int32 i, float Default = 0.f) { return C.Args.IsValidIndex(i) ? C.Args[i].AsFloat() : Default; };
	auto Bool = [](const FNativeCall& C, int32 i, bool Default = false) { return C.Args.IsValidIndex(i) ? C.Args[i].AsBool() : Default; };
	auto Str = [](const FNativeCall& C, int32 i) { return C.Args.IsValidIndex(i) ? C.Args[i].AsString() : FString(); };
	auto Arg = [](const FNativeCall& C, int32 i) { return C.Args.IsValidIndex(i) ? C.Args[i] : SV(); };
	auto Items = [](const FNativeCall& C, int32 i) -> TArray<SV> { if (C.Args.IsValidIndex(i) && C.Args[i].Type == EType::Array && C.Args[i].Array) return C.Args[i].Array->Items; return {}; };
	auto Forms = [this](const TArray<FFormKey>& In, FName Type) { TArray<SV> Out; for (const FFormKey& K : In) Out.Add(FormValue(K, Type)); return GoeRefArray(Type, MoveTemp(Out)); };
	auto Call = [this](const TCHAR* Class, const TCHAR* Function, const SV& Self, TArray<SV> Args = {}) { return CallNativeOn(Class, Function, Self, MoveTemp(Args)); };
	auto Ref = [this](const FFormKey& K) { return FormValue(K, TEXT("ObjectReference")); };
	auto BaseOf = [this](const FFormKey& R) { return IsPlayerReference(R) ? FFormKey(TEXT("Fallout4.esm"), 0x7) : ReferenceBase(R); };
	auto Where = [this](const FFormKey& R, FVector3f& Out) { FPlacement P; if (!LocateReference(R, P)) return false; Out = P.Position; return true; };
	auto Vec = [Items](const FNativeCall& C, int32 i) { const TArray<SV> A = Items(C, i); return FVector3f(A.IsValidIndex(0) ? A[0].AsFloat() : 0.f, A.IsValidIndex(1) ? A[1].AsFloat() : 0.f, A.IsValidIndex(2) ? A[2].AsFloat() : 0.f); };

	// ---------------------------------------------------------------- Place and size
	Reg(TEXT("GetPosition"), [this, Where](FNativeCall& C) { FVector3f P; C.Result = Where(ArgForm(C, 0), P) ? GoeRefFloats({ P.X, P.Y, P.Z }) : GoeRefFloats({}); });
	Reg(TEXT("GetAerialDistance"), [this, Where](FNativeCall& C) { FVector3f A, B; C.Result = SV::MakeFloat(Where(ArgForm(C, 0), A) && Where(ArgForm(C, 1), B) ? FVector3f::Dist(A, B) : -1.f); });
	auto Space = [this](const FFormKey& R)
	{
		const FFormKey Cell = CurrentCellOf(R);
		const TSharedPtr<const FCEGameData> D = GameData();
		const FFormKey W = D && !Cell.IsNull() ? D->GetDatabase().GetCellWorld(Cell) : FFormKey();
		return W.IsNull() ? Cell : W;
	};
	Reg(TEXT("IsInSameSpace"), [this, Space](FNativeCall& C) { const FFormKey A = Space(ArgForm(C, 0)); C.Result = SV::MakeBool(!A.IsNull() && A == Space(ArgForm(C, 1))); });
	Reg(TEXT("IsPlayerRef"), [this](FNativeCall& C) { C.Result = SV::MakeBool(IsPlayerReference(ArgForm(C, 0))); });
	// OBND: the base's bounds (x1 y1 z1 x2 y2 z2, int16), times the reference's scale.
	auto Bounds = [this, BaseOf](const FFormKey& R, int16 Out[6])
	{
		FRecordData B;
		FMemory::Memzero(Out, sizeof(int16) * 6);
		if (!ReadRecord(BaseOf(R), B)) return false;
		bool bAny = false;
		for (int32 i = 0; i < 6; ++i) bAny |= B.Read(Tag("OBND"), i * 2, Out[i]);
		return bAny;
	};
	auto Scale = [this](const FFormKey& R) { FPlacement P; return LocateReference(R, P) ? P.Scale : 1.f; };
	Reg(TEXT("GetReferenceBounds"), [this, Bounds, Scale](FNativeCall& C)
	{
		int16 B[6];
		const float S = Scale(ArgForm(C, 0));
		C.Result = Bounds(ArgForm(C, 0), B) ? GoeRefFloats({ B[0] * S, B[1] * S, B[2] * S, B[3] * S, B[4] * S, B[5] * S }) : GoeRefFloats({});
	});
	// Actors: from their eyes (eyes sit at about 93% of a standing body's height; a body is about a third as wide).
	auto ActorHeight = [this](const FFormKey& R)
	{
		if (FormType(ReferenceBase(R)) != Tag("NPC_") && !IsPlayerReference(R)) return 0.f;
		// The skeleton's highest bone in its rest pose (a head's top), else from the eyes.
		if (const TSharedPtr<const FNifMesh> M = PclModelOf(R))
		{
			float Top = 0.f;
			for (const FNifNode& N : M->Nodes) Top = FMath::Max(Top, N.World.Translation.Z);
			FPlacement P;
			if (Top > 20.f) return Top * (LocateReference(R, P) ? P.Scale : 1.f);
		}
		FVector3f Eye;
		FPlacement P;
		return ActorVector && ActorVector(R, TEXT("Eye"), Eye) && LocateReference(R, P) ? (Eye.Z - P.Position.Z) / 0.93f : 0.f;
	};
	Reg(TEXT("GetActorHeightOrRefBound"), [this, Bounds, Scale, ActorHeight](FNativeCall& C)
	{
		const float H = ActorHeight(ArgForm(C, 0));
		int16 B[6];
		C.Result = SV::MakeFloat(H > 0.f ? H : Bounds(ArgForm(C, 0), B) ? (B[5] - B[2]) * Scale(ArgForm(C, 0)) : 0.f);
	});
	Reg(TEXT("GetActorWidthOrRefDiameter"), [this, Bounds, Scale, ActorHeight](FNativeCall& C)
	{
		const float H = ActorHeight(ArgForm(C, 0));
		int16 B[6];
		C.Result = SV::MakeFloat(H > 0.f ? H / 3.f : Bounds(ArgForm(C, 0), B) ? FMath::Max(B[3] - B[0], B[4] - B[1]) * Scale(ArgForm(C, 0)) : 0.f);
	});
	Reg(TEXT("GetModelScale"), [this, Scale](FNativeCall& C) { C.Result = SV::MakeFloat(Scale(ArgForm(C, 0))); });
	Reg(TEXT("SetModelScale"), [this, Call, Arg, Float](FNativeCall& C) { Call(TEXT("ObjectReference"), TEXT("SetScale"), Arg(C, 0), { SV::MakeFloat(Float(C, 1, 1.f)) }); C.Result = SV::MakeBool(!ArgForm(C, 0).IsNull()); });
	Reg(TEXT("GetTerrainHeightAtReference"), [this, Where](FNativeCall& C) { FVector3f P; C.Result = SV::MakeFloat(Where(ArgForm(C, 0), P) && FindGround && FindGround(P) ? P.Z : 0.f); });
	Reg(TEXT("ClampToGround"), [this, Where, Call, Arg](FNativeCall& C)
	{
		FVector3f P;
		if (!Where(ArgForm(C, 0), P) || !FindGround || !FindGround(P)) return;
		Call(TEXT("ObjectReference"), TEXT("SetPosition"), Arg(C, 0), { SV::MakeFloat(P.X), SV::MakeFloat(P.Y), SV::MakeFloat(P.Z) });
	});
	Reg(TEXT("GetMovementState"), [this](FNativeCall& C) { FVector3f Vel; C.Result = SV::MakeFloat(ActorVector && ActorVector(ArgForm(C, 0), TEXT("Velocity"), Vel) ? Vel.Size() : 0.f); });
	Reg(TEXT("IsInWater"), [this](FNativeCall& C) { C.Result = SV::MakeBool(IsSwimming && IsSwimming(ArgForm(C, 0))); });
	Reg(TEXT("IsFloating"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	Reg(TEXT("IsTalking"), [this](FNativeCall& C) { C.Result = SV::MakeBool(ActorQuery && ActorQuery(ArgForm(C, 0), TEXT("Talking"), FFormKey())); });

	// ---------------------------------------------------------------- Model and nodes (rest pose)
	Reg(TEXT("GetModelName"), [this, BaseOf](FNativeCall& C)
	{
		// Actors: their race's skeleton (ANAM), as their nodes are.
		FRecordData B, Race;
		FString Model;
		if (ReadRecord(BaseOf(ArgForm(C, 0)), B)) Model = B.Type == Tag("NPC_") ? (ReadRecord(B.GetFormKey(Tag("RNAM")), Race) ? Race.GetString(Tag("ANAM")) : FString()) : B.GetString(Tag("MODL"));
		C.Result = SV::MakeString(Model);
	});
	TSharedRef<TMap<FString, FString>> NodeNames = MakeShared<TMap<FString, FString>>();
	TSharedRef<TMap<FString, FVector3f>> NodeMoves = MakeShared<TMap<FString, FVector3f>>();
	TSharedRef<TMap<FString, float>> NodeScales = MakeShared<TMap<FString, float>>();
	auto NodeKey = [](const FFormKey& R, int32 i) { return R.ToString() + FString::Printf(TEXT("#%d"), i); };
	auto Model = [this](const FFormKey& R) { return PclModelOf(R); };
	auto NameOf = [NodeNames, NodeKey](const FFormKey& R, const FNifMesh& M, int32 i) { const FString* N = NodeNames->Find(NodeKey(R, i)); return N ? *N : M.Nodes[i].Name; };
	// A node's place: in the model (parent-relative = its own frame's translation), or in the world.
	auto Local = [NodeMoves, NodeKey](const FFormKey& R, const FNifMesh& M, int32 i) { const FVector3f* P = NodeMoves->Find(NodeKey(R, i)); return P ? *P : M.Nodes[i].Local.Translation; };
	auto WorldPos = [this](const FFormKey& R, const FNifMesh& M, int32 i, FVector3f& Out)
	{
		FPlacement P;
		if (!LocateReference(R, P) || !M.Nodes.IsValidIndex(i)) return false;
		double Rot[3][3];
		CEWorld::GameRotationMatrix(P.Rotation, Rot);
		const FVector3f& T = M.Nodes[i].World.Translation;
		Out = P.Position + FVector3f(float(Rot[0][0] * T.X + Rot[0][1] * T.Y + Rot[0][2] * T.Z), float(Rot[1][0] * T.X + Rot[1][1] * T.Y + Rot[1][2] * T.Z), float(Rot[2][0] * T.X + Rot[2][1] * T.Y + Rot[2][2] * T.Z)) * P.Scale;
		return true;
	};
	Reg(TEXT("GetModelNodeCount"), [this, Model](FNativeCall& C) { const auto M = Model(ArgForm(C, 0)); C.Result = SV::MakeInt(M ? M->Nodes.Num() : 0); });
	Reg(TEXT("GetModelNodes"), [this, Model, NameOf](FNativeCall& C)
	{
		const FFormKey R = ArgForm(C, 0);
		const auto M = Model(R);
		TArray<SV> Out;
		if (M) for (int32 i = 0; i < M->Nodes.Num(); ++i) Out.Add(SV::MakeString(NameOf(R, *M, i)));
		C.Result = GoeRefArray(TEXT("String"), MoveTemp(Out));
	});
	auto Parents = [](const FNifMesh& M) { TArray<int32> Out; for (const FNifNode& N : M.Nodes) if (N.Parent != INDEX_NONE) Out.AddUnique(N.Parent); return Out; };
	Reg(TEXT("GetModelParentNodeCount"), [this, Model, Parents](FNativeCall& C) { const auto M = Model(ArgForm(C, 0)); C.Result = SV::MakeInt(M ? Parents(*M).Num() : 0); });
	Reg(TEXT("GetModelParentNodes"), [this, Model, Parents, NameOf](FNativeCall& C)
	{
		const FFormKey R = ArgForm(C, 0);
		const auto M = Model(R);
		TArray<SV> Out;
		if (M) for (int32 i : Parents(*M)) Out.Add(SV::MakeString(NameOf(R, *M, i)));
		C.Result = GoeRefArray(TEXT("String"), MoveTemp(Out));
	});
	Reg(TEXT("GetNthNodeName"), [this, Model, NameOf, Int](FNativeCall& C) { const FFormKey R = ArgForm(C, 0); const auto M = Model(R); const int32 i = Int(C, 1, -1); C.Result = SV::MakeString(M && M->Nodes.IsValidIndex(i) ? NameOf(R, *M, i) : FString()); });
	Reg(TEXT("SetNthNodeName"), [this, Model, NodeNames, NodeKey, Int, Str](FNativeCall& C) { const FFormKey R = ArgForm(C, 0); const auto M = Model(R); const int32 i = Int(C, 1, -1); const bool bOk = M && M->Nodes.IsValidIndex(i); if (bOk) NodeNames->Add(NodeKey(R, i), Str(C, 2)); C.Result = SV::MakeBool(bOk); });
	Reg(TEXT("GetNthNodeScale"), [this, Model, NodeScales, NodeKey, Int](FNativeCall& C) { const FFormKey R = ArgForm(C, 0); const auto M = Model(R); const int32 i = Int(C, 1, -1); const float* S = NodeScales->Find(NodeKey(R, i)); C.Result = SV::MakeFloat(S ? *S : M && M->Nodes.IsValidIndex(i) ? M->Nodes[i].Local.Scale : 0.f); });
	Reg(TEXT("SetNthNodeScale"), [this, Model, NodeScales, NodeKey, Int, Float](FNativeCall& C) { const FFormKey R = ArgForm(C, 0); const auto M = Model(R); const int32 i = Int(C, 1, -1); const bool bOk = M && M->Nodes.IsValidIndex(i); if (bOk) NodeScales->Add(NodeKey(R, i), Float(C, 2, 1.f)); C.Result = SV::MakeBool(bOk); });
	Reg(TEXT("GetNthNodePosition"), [this, Model, WorldPos, Int](FNativeCall& C) { const FFormKey R = ArgForm(C, 0); const auto M = Model(R); FVector3f P; C.Result = M && WorldPos(R, *M, Int(C, 1, -1), P) ? GoeRefFloats({ P.X, P.Y, P.Z }) : GoeRefFloats({}); });
	Reg(TEXT("GetNthNodeParentRelativePosition"), [this, Model, Local, Int](FNativeCall& C) { const FFormKey R = ArgForm(C, 0); const auto M = Model(R); const int32 i = Int(C, 1, -1); if (!M || !M->Nodes.IsValidIndex(i)) { C.Result = GoeRefFloats({}); return; } const FVector3f P = Local(R, *M, i); C.Result = GoeRefFloats({ P.X, P.Y, P.Z }); });
	auto SetMove = [this, Model, NodeMoves, NodeKey, Int, Vec](FNativeCall& C) { const FFormKey R = ArgForm(C, 0); const auto M = Model(R); const int32 i = Int(C, 1, -1); const bool bOk = M && M->Nodes.IsValidIndex(i); if (bOk) NodeMoves->Add(NodeKey(R, i), Vec(C, 2)); C.Result = SV::MakeBool(bOk); };
	Reg(TEXT("SetNthNodePosition"), SetMove);
	Reg(TEXT("SetNthNodeParentRelativePosition"), SetMove);
	Reg(TEXT("GetNthNodeDistanceFromNode"), [this, Model, WorldPos, Int](FNativeCall& C)
	{
		const FFormKey R = ArgForm(C, 0);
		const auto M = Model(R);
		FVector3f A, B;
		C.Result = SV::MakeFloat(M && WorldPos(R, *M, Int(C, 1, -1), A) && WorldPos(R, *M, Int(C, 2, -1), B) ? FVector3f::Dist(A, B) : -1.f);
	});
	Reg(TEXT("GetNthNodeParentRelativeDistanceFromNode"), [this, Model, Local, Int](FNativeCall& C)
	{
		const FFormKey R = ArgForm(C, 0);
		const auto M = Model(R);
		const int32 A = Int(C, 1, -1), B = Int(C, 2, -1);
		C.Result = SV::MakeFloat(M && M->Nodes.IsValidIndex(A) && M->Nodes.IsValidIndex(B) ? FVector3f::Dist(Local(R, *M, A), Local(R, *M, B)) : -1.f);
	});
	Reg(TEXT("GetNthNodeDistanceFromPosition"), [this, Model, WorldPos, Int, Vec](FNativeCall& C) { const FFormKey R = ArgForm(C, 0); const auto M = Model(R); FVector3f A; C.Result = SV::MakeFloat(M && WorldPos(R, *M, Int(C, 1, -1), A) ? FVector3f::Dist(A, Vec(C, 2)) : -1.f); });
	Reg(TEXT("GetNthNodeDistanceFromParentRelativePosition"), [this, Model, Local, Int, Vec](FNativeCall& C) { const FFormKey R = ArgForm(C, 0); const auto M = Model(R); const int32 i = Int(C, 1, -1); C.Result = SV::MakeFloat(M && M->Nodes.IsValidIndex(i) ? FVector3f::Dist(Local(R, *M, i), Vec(C, 2)) : -1.f); });
	Reg(TEXT("GetNthNodeDistanceFromReference"), [this, Model, WorldPos, Where, Int](FNativeCall& C)
	{
		const FFormKey A = ArgForm(C, 0), B = ArgForm(C, 2);
		const auto MA = Model(A);
		FVector3f PA, PB;
		bool bOk = MA && WorldPos(A, *MA, Int(C, 1, -1), PA);
		const int32 j = Int(C, 3, -1);
		if (bOk) { const auto MB = Model(B); bOk = j >= 0 && MB ? WorldPos(B, *MB, j, PB) : Where(B, PB); }
		C.Result = SV::MakeFloat(bOk ? FVector3f::Dist(PA, PB) : -1.f);
	});
	auto Closest = [](int32 N, TFunctionRef<bool(int32, float&)> Distance)
	{
		int32 Best = -1;
		float BestD = TNumericLimits<float>::Max();
		for (int32 i = 0; i < N; ++i) { float D; if (Distance(i, D) && D < BestD) { BestD = D; Best = i; } }
		return Best;
	};
	Reg(TEXT("GetClosestNodeToPosition"), [this, Model, WorldPos, Vec, Closest](FNativeCall& C)
	{
		const FFormKey R = ArgForm(C, 0);
		const auto M = Model(R);
		const FVector3f T = Vec(C, 1);
		C.Result = SV::MakeInt(M ? Closest(M->Nodes.Num(), [&](int32 i, float& D) { FVector3f P; if (!WorldPos(R, *M, i, P)) return false; D = FVector3f::Dist(P, T); return true; }) : -1);
	});
	Reg(TEXT("GetClosestNodeToParentRelativePosition"), [this, Model, Local, Vec, Closest](FNativeCall& C)
	{
		const FFormKey R = ArgForm(C, 0);
		const auto M = Model(R);
		const FVector3f T = Vec(C, 1);
		C.Result = SV::MakeInt(M ? Closest(M->Nodes.Num(), [&](int32 i, float& D) { D = FVector3f::Dist(Local(R, *M, i), T); return true; }) : -1);
	});
	Reg(TEXT("GetClosestNodeToReference"), [this, Model, WorldPos, Where, Closest](FNativeCall& C)
	{
		const FFormKey R = ArgForm(C, 0);
		const auto M = Model(R);
		FVector3f T;
		C.Result = SV::MakeInt(M && Where(ArgForm(C, 1), T) ? Closest(M->Nodes.Num(), [&](int32 i, float& D) { FVector3f P; if (!WorldPos(R, *M, i, P)) return false; D = FVector3f::Dist(P, T); return true; }) : -1);
	});

	// ---------------------------------------------------------------- Load doors (XTEL: door, position, rotation, flags, transition interior)
	auto DoorData = [this](const FFormKey& Door, FFormKey& To, float Pos[6], FFormKey& Transition)
	{
		FRecordData R;
		To = Transition = FFormKey();
		FMemory::Memzero(Pos, sizeof(float) * 6);
		if (!ReadRecord(Door, R) || !R.Has(Tag("XTEL"))) return false;
		uint32 Id = 0, TId = 0;
		R.Read(Tag("XTEL"), 0, Id);
		for (int32 i = 0; i < 6; ++i) R.Read(Tag("XTEL"), 4 + i * 4, Pos[i]);
		if (R.Read(Tag("XTEL"), 32, TId) && TId) Transition = R.ResolveFormId(TId);
		if (Id) To = R.ResolveFormId(Id);
		return true;
	};
	Reg(TEXT("GetLoadDoorData"), [this, DoorData](FNativeCall& C)
	{
		SV S = VM->NewStruct(TEXT("GardenOfEden3#LoadDoorData"));
		FFormKey To, Transition;
		float P[6];
		if (DoorData(ArgForm(C, 0), To, P, Transition))
		{
			auto Set = [&S](const TCHAR* Member, SV V) { if (SV* M = FScriptVM::StructMember(S, Member)) *M = MoveTemp(V); };
			Set(TEXT("destinationdoor"), FormValue(To, TEXT("ObjectReference")));
			const TCHAR* Names[6] = { TEXT("posx"), TEXT("posy"), TEXT("posz"), TEXT("rotx"), TEXT("roty"), TEXT("rotz") };
			for (int32 i = 0; i < 6; ++i) Set(Names[i], SV::MakeFloat(i < 3 ? P[i] : FMath::RadiansToDegrees(P[i])));
			Set(TEXT("transitioninterior"), FormValue(Transition, TEXT("Cell")));
		}
		C.Result = S;
	});
	// Edits go over the door's own XTEL (only doors that have one), so going through follows them.
	auto EditXtel = [this](const FFormKey& Door, int32 Offset, TConstArrayView<uint8> Bytes)
	{
		FRecordData R;
		const TSharedPtr<const FCEGameData> Data = GameData();
		if (!Data || !ReadRecord(Door, R) || R.Get(Tag("XTEL")).Num() < Offset + Bytes.Num()) return false;
		Data->GetFieldEdits().Set(Door, Tag("XTEL"), Offset, Bytes);
		RecordCache.Remove(Door);
		return true;
	};
	auto FileId = [this](const FFormKey& Door, const FFormKey& Form)
	{
		// The form as the door's record numbers it (a master index, or its own file).
		FRecordData R;
		if (Form.IsNull() || !ReadRecord(Door, R)) return uint32(0);
		int32 Index = R.Masters.IndexOfByKey(Form.Plugin);
		if (Index == INDEX_NONE && Form.Plugin == R.Plugin) Index = R.Masters.Num();
		return Index == INDEX_NONE ? uint32(0) : (uint32(Index) << 24) | (Form.LocalId & 0xFFFFFF);
	};
	Reg(TEXT("SetDestinationDoor"), [this, EditXtel, FileId](FNativeCall& C)
	{
		const FFormKey Door = ArgForm(C, 0);
		const uint32 Id = FileId(Door, ArgForm(C, 1));
		C.Result = SV::MakeBool(Id && EditXtel(Door, 0, TConstArrayView<uint8>(reinterpret_cast<const uint8*>(&Id), 4)));
	});
	Reg(TEXT("SetDestinationCoords"), [this, EditXtel, Float](FNativeCall& C)
	{
		float P[6];
		for (int32 i = 0; i < 6; ++i) P[i] = i < 3 ? Float(C, 1 + i) : FMath::DegreesToRadians(Float(C, 1 + i));
		C.Result = SV::MakeBool(EditXtel(ArgForm(C, 0), 4, TConstArrayView<uint8>(reinterpret_cast<const uint8*>(P), sizeof(P))));
	});
	Reg(TEXT("SetTransitionInterior"), [this, EditXtel, FileId](FNativeCall& C)
	{
		const FFormKey Door = ArgForm(C, 0);
		const uint32 Id = FileId(Door, ArgForm(C, 1));
		C.Result = SV::MakeBool(EditXtel(Door, 32, TConstArrayView<uint8>(reinterpret_cast<const uint8*>(&Id), 4)));
	});

	// ---------------------------------------------------------------- Enable parents (XESP: parent, flags)
	auto EnableParent = [this](const FFormKey& R) { FRecordData D; return ReadRecord(R, D) ? D.GetFormKey(Tag("XESP")) : FFormKey(); };
	Reg(TEXT("GetEnableParent"), [this, EnableParent](FNativeCall& C) { C.Result = FormValue(EnableParent(ArgForm(C, 0)), TEXT("ObjectReference")); });
	Reg(TEXT("HasEnableParent"), [this, EnableParent](FNativeCall& C) { C.Result = SV::MakeBool(!EnableParent(ArgForm(C, 0)).IsNull()); });
	Reg(TEXT("IsEnableParent"), [this, EnableParent](FNativeCall& C)
	{
		// Some reference in a loaded cell names it.
		const FFormKey Me = ArgForm(C, 0);
		bool bIs = false;
		if (State && !Me.IsNull()) for (const TPair<FFormKey, TArray<FFormKey>>& Cell : State->LoadedCells) { for (const FFormKey& R : Cell.Value) if (EnableParent(R) == Me) { bIs = true; break; } if (bIs) break; }
		C.Result = SV::MakeBool(bIs);
	});

	// ---------------------------------------------------------------- Aliases, scripts, keywords
	auto Held = [this](const FFormKey& R) { FCEQuests* Q = GetQuests(); return Q && !R.IsNull() ? Q->AliasesHolding(R) : TArray<TPair<FFormKey, int32>>(); };
	Reg(TEXT("GetAliases"), [this, Held](FNativeCall& C)
	{
		TArray<SV> Out;
		for (const TPair<FFormKey, int32>& A : Held(ArgForm(C, 0)))
		{
			const TSharedRef<FScriptGameObject> O = AliasObject(A.Key, A.Value);
			const TSharedPtr<FScriptInstance> I = O->Scripts.Num() ? O->Scripts[0] : VM->InstanceAs(O, TEXT("Alias"));
			if (I) Out.Add(SV::MakeObject(I));
		}
		C.Result = GoeRefArray(TEXT("Alias"), MoveTemp(Out));
	});
	Reg(TEXT("GetAliasHolderQuests"), [this, Held, Forms](FNativeCall& C)
	{
		TArray<FFormKey> Out;
		for (const TPair<FFormKey, int32>& A : Held(ArgForm(C, 0))) Out.AddUnique(A.Key);
		C.Result = Forms(Out, TEXT("Quest"));
	});
	Reg(TEXT("HasAliasKeyword"), [this](FNativeCall& C) { C.Result = SV::MakeBool(AliasGivesKeyword(ArgForm(C, 0), ArgForm(C, 1))); });
	Reg(TEXT("GetKeywords"), [this, Forms](FNativeCall& C) { C.Result = Forms(GetScriptKeywords(ArgForm(C, 0)), TEXT("Keyword")); });
	Reg(TEXT("HasKeywordInArray"), [this, Items, Bool](FNativeCall& C)
	{
		const FFormKey R = ArgForm(C, 0);
		const bool bAll = Bool(C, 2);
		int32 Have = 0, Want = 0;
		for (const SV& K : Items(C, 1)) if (K.Type == EType::Object) { ++Want; Have += ReferenceHasKeyword(R, FormOf(K.Object)); }
		C.Result = SV::MakeBool(Want > 0 && (bAll ? Have == Want : Have > 0));
	});
	auto ScriptNames = [](const SV& Object)
	{
		TArray<FName> Out;
		if (Object.Type != EType::Object || !Object.Object) return Out;
		if (const TSharedPtr<FScriptGameObject> O = Object.Object->Owner.Pin())
		{
			for (const TSharedPtr<FScriptInstance>& S : O->Scripts) if (S && S->Class) for (const FScriptClass* K = S->Class; K; K = K->Parent) Out.AddUnique(K->Name);
		}
		return Out;
	};
	auto HasScripts = [this, Items, ScriptNames, Ref](bool bAll)
	{
		return [this, Items, ScriptNames, Ref, bAll](FNativeCall& C)
		{
			const TArray<FName> Have = ScriptNames(Ref(ArgForm(C, 0)));
			int32 N = 0, Want = 0;
			for (const SV& S : Items(C, 1)) { ++Want; N += Have.ContainsByPredicate([&](const FName& H) { return H.ToString().Equals(S.AsString(), ESearchCase::IgnoreCase); }); }
			C.Result = SV::MakeBool(Want > 0 && (bAll ? N == Want : N > 0));
		};
	};
	Reg(TEXT("HasAnyVMScript"), HasScripts(false));
	Reg(TEXT("HasAllVMScripts"), HasScripts(true));
	Reg(TEXT("GetReferenceMods"), [this, Call, Arg](FNativeCall& C) { C.Result = Call(TEXT("ObjectReference"), TEXT("GetAllMods"), Arg(C, 0)); });
	Reg(TEXT("GetReferenceName"), [this, Call, Arg](FNativeCall& C) { C.Result = Call(TEXT("ObjectReference"), TEXT("GetDisplayName"), Arg(C, 0)); });
	Reg(TEXT("SetDisplayName"), [this, Call, Arg, Str](FNativeCall& C) { C.Result = Call(TEXT("LL_FourPlay"), TEXT("ObjectReferenceSetSimpleDisplayName"), SV(), { Arg(C, 0), SV::MakeString(Str(C, 1)) }); if (C.Result.Type == EType::None) C.Result = SV::MakeBool(true); });
	Reg(TEXT("GetRefLinkedToMe"), [this, Call, Ref](FNativeCall& C)
	{
		const FFormKey Me = ArgForm(C, 0);
		const SV K = C.Args.IsValidIndex(1) ? C.Args[1] : SV();
		FFormKey Found;
		if (State && !Me.IsNull())
		{
			for (const TPair<FFormKey, TArray<FFormKey>>& Cell : State->LoadedCells)
			{
				for (const FFormKey& R : Cell.Value)
				{
					const SV L = Call(TEXT("ObjectReference"), TEXT("GetLinkedRef"), Ref(R), { K });
					if (L.Type == EType::Object && FormOf(L.Object) == Me) { Found = R; break; }
				}
				if (!Found.IsNull()) break;
			}
		}
		C.Result = Ref(Found);
	});
	Reg(TEXT("GetObjectNativeHandle"), [this](FNativeCall& C) { C.Result = SV::MakeInt(C.Args.Num() ? FullFormIdOf(C.Args[0]) : 0); });
	Reg(TEXT("GetObjectRefByHandle"), [this, Int](FNativeCall& C) { C.Result = FormValueOfFullId(uint32(Int(C, 0)), TEXT("ObjectReference")); });
	Reg(TEXT("IsTemporaryReference"), [this](FNativeCall& C) { const FFormKey R = ArgForm(C, 0); C.Result = SV::MakeBool(State && State->Created.Contains(R)); });
	Reg(TEXT("IsAshPile"), [this, BaseOf](FNativeCall& C) { FRecordData B; const FString E = ReadRecord(BaseOf(ArgForm(C, 0)), B) ? B.GetString(Tag("EDID")) : FString(); C.Result = SV::MakeBool(E.Contains(TEXT("AshPile")) || E.Contains(TEXT("GooPile"))); });
	Reg(TEXT("IsHarvested"), [this](FNativeCall& C) { C.Result = SV::MakeBool(State && State->RefFlags.FindRef(FName(TEXT("Harvested"))).Contains(ArgForm(C, 0))); });
	Reg(TEXT("IsCrimeToActivate"), [this, Call, Arg](FNativeCall& C)
	{
		// Owned by someone other than the player (an NPC, or a faction the player isn't in).
		const SV Owner = Call(TEXT("ObjectReference"), TEXT("GetActorOwner"), Arg(C, 0));
		const SV Faction = Call(TEXT("ObjectReference"), TEXT("GetFactionOwner"), Arg(C, 0));
		const FFormKey PlayerBase(TEXT("Fallout4.esm"), 0x7);
		bool bCrime = Owner.Type == EType::Object && FormOf(Owner.Object) != PlayerBase;
		if (!bCrime && Faction.Type == EType::Object) bCrime = !Call(TEXT("Actor"), TEXT("IsInFaction"), FormValue(PlayerReference(), TEXT("Actor")), { Faction }).AsBool();
		C.Result = SV::MakeBool(bCrime);
	});
	Reg(TEXT("HasAnimGraphManager"), [this, BaseOf](FNativeCall& C) { const uint32 T = FormType(BaseOf(ArgForm(C, 0))); C.Result = SV::MakeBool(T == Tag("NPC_") || T == Tag("DOOR") || T == Tag("FURN")); });
	Reg(TEXT("SendAnimationEvent"), [this, Call, Arg, Str](FNativeCall& C) { Call(TEXT("Debug"), TEXT("SendAnimationEvent"), SV(), { Arg(C, 0), SV::MakeString(Str(C, 1)) }); C.Result = SV::MakeBool(!ArgForm(C, 0).IsNull()); });
	Reg(TEXT("UpdateAnimation"), [](FNativeCall& C) { C.Result = SV::MakeBool(true); });
	Reg(TEXT("DeleteNoCleanup"), [this, Call, Arg](FNativeCall& C) { Call(TEXT("ObjectReference"), TEXT("Delete"), Arg(C, 0)); });
	Reg(TEXT("MarkForForcedDeletion"), [this, Call, Arg](FNativeCall& C) { Call(TEXT("ObjectReference"), TEXT("Delete"), Arg(C, 0)); });
	Reg(TEXT("RemoveAllObjectsWorn"), [this, Call, Arg](FNativeCall& C) { Call(TEXT("Actor"), TEXT("UnequipAll"), Arg(C, 0)); });

	// ---------------------------------------------------------------- Switches kept for the session
	TSharedRef<TMap<FString, TSet<FFormKey>>> Switches = MakeShared<TMap<FString, TSet<FFormKey>>>();
	auto Switch = [this, Switches, Bool](const TCHAR* Name, int32 Arg, bool bDefault)
	{
		const FString N = Name;
		return [this, Switches, Bool, N, Arg, bDefault](FNativeCall& C)
		{
			const FFormKey R = ArgForm(C, 0);
			if (R.IsNull()) { C.Result = SV::MakeBool(false); return; }
			if (Bool(C, Arg, bDefault)) Switches->FindOrAdd(N).Add(R); else Switches->FindOrAdd(N).Remove(R);
			C.Result = SV::MakeBool(true);
		};
	};
	auto Is = [this, Switches](const TCHAR* Name) { const FString N = Name; return [this, Switches, N](FNativeCall& C) { const TSet<FFormKey>* S = Switches->Find(N); C.Result = SV::MakeBool(S && S->Contains(ArgForm(C, 0))); }; };
	Reg(TEXT("DisableCollision"), Switch(TEXT("NoCollision"), 1, true));
	Reg(TEXT("HasNoCollision"), Is(TEXT("NoCollision")));
	Reg(TEXT("SetFullLOD"), Switch(TEXT("FullLOD"), 1, true));
	Reg(TEXT("IsFullLOD"), Is(TEXT("FullLOD")));
	Reg(TEXT("SetModelVisible"), Switch(TEXT("Visible"), 1, true));
	Reg(TEXT("SetNoAIAcquire"), Switch(TEXT("NoAIAcquire"), 1, true));
	Reg(TEXT("SetNoRespawn"), Switch(TEXT("NoRespawn"), 1, true));
	Reg(TEXT("SetTemporaryReference"), Switch(TEXT("Temporary"), 1, true));
	Reg(TEXT("ForcePersistent"), Switch(TEXT("Persistent"), 1, true));
	Reg(TEXT("ClearActorCause"), [](FNativeCall& C) { C.Result = SV::MakeBool(true); });
	Reg(TEXT("SetKey"), [](FNativeCall&) {});
	Reg(TEXT("InitHavok"), [](FNativeCall&) {});
	Reg(TEXT("UpdateReferenceLight"), [](FNativeCall&) {});
	Reg(TEXT("SetCurrentConsoleRef"), [](FNativeCall&) {});
	Reg(TEXT("LogRefExtraDataInfo"), [](FNativeCall&) {});
	Reg(TEXT("IsReferenceCombinedGeometry"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	Reg(TEXT("GetPersistentPromoters"), [](FNativeCall& C) { C.Result = GoeRefArray(TEXT("String"), {}); });
	Reg(TEXT("RemoveAllPersistentPromoters"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	Reg(TEXT("RemovePersistentPromoter"), [](FNativeCall& C) { C.Result = SV::MakeBool(false); });
	Reg(TEXT("GetActorValueModifiers"), [](FNativeCall& C) { C.Result = GoeRefArray(TEXT("GardenOfEden3#ActorValueModifier"), {}); });
	Reg(TEXT("GetAttachToRef"), [](FNativeCall& C) { C.Result = SV(); });
	Reg(TEXT("GetTopicInfo"), [](FNativeCall& C) { C.Result = SV(); });
	Reg(TEXT("PauseCurrentDialogue"), [](FNativeCall&) {});
	Reg(TEXT("ResumeCurrentDialogue"), [](FNativeCall&) {});
	Reg(TEXT("StopCurrentDialogue"), [this](FNativeCall& C) { if (StopSpeaking) StopSpeaking(ArgForm(C, 0)); });

	// ---------------------------------------------------------------- Furniture markers
	Reg(TEXT("GetFirstUnoccupiedFurnitureMarkerIndex"), [this, Call, Arg](FNativeCall& C)
	{
		for (int32 i = 0; i < 8; ++i) if (!Call(TEXT("ObjectReference"), TEXT("IsFurnitureMarkerInUse"), Arg(C, 0), { SV::MakeInt(i), SV::MakeBool(C.Args.IsValidIndex(2) && C.Args[2].AsBool()) }).AsBool()) { C.Result = SV::MakeInt(i); return; }
		C.Result = SV::MakeInt(-1);
	});
	auto MarkerUser = [this, Call, Ref](FNativeCall& C)
	{
		// Whoever sits in it (the engine doesn't tell markers apart for this).
		const FFormKey F = ArgForm(C, 0);
		FFormKey User;
		FPlacement P;
		if (FindActorsNear && LocateReference(F, P))
		{
			for (const FFormKey& A : FindActorsNear(P.Position, 512.f, false))
			{
				const SV Sat = Call(TEXT("Actor"), TEXT("GetFurnitureReference"), FormValue(A, TEXT("Actor")));
				if (Sat.Type == EType::Object && FormOf(Sat.Object) == F) { User = A; break; }
			}
		}
		C.Result = FormValue(User, TEXT("Actor"));
	};
	Reg(TEXT("GetFurnitureMarkerUserActor"), MarkerUser);
	Reg(TEXT("GetFurnitureMarkerReserverActor"), MarkerUser);

	// ---------------------------------------------------------------- Workshops and nearby
	auto IsWorkshop = [this, BaseOf](const FFormKey& R)
	{
		const TSharedPtr<const FCEGameData> Data = GameData();
		const FFormKey K = Data ? Data->GetDatabase().FindByEditorId(Tag("KYWD"), TEXT("WorkshopKeyword")) : FFormKey();
		return !K.IsNull() && ReferenceHasKeyword(R, K);
	};
	Reg(TEXT("IsWorkshop"), [this, IsWorkshop](FNativeCall& C) { C.Result = SV::MakeBool(IsWorkshop(ArgForm(C, 0))); });
	Reg(TEXT("GetCurrentWorkshopRef"), [this, IsWorkshop, Where, Float](FNativeCall& C)
	{
		FVector3f O;
		const FFormKey Origin = ArgForm(C, 0).IsNull() ? PlayerReference() : ArgForm(C, 0);
		const float Radius = Float(C, 1, 0.f);
		FFormKey Best;
		float BestD = TNumericLimits<float>::Max();
		if (State && Where(Origin, O))
		{
			for (const TPair<FFormKey, TArray<FFormKey>>& Cell : State->LoadedCells)
			{
				for (const FFormKey& R : Cell.Value)
				{
					FVector3f P;
					if (!IsWorkshop(R) || !Where(R, P)) continue;
					const float D = FVector3f::Dist(P, O);
					if ((Radius <= 0.f || D <= Radius) && D < BestD) { BestD = D; Best = R; }
				}
			}
		}
		C.Result = FormValue(Best, TEXT("ObjectReference"));
	});
	Reg(TEXT("IsRefWithinBuildableArea"), [this, Call, Arg](FNativeCall& C)
	{
		C.Result = C.Args.IsValidIndex(1) ? Call(TEXT("ObjectReference"), TEXT("IsWithinBuildableArea"), Arg(C, 0), { C.Args[1] }) : SV::MakeBool(false);
		if (C.Result.Type == EType::None) C.Result = SV::MakeBool(false);
	});
	Reg(TEXT("IsWorkshopObjectScrappable"), [this, BaseOf](FNativeCall& C)
	{
		// Something a workshop recipe (COBJ) builds can be scrapped.
		const TSharedPtr<const FCEGameData> Data = GameData();
		C.Result = SV::MakeBool(Data && !BaseOf(ArgForm(C, 0)).IsNull() && CallNativeOn(TEXT("Lighthouse"), TEXT("GetParentCOBJs"), SV(), { FormValue(BaseOf(ArgForm(C, 0)), TEXT("Form")) }).Type == EType::Array);
	});
	Reg(TEXT("GetWorkshopPoweredObjects"), [this, Call, Arg](FNativeCall& C) { C.Result = Call(TEXT("ObjectReference"), TEXT("GetWorkshopOwnedObjects"), Arg(C, 0), { SV() }); });
	Reg(TEXT("GetWorkshopStoredForms"), [this, Forms](FNativeCall& C) { TArray<FFormKey> Out; for (const FFormKey& I : GoeItems(ArgForm(C, 0))) Out.Add(I); C.Result = Forms(Out, TEXT("Form")); });
	Reg(TEXT("GetWorkshopStoredFormsCount"), [this](FNativeCall& C) { const FFormKey W = ArgForm(C, 0); TArray<SV> Out; for (const FFormKey& I : GoeItems(W)) Out.Add(SV::MakeInt(GoeItemCount(W, I))); C.Result = GoeRefArray(TEXT("Int"), MoveTemp(Out)); });
	Reg(TEXT("ConnectSpline"), [this, Call, Arg](FNativeCall& C) { Call(TEXT("ObjectReference"), TEXT("AttachWire"), Arg(C, 0), { Arg(C, 2), Arg(C, 4) }); });
	Reg(TEXT("DisconnectSpline"), [](FNativeCall&) {});
	Reg(TEXT("GetNearbyHostiles"), [this, Where, Float, Forms](FNativeCall& C)
	{
		const FFormKey Origin = ArgForm(C, 0);
		FVector3f O;
		TArray<FFormKey> Out;
		if (FindActorsNear && ActorQuery && Where(Origin, O))
		{
			const FFormKey Me = Origin;
			for (const FFormKey& A : FindActorsNear(O, Float(C, 1, 4096.f), false)) if (A != Me && ActorQuery(A, TEXT("Hostile"), Me.IsNull() ? PlayerReference() : Me)) Out.Add(A);
		}
		C.Result = Forms(Out, TEXT("Actor"));
	});
}
