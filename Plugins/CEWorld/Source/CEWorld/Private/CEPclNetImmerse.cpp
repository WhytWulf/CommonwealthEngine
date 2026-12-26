// SPDX-License-Identifier: MIT
// Papyrus Common Library's System:NetImmerse: a reference's model nodes, their transforms and their extra data, from
// the library's published declarations. Answered from the model file (the base's MODL; an actor's race skeleton):
// - Nodes are the NIF's nodes (bones in a skeleton); children are the named node children, the root's name is "".
// - Local transforms are the node's in its parent; world ones the node's in mesh space placed by the reference. Both
//   are the model's rest pose (a skeleton's bind pose), not the animated one.
//   Rotation rows (Row0-2, W 0) turn a vector v as R v; Row3 is zero.
// - Extra data: NiBoolean/Integer/Float/String(s)/Integers/Floats ExtraData and BSXFlags (an Int). Values a script sets
//   are kept for the reference (in the save) and read back before the file's.
// - Transforms aren't set: the drawn model isn't moved node by node here (logged once; returns False).
// - abFirstPerson is ignored: there is one model per reference.
#include "CEScriptState.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CECoordinates.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldLog.h"
#include "CEData/NifFile.h"
#include "CEData/RecordData.h"
#include "CEData/RenderRecords.h"
#include "CEScript/ScriptVM.h"

using namespace CEScript;
using CEScriptDetail::Tag;

namespace
{
	using SV = FScriptValue;
	using EType = FScriptValue::EType;

	TSharedPtr<CEScript::FScriptArray> PclNiArray(FName Type)
	{
		TSharedPtr<CEScript::FScriptArray> A = MakeShared<CEScript::FScriptArray>();
		A->ElementType = Type;
		return A;
	}
	/** Kept text of a set extra data value: "<kind>|v1|v2..." (kinds as FNifNode::FExtraData). */
	FString PclNiExtraKey(const FFormKey& Ref, const FString& Node, const FString& Name)
	{
		return FString::Printf(TEXT("PCL.NiExtra %s|%s|%s"), *Ref.ToString(), *Node.ToLower(), *Name.ToLower());
	}
}

TSharedPtr<const FNifMesh> UCEScriptSubsystem::PclModelOf(const FFormKey& Reference)
{
	const TSharedPtr<const FCEGameData> Data = GameData();
	if (!Data || Reference.IsNull()) return nullptr;
	FFormKey Base = IsPlayerReference(Reference) ? FFormKey(TEXT("Fallout4.esm"), 0x7) : ReferenceBase(Reference);
	FRecordData R;
	if (Base.IsNull() || !ReadRecord(Base, R)) return nullptr;
	FString Model;
	if (R.Type == Tag("NPC_"))
	{
		// An actor's nodes are its skeleton's (its race's ANAM, the male one first).
		FRecordData Race;
		const FFormKey RaceKey = R.GetFormKey(Tag("RNAM"));
		if (!RaceKey.IsNull() && ReadRecord(RaceKey, Race)) Model = Race.GetString(Tag("ANAM"));
	}
	else
	{
		Model = R.GetString(Tag("MODL"));
	}
	if (Model.IsEmpty()) return nullptr;
	const FString Path = CEData::MeshDataPath(Model);
	if (const TSharedPtr<const FNifMesh>* Found = PclModels.Find(Path)) return *Found;
	if (PclModels.Num() >= 64) PclModels.Reset();
	TSharedPtr<FNifMesh> Nif = MakeShared<FNifMesh>();
	TArray64<uint8> Bytes;
	FString Error;
	if (!Data->GetVfs().ReadFile(Path, Bytes, Error) || !CEData::ReadNif(Bytes, *Nif, Error, R.Type == Tag("NPC_"))) Nif.Reset();
	PclModels.Add(Path, Nif);
	return Nif;
}

void UCEScriptSubsystem::RegisterPclNetImmerseNatives()
{
	FScriptVM& V = *VM;
	const FName Ni(TEXT("System:NetImmerse"));
	auto Str = [](const FNativeCall& C, int32 i) { return C.Args.IsValidIndex(i) ? C.Args[i].AsString() : FString(); };
	auto FindNode = [](const FNifMesh& M, const FString& Name) -> const FNifNode*
	{
		return M.Nodes.FindByPredicate([&](const FNifNode& N) { return N.Name.Equals(Name, ESearchCase::IgnoreCase); });
	};
	auto Set = [](SV& S, const TCHAR* Member, SV Value) { if (SV* M = FScriptVM::StructMember(S, Member)) *M = MoveTemp(Value); };
	auto Vector3 = [this, Set](const FVector3f& P) { SV S = VM->NewStruct(TEXT("System:Vectors#Vector3")); Set(S, TEXT("X"), SV::MakeFloat(P.X)); Set(S, TEXT("Y"), SV::MakeFloat(P.Y)); Set(S, TEXT("Z"), SV::MakeFloat(P.Z)); return S; };
	auto Transform = [this, Set, Vector3](const double M[3][3], const FVector3f& Position, float Scale)
	{
		SV T = VM->NewStruct(TEXT("System:NetImmerse#NiTransform"));
		SV Rot = VM->NewStruct(TEXT("System:NetImmerse#NiMatrix3x4"));
		for (int32 r = 0; r < 4; ++r)
		{
			SV Row = VM->NewStruct(TEXT("System:Vectors#Vector4"));
			Set(Row, TEXT("X"), SV::MakeFloat(r < 3 ? float(M[r][0]) : 0.f));
			Set(Row, TEXT("Y"), SV::MakeFloat(r < 3 ? float(M[r][1]) : 0.f));
			Set(Row, TEXT("Z"), SV::MakeFloat(r < 3 ? float(M[r][2]) : 0.f));
			Set(Row, TEXT("W"), SV::MakeFloat(0.f));
			Set(Rot, *FString::Printf(TEXT("Row%d"), r), Row);
		}
		Set(T, TEXT("Rotation"), Rot);
		Set(T, TEXT("Scale"), SV::MakeFloat(Scale));
		Set(T, TEXT("Position"), Vector3(Position));
		return T;
	};
	auto QuatMatrix = [](const FQuat4f& Q, double Out[3][3])
	{
		const FMatrix44f M = FRotationMatrix44f::Make(Q);
		// (Unreal's matrices turn row vectors: v' = v M, so R = M transposed.)
		for (int32 r = 0; r < 3; ++r) for (int32 c = 0; c < 3; ++c) Out[r][c] = M.M[c][r];
	};
	// The node's transform in the world: the reference's placement after the node's own in mesh space.
	auto WorldOf = [this, QuatMatrix](const FFormKey& Ref, const FNifNode& N, double Out[3][3], FVector3f& Position, float& Scale)
	{
		FPlacement P;
		if (!LocateReference(Ref, P)) return false;
		double RefM[3][3], NodeM[3][3];
		CEWorld::GameRotationMatrix(P.Rotation, RefM);
		QuatMatrix(N.World.Rotation, NodeM);
		for (int32 r = 0; r < 3; ++r) for (int32 c = 0; c < 3; ++c) Out[r][c] = RefM[r][0] * NodeM[0][c] + RefM[r][1] * NodeM[1][c] + RefM[r][2] * NodeM[2][c];
		const FVector3f& T = N.World.Translation;
		Position = P.Position + FVector3f(float(RefM[0][0] * T.X + RefM[0][1] * T.Y + RefM[0][2] * T.Z), float(RefM[1][0] * T.X + RefM[1][1] * T.Y + RefM[1][2] * T.Z), float(RefM[2][0] * T.X + RefM[2][1] * T.Y + RefM[2][2] * T.Z)) * P.Scale;
		Scale = P.Scale * N.World.Scale;
		return true;
	};

	V.RegisterNative(Ni, TEXT("ContainsNode"), [this, Str, FindNode](FNativeCall& C) { const TSharedPtr<const FNifMesh> M = PclModelOf(ArgForm(C, 0)); C.Result = SV::MakeBool(M && FindNode(*M, Str(C, 1))); });
	auto Names = [](const TArray<FString>& In) { TSharedPtr<CEScript::FScriptArray> A = PclNiArray(TEXT("String")); for (const FString& S : In) if (A->Items.Num() < 128) A->Items.Add(SV::MakeString(S)); return SV::MakeArray(A); };
	auto ChildrenOf = [](const FNifMesh& M, int32 Parent)
	{
		TArray<FString> Out;
		for (const FNifNode& N : M.Nodes) if (N.Parent == Parent && !N.Name.IsEmpty()) Out.Add(N.Name);
		return Out;
	};
	V.RegisterNative(Ni, TEXT("GetChildrenNames"), [this, Names, ChildrenOf](FNativeCall& C)
	{
		const TSharedPtr<const FNifMesh> M = PclModelOf(ArgForm(C, 0));
		C.Result = Names(M && M->Nodes.Num() ? ChildrenOf(*M, 0) : TArray<FString>());
	});
	V.RegisterNative(Ni, TEXT("GetNodeChildrenNames"), [this, Str, FindNode, Names, ChildrenOf](FNativeCall& C)
	{
		const TSharedPtr<const FNifMesh> M = PclModelOf(ArgForm(C, 0));
		const FNifNode* N = M ? FindNode(*M, Str(C, 1)) : nullptr;
		C.Result = Names(N ? ChildrenOf(*M, int32(N - M->Nodes.GetData())) : TArray<FString>());
	});
	V.RegisterNative(Ni, TEXT("GetNodeParentName"), [this, Str, FindNode](FNativeCall& C)
	{
		const TSharedPtr<const FNifMesh> M = PclModelOf(ArgForm(C, 0));
		const FNifNode* N = M ? FindNode(*M, Str(C, 1)) : nullptr;
		C.Result = SV::MakeString(N && M->Nodes.IsValidIndex(N->Parent) ? M->Nodes[N->Parent].Name : FString());
	});
	V.RegisterNative(Ni, TEXT("GetNodeLocalTransform"), [this, Str, FindNode, Transform, QuatMatrix](FNativeCall& C)
	{
		const TSharedPtr<const FNifMesh> M = PclModelOf(ArgForm(C, 0));
		const FNifNode* N = M ? FindNode(*M, Str(C, 1)) : nullptr;
		if (!N) { C.Result = SV(); return; }
		double R[3][3];
		QuatMatrix(N->Local.Rotation, R);
		C.Result = Transform(R, N->Local.Translation, N->Local.Scale);
	});
	V.RegisterNative(Ni, TEXT("GetNodeWorldTransform"), [this, Str, FindNode, Transform, WorldOf](FNativeCall& C)
	{
		const FFormKey Ref = ArgForm(C, 0);
		const TSharedPtr<const FNifMesh> M = PclModelOf(Ref);
		const FNifNode* N = M ? FindNode(*M, Str(C, 1)) : nullptr;
		double R[3][3];
		FVector3f P;
		float S = 1.f;
		C.Result = N && WorldOf(Ref, *N, R, P, S) ? Transform(R, P, S) : SV();
	});
	V.RegisterNative(Ni, TEXT("GetRelativeNodePosition"), [this, Str, FindNode, Vector3, WorldOf](FNativeCall& C)
	{
		// The right node's place less the left's, in the world.
		const FFormKey Ref = ArgForm(C, 0);
		const TSharedPtr<const FNifMesh> M = PclModelOf(Ref);
		const FNifNode* A = M ? FindNode(*M, Str(C, 1)) : nullptr;
		const FNifNode* B = M ? FindNode(*M, Str(C, 2)) : nullptr;
		double R[3][3];
		FVector3f PA, PB;
		float S = 1.f;
		C.Result = A && B && WorldOf(Ref, *A, R, PA, S) && WorldOf(Ref, *B, R, PB, S) ? Vector3(PB - PA) : SV();
	});
	for (const TCHAR* Name : { TEXT("SetNodeLocalTransform"), TEXT("SetNodeWorldTransform") })
	{
		V.RegisterNative(Ni, Name, [Name](FNativeCall& C)
		{
			static TSet<FString> Logged;
			if (!Logged.Contains(Name)) { Logged.Add(Name); UE_LOG(LogCEWorld, Log, TEXT("Scripts: System:NetImmerse.%s - models aren't moved node by node here"), Name); }
			C.Result = SV::MakeBool(false);
		});
	}

	// ---------------------------------------------------------------- Extra data
	// The value a script set, else the file's.
	auto Extra = [this, Str, FindNode](const FNativeCall& C, FNifNode::FExtraData& Out)
	{
		const FFormKey Ref = ArgForm(C, 0);
		const FString Node = Str(C, 1), Name = Str(C, 2);
		if (const FString* Kept = State ? State->PluginValues.Find(PclNiExtraKey(Ref, Node, Name)) : nullptr)
		{
			TArray<FString> Parts;
			Kept->ParseIntoArray(Parts, TEXT("|"), false);
			if (Parts.IsEmpty() || Parts[0].IsEmpty()) return false;
			Out.Name = Name;
			Out.Kind = Parts[0][0];
			for (int32 i = 1; i < Parts.Num(); ++i)
			{
				const TCHAR K = FChar::ToLower(Out.Kind);
				if (K == 'f') Out.Floats.Add(FCString::Atof(*Parts[i]));
				else if (K == 's') Out.Strings.Add(Parts[i].Replace(TEXT("%7C"), TEXT("|")).Replace(TEXT("%25"), TEXT("%")));
				else Out.Ints.Add(FCString::Atoi(*Parts[i]));
			}
			return true;
		}
		const TSharedPtr<const FNifMesh> M = PclModelOf(Ref);
		const FNifNode* N = M ? FindNode(*M, Node) : nullptr;
		const FNifNode::FExtraData* X = N ? N->ExtraData.FindByPredicate([&](const FNifNode::FExtraData& E) { return E.Name.Equals(Name, ESearchCase::IgnoreCase); }) : nullptr;
		if (X) Out = *X;
		return X != nullptr;
	};
	V.RegisterNative(Ni, TEXT("ContainsNodeExtraData"), [Extra](FNativeCall& C) { FNifNode::FExtraData X; C.Result = SV::MakeBool(Extra(C, X)); });
	V.RegisterNative(Ni, TEXT("GetNodeExtraDataNames"), [this, Str, FindNode, Names](FNativeCall& C)
	{
		const FFormKey Ref = ArgForm(C, 0);
		const TSharedPtr<const FNifMesh> M = PclModelOf(Ref);
		const FNifNode* N = M ? FindNode(*M, Str(C, 1)) : nullptr;
		TArray<FString> Out;
		if (N) for (const FNifNode::FExtraData& E : N->ExtraData) Out.AddUnique(E.Name);
		const FString Prefix = PclNiExtraKey(Ref, Str(C, 1), FString());
		if (State) for (const TPair<FString, FString>& P : State->PluginValues) if (P.Key.StartsWith(Prefix)) Out.AddUnique(P.Key.Mid(Prefix.Len()));
		C.Result = Names(Out);
	});
	struct FKind { const TCHAR* Suffix; TCHAR Kind; };
	for (const FKind K : { FKind{ TEXT("Bool"), 'b' }, FKind{ TEXT("Int"), 'i' }, FKind{ TEXT("Float"), 'f' }, FKind{ TEXT("String"), 's' },
		FKind{ TEXT("IntArray"), 'I' }, FKind{ TEXT("FloatArray"), 'F' }, FKind{ TEXT("StringArray"), 'S' } })
	{
		const TCHAR Kind = K.Kind;
		const bool bList = FChar::IsUpper(Kind);
		V.RegisterNative(Ni, FName(FString(TEXT("IsNodeExtraData")) + K.Suffix), [Extra, Kind](FNativeCall& C) { FNifNode::FExtraData X; C.Result = SV::MakeBool(Extra(C, X) && X.Kind == Kind); });
		V.RegisterNative(Ni, FName(FString(TEXT("GetNodeExtraData")) + K.Suffix), [Extra, Kind, bList](FNativeCall& C)
		{
			FNifNode::FExtraData X;
			const bool bHas = Extra(C, X) && X.Kind == Kind;
			if (bList)
			{
				const FName Type = Kind == 'I' ? FName(TEXT("Int")) : Kind == 'F' ? FName(TEXT("Float")) : FName(TEXT("String"));
				TSharedPtr<CEScript::FScriptArray> A = PclNiArray(Type);
				if (bHas)
				{
					if (Kind == 'I') for (int32 V2 : X.Ints) A->Items.Add(SV::MakeInt(V2));
					if (Kind == 'F') for (float V2 : X.Floats) A->Items.Add(SV::MakeFloat(V2));
					if (Kind == 'S') for (const FString& V2 : X.Strings) A->Items.Add(SV::MakeString(V2));
					if (A->Items.Num() > 128) A->Items.SetNum(128);
				}
				C.Result = SV::MakeArray(A);
				return;
			}
			const SV Default = C.Args.IsValidIndex(3) ? C.Args[3] : SV();
			if (!bHas) { C.Result = Default; return; }
			switch (Kind)
			{
			case 'b': C.Result = SV::MakeBool(X.Ints.Num() && X.Ints[0] != 0); break;
			case 'i': C.Result = SV::MakeInt(X.Ints.Num() ? X.Ints[0] : 0); break;
			case 'f': C.Result = SV::MakeFloat(X.Floats.Num() ? X.Floats[0] : 0.f); break;
			default: C.Result = SV::MakeString(X.Strings.Num() ? X.Strings[0] : FString()); break;
			}
		});
		V.RegisterNative(Ni, FName(FString(TEXT("SetNodeExtraData")) + K.Suffix), [this, Str, Kind, bList](FNativeCall& C)
		{
			// Kept only for a node the model has.
			const FFormKey Ref = ArgForm(C, 0);
			const TSharedPtr<const FNifMesh> M = PclModelOf(Ref);
			const FString Node = Str(C, 1), Name = Str(C, 2);
			if (!State || !M || Name.IsEmpty() || !M->Nodes.ContainsByPredicate([&](const FNifNode& N) { return N.Name.Equals(Node, ESearchCase::IgnoreCase); })) { C.Result = SV::MakeBool(false); return; }
			FString Text;
			Text.AppendChar(Kind);
			auto Add = [&](const SV& X)
			{
				Text += TEXT("|");
				switch (FChar::ToLower(Kind))
				{
				case 'b': Text += X.AsBool() ? TEXT("1") : TEXT("0"); break;
				case 'i': Text += FString::FromInt(X.AsInt()); break;
				case 'f': Text += FString::SanitizeFloat(X.AsFloat()); break;
				default: Text += X.AsString().Replace(TEXT("%"), TEXT("%25")).Replace(TEXT("|"), TEXT("%7C")); break;
				}
			};
			const SV Value = C.Args.IsValidIndex(3) ? C.Args[3] : SV();
			if (bList) { if (Value.Type == EType::Array && Value.Array) for (const SV& X : Value.Array->Items) Add(X); }
			else Add(Value);
			State->PluginValues.Add(PclNiExtraKey(Ref, Node, Name), Text);
			C.Result = SV::MakeBool(true);
		});
	}
}
