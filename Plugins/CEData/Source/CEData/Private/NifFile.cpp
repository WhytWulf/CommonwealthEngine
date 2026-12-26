// SPDX-License-Identifier: MIT
#include "CEData/NifFile.h"
#include "HAL/IConsoleManager.h"
#include "CEData/DataPath.h"
#include "HavokCloth.h"
#include "Algo/BinarySearch.h"
#include "Math/RandomStream.h"

static TAutoConsoleVariable<bool> CVarSplitSkinned(TEXT("ce.Nif.SplitSkinned"), false, TEXT("Cut skinned shapes on animated bones into rigid pieces that follow them (else they keep per-vertex part weights and bend)."));
static TAutoConsoleVariable<bool> CVarSkinMoving(TEXT("ce.Nif.SkinMoving"), true, TEXT("Skinned shapes on animated bones follow them (else drawn still, as posed in the file)."));
static TAutoConsoleVariable<int32> CVarDebugMeshLodGroup(TEXT("ce.Debug.MeshLodGroup"), -1,
	TEXT("Diagnostics: draw only one of a BSMeshLODTriShape's three triangle groups (0-2), 3 none; -1 draws all."));

namespace
{
	/** Bounds-checked little-endian reader over a byte span. */
	class FNifReader
	{
	public:
		FNifReader(TConstArrayView64<uint8> InBytes, int64 InPos = 0, int64 InEnd = -1)
			: Bytes(InBytes), Pos(InPos), End(InEnd < 0 ? InBytes.Num() : InEnd) {}

		bool Ok() const { return !bError; }
		int64 Tell() const { return Pos; }
		void Seek(int64 P) { Pos = P; }
		void Skip(int64 N) { if (N < 0 || Pos + N > End) bError = true; else Pos += N; }

		template <typename T> T Get()
		{
			T V{};
			if (Pos + int64(sizeof(T)) > End) { bError = true; return V; }
			FMemory::Memcpy(&V, Bytes.GetData() + Pos, sizeof(T));
			Pos += sizeof(T);
			return V;
		}

		const uint8* Peek(int64 N)
		{
			if (N < 0 || Pos + N > End) { bError = true; return nullptr; }
			return Bytes.GetData() + Pos;
		}

		FString Line()
		{
			const int64 Start = Pos;
			while (Pos < End && Bytes[Pos] != '\n') ++Pos;
			if (Pos >= End) { bError = true; return FString(); }
			FString S = Ansi(Start, Pos - Start);
			++Pos;
			return S;
		}

		/** u8 length, then chars (null terminated). */
		FString ShortString() { const uint8 N = Get<uint8>(); return Chars(N); }
		/** u32 length, then chars. */
		FString SizedString() { const uint32 N = Get<uint32>(); return N > 4096 ? (bError = true, FString()) : Chars(N); }

	private:
		FString Chars(int64 N)
		{
			if (Pos + N > End) { bError = true; return FString(); }
			int64 Len = 0;
			while (Len < N && Bytes[Pos + Len] != 0) ++Len;
			FString S = Ansi(Pos, Len);
			Pos += N;
			return S;
		}
		FString Ansi(int64 At, int64 Len) const
		{
			return FString::ConstructFromPtrSize(reinterpret_cast<const ANSICHAR*>(Bytes.GetData() + At), int32(Len));
		}

		TConstArrayView64<uint8> Bytes;
		int64 Pos = 0;
		int64 End = 0;
		bool bError = false;
	};

	/** Rotation (row-major as stored, applied to column vectors), translation, uniform scale. */
	struct FNifXform
	{
		float M[3][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
		FVector3f T = FVector3f::ZeroVector;
		float S = 1.f;

		FVector3f Rotate(const FVector3f& V) const
		{
			return FVector3f(
				M[0][0] * V.X + M[0][1] * V.Y + M[0][2] * V.Z,
				M[1][0] * V.X + M[1][1] * V.Y + M[1][2] * V.Z,
				M[2][0] * V.X + M[2][1] * V.Y + M[2][2] * V.Z);
		}
		FVector3f Apply(const FVector3f& V) const { return T + Rotate(V) * S; }

		/** this ∘ Local: first Local, then this. */
		FNifXform Compose(const FNifXform& Local) const
		{
			FNifXform Out;
			for (int32 i = 0; i < 3; ++i)
				for (int32 j = 0; j < 3; ++j)
					Out.M[i][j] = M[i][0] * Local.M[0][j] + M[i][1] * Local.M[1][j] + M[i][2] * Local.M[2][j];
			Out.T = Apply(Local.T);
			Out.S = S * Local.S;
			return Out;
		}
	};

	struct FBlock
	{
		FString Type;
		int64 Offset = 0;
		int64 Size = 0;
	};

	// Vertex attribute flags (vertex descriptor bits 44+).
	constexpr uint32 VA_Vertex = 0x1;
	constexpr uint32 VA_UV = 0x2;
	constexpr uint32 VA_Normal = 0x8;
	constexpr uint32 VA_Colors = 0x20;
	constexpr uint32 VA_Skinned = 0x40;
	constexpr uint32 VA_FullPrecision = 0x400;

	// NiAVObject flags.
	constexpr uint32 AV_Hidden = 0x1;

	// BSLightingShaderProperty flags 2.
	constexpr uint32 SLSF2_DoubleSided = 0x10;
	constexpr uint32 SLSF2_VertexColors = 0x20;

	float HalfToFloat(uint16 H)
	{
		return FFloat16(*reinterpret_cast<const FFloat16*>(&H)).GetFloat();
	}

	float ByteToUnit(uint8 B) { return float(B) / 255.f * 2.f - 1.f; }

	class FNifParser
	{
	public:
		FNifParser(TConstArrayView64<uint8> InBytes, FNifMesh& InOut, bool bInActorModel = false) : Bytes(InBytes), Out(InOut) { bActorModel = bInActorModel; }
		bool bActorModel = false;

		bool Parse(FString& OutError)
		{
			FNifReader R(Bytes);
			const FString Header = R.Line();
			if (!R.Ok() || !Header.StartsWith(TEXT("Gamebryo File Format")))
			{
				OutError = TEXT("not a NIF file");
				return false;
			}
			const uint32 Version = R.Get<uint32>();
			R.Get<uint8>(); // endian
			const uint32 UserVersion = R.Get<uint32>();
			const uint32 NumBlocks = R.Get<uint32>();
			BsVersion = R.Get<uint32>();
			if (Version != 0x14020007 || UserVersion != 12 || BsVersion < 130 || BsVersion > 139)
			{
				OutError = FString::Printf(TEXT("unsupported NIF version %08X/%u/%u (Fallout 4 meshes are 20.2.0.7/12/130)"), Version, UserVersion, BsVersion);
				return false;
			}
			R.ShortString(); // author
			if (BsVersion > 130) R.Get<uint32>();
			if (BsVersion < 131) R.ShortString(); // process script
			R.ShortString(); // export script
			R.ShortString(); // max filepath (BS >= 103)

			const uint16 NumTypes = R.Get<uint16>();
			TArray<FString> Types;
			for (uint16 i = 0; i < NumTypes && R.Ok(); ++i) Types.Add(R.SizedString());
			if (!R.Ok() || NumBlocks > 1'000'000)
			{
				OutError = TEXT("corrupt NIF header");
				return false;
			}
			Blocks.SetNum(NumBlocks);
			for (FBlock& B : Blocks)
			{
				const uint16 TypeIndex = R.Get<uint16>() & 0x7FFF;
				B.Type = Types.IsValidIndex(TypeIndex) ? Types[TypeIndex] : FString();
			}
			for (FBlock& B : Blocks) B.Size = R.Get<uint32>();
			const uint32 NumStrings = R.Get<uint32>();
			R.Get<uint32>(); // max length
			if (NumStrings > 1'000'000) { OutError = TEXT("corrupt NIF string table"); return false; }
			for (uint32 i = 0; i < NumStrings && R.Ok(); ++i) Strings.Add(R.SizedString());
			const uint32 NumGroups = R.Get<uint32>();
			R.Skip(int64(NumGroups) * 4);
			int64 At = R.Tell();
			for (FBlock& B : Blocks)
			{
				B.Offset = At;
				At += B.Size;
			}
			if (!R.Ok() || At > Bytes.Num())
			{
				OutError = TEXT("NIF blocks run past the end of the file");
				return false;
			}

			// Footer: roots.
			FNifReader Footer(Bytes, At);
			const uint32 NumRoots = Footer.Get<uint32>();
			TArray<int32> Roots;
			for (uint32 i = 0; i < NumRoots && Footer.Ok() && i < 64; ++i) Roots.Add(Footer.Get<int32>());
			if (!Footer.Ok() || Roots.Num() == 0) Roots = { 0 };

			for (const FBlock& Block : Blocks)
			{
				// bhkNPCollisionObject (Fallout 4), bhkCollisionObject / bhkBlendCollisionObject / bhkSPCollisionObject.
				if (Block.Type.StartsWith(TEXT("bhk")) && Block.Type.EndsWith(TEXT("CollisionObject")))
				{
					Out.bHasCollision = true;
				}
				if (Block.Type == TEXT("bhkNPCollisionObject"))
				{
					// Target node, flags, physics system, body id.
					FNifReader C(Bytes, Block.Offset, Block.Offset + Block.Size);
					const int32 Target = C.Get<int32>();
					C.Get<uint16>();
					const int32 System = C.Get<int32>();
					const uint32 Body = C.Get<uint32>();
					if (C.Ok())
					{
						BodyTargets.Add({ Body, Target });
						BodyTargetSystems.Add(System);
					}
				}
				if (Block.Type == TEXT("bhkPhysicsSystem") || Block.Type == TEXT("bhkRagdollSystem"))
				{
					ReadCollisionLayers(Block);
					// The first system, unless a ragdoll comes after it (skeletons: a creature's bumper may come first).
					const bool bRagdoll = Block.Type == TEXT("bhkRagdollSystem");
					if (PhysicsBlock == INDEX_NONE || (bRagdoll && !bPhysicsIsRagdoll))
					{
						FHavokPhysics Kept = MoveTemp(Out.Physics);
						Out.Physics = FHavokPhysics();
						ReadPhysics(Block);
						if (Out.Physics.Bodies.Num() > 0)
						{
							PhysicsBlock = int32(&Block - Blocks.GetData());
							bPhysicsIsRagdoll = bRagdoll;
						}
						else Out.Physics = MoveTemp(Kept);
					}
				}
				if (Block.Type == TEXT("NiStringExtraData"))
				{
					// Name, then the string. "BODYTRI" names the body morph file (BodySlide's, data path under Meshes).
					FNifReader E(Bytes, Block.Offset, Block.Offset + Block.Size);
					const FString Name = GetString(E.Get<int32>());
					const FString Value = GetString(E.Get<int32>());
					if (E.Ok() && Name == TEXT("BODYTRI") && !Value.IsEmpty()) Out.BodyTri = Value;
				}
				if (Block.Type == TEXT("BSClothExtraData"))
				{
					// The packfile's size, then the Havok cloth packfile: what the cloth collides with.
					FNifReader E(Bytes, Block.Offset, Block.Offset + Block.Size);
					const uint32 Size = E.Get<uint32>();
					const int64 ClothAt = Block.Offset + 4;
					FString Error;
					if (E.Ok() && Size > 64 && ClothAt + Size <= Block.Offset + Block.Size && ClothAt + Size <= Bytes.Num()
						&& !CEData::Havok::ReadClothColliders(TConstArrayView<uint8>(Bytes.GetData() + ClothAt, int32(Size)), Out.ClothColliders, Error))
					{
						Out.SkippedBlocks.FindOrAdd(TEXT("BSClothExtraData (") + Error + TEXT(")"))++;
					}
					FNifCloth Cloth;
					if (E.Ok() && Size > 64 && ClothAt + Size <= Block.Offset + Block.Size && ClothAt + Size <= Bytes.Num())
					{
						if (CEData::Havok::ReadCloth(TConstArrayView<uint8>(Bytes.GetData() + ClothAt, int32(Size)), Cloth, Error)) Out.Cloth.Add(MoveTemp(Cloth));
						else Out.SkippedBlocks.FindOrAdd(TEXT("BSClothExtraData simulation (") + Error + TEXT(")"))++;
					}
				}
				if (Block.Type == TEXT("BSBound"))
				{
					// Name, centre, half extents.
					FNifReader E(Bytes, Block.Offset, Block.Offset + Block.Size);
					E.Get<int32>();
					FVector3f C, H;
					C.X = E.Get<float>(); C.Y = E.Get<float>(); C.Z = E.Get<float>();
					H.X = E.Get<float>(); H.Y = E.Get<float>(); H.Z = E.Get<float>();
					if (E.Ok() && H.GetMin() > 0.f && H.GetMax() < 10000.f) { Out.BoundCenter = C; Out.BoundHalfExtents = H; }
				}
				if (Block.Type == TEXT("BSBehaviorGraphExtraData"))
				{
					// Name, the graph file, whether it controls the base skeleton.
					FNifReader E(Bytes, Block.Offset, Block.Offset + Block.Size);
					E.Get<int32>();
					const FString Value = GetString(E.Get<int32>());
					if (E.Ok() && !Value.IsEmpty()) Out.BehaviorGraph = Value;
				}
				if (Block.Type == TEXT("BSConnectPoint::Parents"))
				{
					// Name, count, then per point: the node it's on and its name (sized strings), rotation (w x y z),
					// translation, scale; relative to that node (none: the root).
					FNifReader E(Bytes, Block.Offset, Block.Offset + Block.Size);
					E.Get<int32>();
					const uint32 Count = E.Get<uint32>();
					for (uint32 i = 0; i < Count && E.Ok() && i < 256; ++i)
					{
						FPendingConnect& P = PendingConnects.AddDefaulted_GetRef();
						P.Node = E.SizedString();
						P.Point.Name = E.SizedString();
						const float W = E.Get<float>(), X = E.Get<float>(), Y = E.Get<float>(), Z = E.Get<float>();
						P.Point.Transform.Rotation = FQuat4f(X, Y, Z, W).GetNormalized();
						P.Point.Transform.Translation.X = E.Get<float>();
						P.Point.Transform.Translation.Y = E.Get<float>();
						P.Point.Transform.Translation.Z = E.Get<float>();
						P.Point.Transform.Scale = E.Get<float>();
					}
					if (!E.Ok()) PendingConnects.Reset();
				}
				if (Block.Type == TEXT("BSConnectPoint::Children"))
				{
					// Name, skinned (byte), count, the point names (sized strings).
					FNifReader E(Bytes, Block.Offset, Block.Offset + Block.Size);
					E.Get<int32>();
					E.Get<uint8>();
					const uint32 Count = E.Get<uint32>();
					for (uint32 i = 0; i < Count && E.Ok() && i < 256; ++i)
					{
						const FString Name = E.SizedString();
						if (E.Ok()) Out.ConnectChildren.Add(Name);
					}
				}
			}
			ReadTransformSequences();
			Visited.SetNumZeroed(Blocks.Num());
			NodeWorld.SetNum(Blocks.Num());
			for (const int32 Root : Roots)
			{
				ComputeNodeWorlds(Root, FNifXform(), true);
			}
			// An art object's attach points are parts of their own: each hangs from its actor node (FNifNode::AttachTo).
			for (const FNifNode& N : Out.Nodes)
			{
				if (!N.AttachTo.IsEmpty() && N.Parent != INDEX_NONE) AnimatedNodes.Add(N.Name);
			}
			// A model a behaviour graph animates with Havok clips, not NIF sequences (baby Shaun): its skin's bones move.
			if (!Out.BehaviorGraph.IsEmpty() && PendingSequences.IsEmpty())
			{
				for (int32 b = 0; b < Blocks.Num(); ++b)
				{
					if (Blocks[b].Type != TEXT("BSSkin::Instance")) continue;
					TArray<int32> Bones;
					ReadSkin(b, &Bones);
					for (const int32 Bone : Bones)
					{
						if (const FString* Name = NodeNames.Find(Bone)) AnimatedNodes.Add(*Name);
					}
				}
			}
			// An actor's model: its skeleton poses it, so none of its nodes start parts of their own.
			if (bActorModel) AnimatedNodes.Reset();
			MarkPhysicsParts();
			HideEmitterMeshes();
			for (const int32 Root : Roots)
			{
				// The game replaces a placed object's root transform with the reference's placement, so a
				// root's own transform never shows (DinerIntCounter01.nif's root is turned 90 degrees).
				Walk(Root, FNifXform(), INDEX_NONE, true);
			}
			bSplitPass = true;
			for (const FDeferredShape& D : DeferredSkinned)
			{
				FNifReader ShapeReader(Bytes, Blocks[D.Block].Offset, Blocks[D.Block].Offset + Blocks[D.Block].Size);
				ReadShape(Blocks[D.Block], ShapeReader, D.Parent, D.Part, D.bRoot);
			}
			for (const TPair<int32, int32>& Pending : PendingParticles)
			{
				if (!ReadParticleSystem(Pending.Key, Pending.Value)) Out.SkippedBlocks.FindOrAdd(Blocks[Pending.Key].Type)++;
			}
			ResolveTracks();
			ResolvePhysics();
			// Cloth colliders' nodes: the one the collidable is named for ("Collidable_LLeg_Thigh_skin001"), else the
			// node nearest its frame ("Collidable_Neck_Low_skin001" sits on Neck_skin).
			for (FNifClothCollider& C : Out.ClothColliders)
			{
				FString Base = C.Name;
				Base.RemoveFromStart(TEXT("Collidable_"), ESearchCase::IgnoreCase);
				while (Base.Len() && FChar::IsDigit(Base[Base.Len() - 1])) Base.LeftChopInline(1);
				const FNifNode* Named = Out.Nodes.FindByPredicate([&](const FNifNode& N) { return N.Name.Equals(Base, ESearchCase::IgnoreCase); });
				const FNifNode* Nearest = Named;
				float Best = TNumericLimits<float>::Max();
				for (const FNifNode& N : Out.Nodes)
				{
					if (Named || N.Parent == INDEX_NONE) continue;
					const float D = FVector3f::DistSquared(N.World.Translation, C.Origin);
					if (D < Best) { Best = D; Nearest = &N; }
				}
				if (Nearest) C.Node = Nearest->Name;
			}
			for (const FPendingConnect& P : PendingConnects)
			{
				FNifConnectPoint Point = P.Point;
				Point.Node = P.Node;
				const FNifNode* On = P.Node.IsEmpty() ? nullptr : Out.Nodes.FindByPredicate([&](const FNifNode& N) { return N.Name == P.Node; });
				if (On && On->Parent != INDEX_NONE) Point.Transform = On->World.Then(P.Point.Transform);
				Out.ConnectParents.Add(MoveTemp(Point));
			}
			return true;
		}
		struct FPendingConnect { FString Node; FNifConnectPoint Point; };
		TArray<FPendingConnect> PendingConnects;

	private:
		FString GetString(int32 Index) const { return Strings.IsValidIndex(Index) ? Strings[Index] : FString(); }

		/** NiObjectNET: name, extra data refs, controller. Returns the name. */
		FString ReadObjectNet(FNifReader& R, int32* OutController = nullptr) const
		{
			const FString Name = GetString(R.Get<int32>());
			const uint32 NumExtra = R.Get<uint32>();
			R.Skip(int64(NumExtra) * 4);
			const int32 Controller = R.Get<int32>();
			if (OutController) *OutController = Controller;
			return Name;
		}

		/**
		 * Shader property controllers (nif.xml, Fallout 4): looping U/V offset animations become a
		 * constant scroll rate. Other animated values (alpha, colour, falloff) are counted, not applied.
		 */
		void ReadShaderControllers(int32 Index, bool bEffect, FNifShader& Shader) const
		{
			// Controlled-variable codes. Effect shader: 5 alpha, 6 U offset, 8 V offset.
			// Lighting shader: 0 refraction strength, 12 alpha, 20 U offset, 22 V offset.
			const uint32 UOffset = bEffect ? 6 : 20;
			const uint32 VOffset = bEffect ? 8 : 22;
			const uint32 AlphaVariable = bEffect ? 5 : 12;
			const uint32 RefractionVariable = bEffect ? MAX_uint32 : 0;
			const TCHAR* FloatController = bEffect ? TEXT("BSEffectShaderPropertyFloatController") : TEXT("BSLightingShaderPropertyFloatController");
			for (int32 Guard = 0; Blocks.IsValidIndex(Index) && Guard < 16; ++Guard)
			{
				const FBlock& B = Blocks[Index];
				FNifReader R(Bytes, B.Offset, B.Offset + B.Size);
				const int32 Next = R.Get<int32>();
				const uint16 Flags = R.Get<uint16>();
				const float Frequency = R.Get<float>();
				R.Get<float>(); // phase
				R.Get<float>(); // start time
				R.Get<float>(); // stop time
				R.Get<int32>(); // target
				if (!R.Ok())
				{
					return;
				}
				++Shader.NumControllers;
				Shader.ControllerSummary += FString::Printf(TEXT("%s:%d "), *B.Type, (Flags >> 1) & 3);
				if (B.Type == FloatController)
				{
					const int32 Interpolator = R.Get<int32>();
					const uint32 Variable = R.Get<uint32>();
					if (!R.Ok())
					{
						return;
					}
					Shader.ControllerSummary += FString::Printf(TEXT("var%u interp=%s "), Variable,
						Blocks.IsValidIndex(Interpolator) ? *Blocks[Interpolator].Type : TEXT("none"));
					// Keys either hang off the controller's own interpolator, or (blend interpolator) come from
					// controller sequences on the root that target this controller.
					const bool bBlend = Blocks.IsValidIndex(Interpolator) && Blocks[Interpolator].Type == TEXT("NiBlendFloatInterpolator");
					if (Variable == UOffset || Variable == VOffset)
					{
						const bool bLoop = ((Flags >> 1) & 3) == 0;
						float Rate = 0.f;
						float SequenceFrequency = 1.f;
						const bool bRate = bBlend ? ReadSequenceRate(Index, Rate, SequenceFrequency) : bLoop && ReadFloatRate(Interpolator, Rate);
						if (bRate)
						{
							(Variable == UOffset ? Shader.UVScroll.X : Shader.UVScroll.Y) = Rate * Frequency * SequenceFrequency;
							++Shader.NumScrollControllers;
						}
					}
					else if (bEffect && Variable == 0 && bBlend)
					{
						// Glow switched by the model's states (a workshop bulb's On / Off / Unpowered...): each
						// sequence's level.
						for (int32 Start = 0, Sequence = -1; Start < Blocks.Num(); Start = Sequence + 1)
						{
							uint32 Cycle = 0;
							float SequenceFrequency = 1.f;
							const int32 Source = FindSequenceInterpolator(Index, Start, Cycle, SequenceFrequency, &Sequence);
							if (Source < 0 || Sequence < 0) break;
							FFloatKeys Keys;
							FNifReader SR(Bytes, Blocks[Sequence].Offset, Blocks[Sequence].Offset + Blocks[Sequence].Size);
							const FString Name = GetString(SR.Get<int32>());
							if (!Name.IsEmpty() && ReadFloatKeys(Source, Keys)) Shader.GlowByState.Emplace(Name, Keys.Last);
						}
					}
					else if (Variable == AlphaVariable || Variable == RefractionVariable)
					{
						// A value held constant in the resting animation replaces the static one.
						FFloatKeys Keys;
						const int32 Source = bBlend ? FindRestingInterpolator(Index) : Interpolator;
						if (ReadFloatKeys(Source, Keys) && Keys.Max - Keys.Min <= 1e-4f)
						{
							(Variable == AlphaVariable ? Shader.HeldAlpha : Shader.HeldRefraction) = Keys.First;
						}
					}
				}
				Index = Next;
			}
		}

		/**
		 * Interpolator of the first NiControllerSequence (from block StartBlock on) that drives ControllerIndex; -1 if none.
		 * Sequence layout (Fallout 4): name, controlled block count, array grow-by, controlled blocks
		 * (interpolator, controller, priority byte, five string indices), weight, text keys, cycle type, frequency.
		 */
		int32 FindSequenceInterpolator(int32 ControllerIndex, int32 StartBlock, uint32& OutCycle, float& OutFrequency, int32* OutSequence = nullptr) const
		{
			for (int32 b = FMath::Max(StartBlock, 0); b < Blocks.Num(); ++b)
			{
				const FBlock& B = Blocks[b];
				if (B.Type != TEXT("NiControllerSequence"))
				{
					continue;
				}
				FNifReader R(Bytes, B.Offset, B.Offset + B.Size);
				R.Get<int32>(); // name
				const uint32 NumBlocks = R.Get<uint32>();
				R.Get<uint32>(); // array grow-by
				if (!R.Ok() || NumBlocks > 4096)
				{
					continue;
				}
				int32 Interpolator = -1;
				for (uint32 i = 0; i < NumBlocks && R.Ok(); ++i)
				{
					const int32 Interp = R.Get<int32>();
					const int32 Controller = R.Get<int32>();
					R.Skip(1 + 5 * 4);
					if (Controller == ControllerIndex && Interpolator < 0)
					{
						Interpolator = Interp;
					}
				}
				R.Get<float>();  // weight
				R.Get<int32>();  // text keys
				OutCycle = R.Get<uint32>();
				OutFrequency = R.Get<float>();
				if (R.Ok() && Interpolator >= 0)
				{
					if (OutSequence) *OutSequence = b;
					return Interpolator;
				}
			}
			return -1;
		}

		/**
		 * Interpolator driving ControllerIndex in the animation an object settles into: the first looping
		 * sequence (one-shot sequences are usually start poses or transitions), else the first sequence.
		 */
		int32 FindRestingInterpolator(int32 ControllerIndex) const
		{
			int32 First = -1;
			int32 Sequence = -1;
			for (int32 Start = 0; Start < Blocks.Num(); Start = Sequence + 1)
			{
				uint32 Cycle = 0;
				float Frequency = 1.f;
				const int32 Interpolator = FindSequenceInterpolator(ControllerIndex, Start, Cycle, Frequency, &Sequence);
				if (Interpolator < 0)
				{
					break;
				}
				if (Cycle == 0)
				{
					return Interpolator;
				}
				First = First < 0 ? Interpolator : First;
			}
			return First;
		}

		/**
		 * Shapes a particle system emits from (NiPSysMeshEmitter: dust off a plate, bits off the asphalt) are a
		 * copy of something already drawn, which the game doesn't show; drawn, they fight the real one for the same
		 * surface. Marked visited so the walk skips them.
		 */
		void HideEmitterMeshes()
		{
			for (int32 i = 0; i < Blocks.Num(); ++i)
			{
				const FBlock& B = Blocks[i];
				if (B.Type != TEXT("NiPSysMeshEmitter")) continue;
				// The block ends: mesh count, mesh refs, initial velocity type, emission type, emission axis (3 floats).
				const int64 RefsEnd = B.Offset + B.Size - 20;
				for (int32 Count = 1; Count <= 16; ++Count)
				{
					const int64 CountAt = RefsEnd - 4 * Count - 4;
					if (CountAt < B.Offset) break;
					FNifReader R(Bytes, CountAt, RefsEnd);
					if (R.Get<uint32>() != uint32(Count)) continue;
					TArray<int32> Refs;
					for (int32 k = 0; k < Count; ++k) Refs.Add(R.Get<int32>());
					if (!R.Ok() || !Refs.ContainsByPredicate([&](int32 Ref) { return Blocks.IsValidIndex(Ref); })) continue;
					for (const int32 Ref : Refs)
					{
						if (Blocks.IsValidIndex(Ref) && Blocks[Ref].Type.Contains(TEXT("TriShape"))) Visited[Ref] = true;
					}
					break;
				}
			}
		}

		/** Rate of the first looping NiControllerSequence that drives ControllerIndex with changing keys. */
		bool ReadSequenceRate(int32 ControllerIndex, float& OutRate, float& OutFrequency) const
		{
			int32 Sequence = -1;
			for (int32 Start = 0; Start < Blocks.Num(); Start = Sequence + 1)
			{
				uint32 Cycle = 0;
				const int32 Interpolator = FindSequenceInterpolator(ControllerIndex, Start, Cycle, OutFrequency, &Sequence);
				if (Interpolator < 0)
				{
					return false;
				}
				// Stepped keys are a flipbook the sequence plays frame by frame (see the shape's part track), not a scroll.
				if (Cycle == 0 && !IsSteppedFloat(Interpolator) && ReadFloatRate(Interpolator, OutRate))
				{
					return true;
				}
			}
			return false;
		}

		struct FFloatKeys
		{
			float FirstTime = 0, First = 0, LastTime = 0, Last = 0, Min = 0, Max = 0;
		};

		/**
		 * Keys of a NiFloatInterpolator. One without key data holds its pose value (all fields set to it).
		 * False if there is neither.
		 */
		bool ReadFloatKeys(int32 InterpolatorIndex, FFloatKeys& OutKeys) const
		{
			if (!Blocks.IsValidIndex(InterpolatorIndex) || Blocks[InterpolatorIndex].Type != TEXT("NiFloatInterpolator"))
			{
				return false;
			}
			const FBlock& I = Blocks[InterpolatorIndex];
			FNifReader IR(Bytes, I.Offset, I.Offset + I.Size);
			const float Pose = IR.Get<float>();
			const int32 DataIndex = IR.Get<int32>();
			if (!IR.Ok())
			{
				return false;
			}
			if (!Blocks.IsValidIndex(DataIndex) || Blocks[DataIndex].Type != TEXT("NiFloatData"))
			{
				// -FLT_MAX marks "no pose value".
				if (Pose <= -3.0e38f || !FMath::IsFinite(Pose))
				{
					return false;
				}
				OutKeys.First = OutKeys.Last = OutKeys.Min = OutKeys.Max = Pose;
				return true;
			}
			const FBlock& D = Blocks[DataIndex];
			FNifReader R(Bytes, D.Offset, D.Offset + D.Size);
			const uint32 NumKeys = R.Get<uint32>();
			if (NumKeys < 1 || NumKeys > 100000)
			{
				return false;
			}
			const uint32 Interpolation = R.Get<uint32>();
			// Extra floats per key: quadratic = 2 tangents, TBC = 3 parameters; linear and constant none.
			const int32 Extra = Interpolation == 2 ? 2 : Interpolation == 3 ? 3 : 0;
			for (uint32 k = 0; k < NumKeys && R.Ok(); ++k)
			{
				const float Time = R.Get<float>();
				const float Value = R.Get<float>();
				R.Skip(Extra * 4);
				if (k == 0)
				{
					OutKeys.FirstTime = Time;
					OutKeys.First = OutKeys.Min = OutKeys.Max = Value;
				}
				OutKeys.LastTime = Time;
				OutKeys.Last = Value;
				OutKeys.Min = FMath::Min(OutKeys.Min, Value);
				OutKeys.Max = FMath::Max(OutKeys.Max, Value);
			}
			return R.Ok();
		}

		/** Average rate of change (per second) of a NiFloatInterpolator's keys; false if it has fewer than two. */
		/** A shader float controller's controlled variable (NiTimeController, then interpolator, then the variable); MAX_uint32 if unreadable. */
		uint32 ShaderControllerVariable(int32 Controller) const
		{
			if (!Blocks.IsValidIndex(Controller)) return MAX_uint32;
			FNifReader R(Bytes, Blocks[Controller].Offset, Blocks[Controller].Offset + Blocks[Controller].Size);
			R.Skip(4 + 2 + 16 + 4 + 4); // next, flags, frequency / phase / start / stop, target, interpolator
			const uint32 Variable = R.Get<uint32>();
			return R.Ok() ? Variable : MAX_uint32;
		}

		/** Whether a NiFloatInterpolator's keys are stepped (constant keys: a flipbook's frames, not a smooth scroll). */
		bool IsSteppedFloat(int32 InterpolatorIndex) const
		{
			if (!Blocks.IsValidIndex(InterpolatorIndex) || Blocks[InterpolatorIndex].Type != TEXT("NiFloatInterpolator")) return false;
			FNifReader IR(Bytes, Blocks[InterpolatorIndex].Offset, Blocks[InterpolatorIndex].Offset + Blocks[InterpolatorIndex].Size);
			IR.Get<float>();
			const int32 Data = IR.Get<int32>();
			if (!IR.Ok() || !Blocks.IsValidIndex(Data) || Blocks[Data].Type != TEXT("NiFloatData")) return false;
			FNifReader R(Bytes, Blocks[Data].Offset, Blocks[Data].Offset + Blocks[Data].Size);
			const uint32 Num = R.Get<uint32>();
			const uint32 KeyType = Num > 0 ? R.Get<uint32>() : 0;
			return R.Ok() && KeyType == 5;
		}

		bool ReadFloatRate(int32 InterpolatorIndex, float& OutRate) const
		{
			FFloatKeys Keys;
			if (!ReadFloatKeys(InterpolatorIndex, Keys) || Keys.LastTime - Keys.FirstTime <= 1e-4f)
			{
				return false;
			}
			OutRate = (Keys.Last - Keys.First) / (Keys.LastTime - Keys.FirstTime);
			return true;
		}

		static FNifTransform ToTransform(const FNifXform& X)
		{
			// FNifXform applies its matrix to column vectors; Unreal matrices act on row vectors (transpose).
			FMatrix44f M = FMatrix44f::Identity;
			for (int32 i = 0; i < 3; ++i)
				for (int32 j = 0; j < 3; ++j)
					M.M[j][i] = X.M[i][j];
			FNifTransform T;
			T.Rotation = FQuat4f(M.GetMatrixWithoutScale());
			T.Rotation.Normalize();
			T.Translation = X.T;
			T.Scale = X.S;
			return T;
		}

		int32 AddPart(const FString& Name, int32 Parent, const FNifXform& ParentFrame, const FNifXform& Local)
		{
			FNifPart P;
			P.Node = Name;
			P.Parent = Parent;
			P.ParentFrame = ToTransform(ParentFrame);
			P.Rest = ToTransform(Local);
			if (const FNifNode* N = Out.Nodes.FindByPredicate([&Name](const FNifNode& X) { return X.Name == Name; })) P.AttachTo = N->AttachTo;
			PartByName.Add(Name, Out.Parts.Num());
			return Out.Parts.Add(MoveTemp(P));
		}

		/** Key group (nif.xml KeyGroup): count, interpolation, keys of time + N floats (+ tangents / TBC). */
		template <int32 N, typename FAdd>
		static void ReadKeyGroup(FNifReader& R, FAdd&& Add)
		{
			const uint32 Num = R.Get<uint32>();
			if (Num == 0 || Num > 100000 || !R.Ok())
			{
				return;
			}
			const uint32 Interpolation = R.Get<uint32>();
			// Quadratic keys add forward and backward tangents; TBC adds three parameters.
			const int32 Extra = Interpolation == 2 ? 2 * N : Interpolation == 3 ? 3 : 0;
			for (uint32 k = 0; k < Num && R.Ok(); ++k)
			{
				float V[4] = {};
				const float Time = R.Get<float>();
				for (int32 c = 0; c < N; ++c) V[c] = R.Get<float>();
				R.Skip(int64(Extra) * 4);
				Add(Time, V);
			}
		}

		/** NiTransformData (NiKeyframeData): rotation keys (quaternion, or XYZ Euler groups), translations, scales. */
		bool ReadTransformData(int32 DataIndex, FNifTrack& Track) const
		{
			if (!Blocks.IsValidIndex(DataIndex) || (Blocks[DataIndex].Type != TEXT("NiTransformData") && Blocks[DataIndex].Type != TEXT("NiKeyframeData")))
			{
				return false;
			}
			const FBlock& D = Blocks[DataIndex];
			FNifReader R(Bytes, D.Offset, D.Offset + D.Size);
			const uint32 NumRotations = R.Get<uint32>();
			if (NumRotations > 0 && NumRotations < 100000)
			{
				const uint32 Type = R.Get<uint32>();
				if (Type != 4)
				{
					for (uint32 k = 0; k < NumRotations && R.Ok(); ++k)
					{
						const float Time = R.Get<float>();
						const float W = R.Get<float>(), X = R.Get<float>(), Y = R.Get<float>(), Z = R.Get<float>();
						if (Type == 3) R.Skip(12);
						const FQuat4f Q(X, Y, Z, W);
						if (!Q.ContainsNaN() && Q.SizeSquared() > 0.25f) Track.Rotations.Add({ Time, Q.GetNormalized() });
					}
				}
				else
				{
					// Euler angles (radians) per axis, each with its own keys; combined as Rz * Ry * Rx
					// (matches the stored rest matrices: an X-only key of +pi/2 is the rest matrix's +90 degrees about X).
					TArray<TPair<float, float>> Axis[3];
					for (int32 a = 0; a < 3; ++a)
					{
						ReadKeyGroup<1>(R, [&](float Time, const float* V) { Axis[a].Add({ Time, V[0] }); });
					}
					TArray<float> KeyTimes;
					for (const auto& Keys : Axis) for (const auto& K : Keys) KeyTimes.AddUnique(K.Key);
					KeyTimes.Sort();
					auto Sample = [](const TArray<TPair<float, float>>& Keys, float Time)
					{
						if (Keys.Num() == 0) return 0.f;
						if (Time <= Keys[0].Key) return Keys[0].Value;
						for (int32 k = 1; k < Keys.Num(); ++k)
						{
							if (Time <= Keys[k].Key)
							{
								const float Span = Keys[k].Key - Keys[k - 1].Key;
								return FMath::Lerp(Keys[k - 1].Value, Keys[k].Value, Span > 0 ? (Time - Keys[k - 1].Key) / Span : 1.f);
							}
						}
						return Keys.Last().Value;
					};
					// Angles between keys turn the long way round as written (a klaxon's 0 -> 2 pi is a whole turn); as
					// quaternions only the ends would be kept, so in-between samples keep each step under ~30 degrees.
					TArray<float> Times;
					for (int32 k = 0; k < KeyTimes.Num(); ++k)
					{
						if (k > 0)
						{
							float Turn = 0.f;
							for (const auto& Keys : Axis) Turn = FMath::Max(Turn, FMath::Abs(Sample(Keys, KeyTimes[k]) - Sample(Keys, KeyTimes[k - 1])));
							const int32 Steps = FMath::Min(FMath::CeilToInt(Turn / 0.5f), 256);
							for (int32 s = 1; s < Steps; ++s) Times.Add(FMath::Lerp(KeyTimes[k - 1], KeyTimes[k], float(s) / Steps));
						}
						Times.Add(KeyTimes[k]);
					}
					const bool bAny = Axis[0].Num() || Axis[1].Num() || Axis[2].Num();
					for (const float Time : Times)
					{
						if (!bAny) break;
						const FQuat4f Qx(FVector3f(1, 0, 0), Sample(Axis[0], Time));
						const FQuat4f Qy(FVector3f(0, 1, 0), Sample(Axis[1], Time));
						const FQuat4f Qz(FVector3f(0, 0, 1), Sample(Axis[2], Time));
						Track.Rotations.Add({ Time, (Qz * Qy * Qx).GetNormalized() });
					}
				}
			}
			ReadKeyGroup<3>(R, [&](float Time, const float* V) { Track.Translations.Add({ Time, FVector3f(V[0], V[1], V[2]) }); });
			ReadKeyGroup<1>(R, [&](float Time, const float* V) { Track.Scales.Add({ Time, V[0] }); });
			return R.Ok();
		}

		/**
		 * Transform tracks of the Open/Close NiControllerSequences (doors, container lids). Their target
		 * nodes become parts. Sequence layout (Fallout 4): name, controlled block count, array grow-by,
		 * controlled blocks (interpolator, controller, priority byte, five string indices: node first),
		 * weight, text keys, cycle type, frequency, start time, stop time.
		 */
		/**
		 * Collision layers of the bodies in a bhkPhysicsSystem's Havok (hknp) data. The data is a Havok
		 * packfile; rather than read the whole format, this finds each body description by its fixed
		 * start: reserved body id (always "invalid", 0x7FFFFFFF), motion id, quality (uint8), padding,
		 * material (uint16), then the collision filter info, whose low 7 bits are the layer.
		 * A stray match can only add a layer, which errs towards solid.
		 */
		void ReadCollisionLayers(const FBlock& Block)
		{
			const int64 Start = Block.Offset + 4; // uint32 byte count
			const int64 End = Block.Offset + Block.Size;
			for (int64 At = Start; At + 16 <= End; At += 4)
			{
				uint32 Reserved, Filter;
				FMemory::Memcpy(&Reserved, Bytes.GetData() + At, 4);
				if (Reserved != 0x7FFFFFFFu || Bytes[At + 9] != 0)
				{
					continue;
				}
				FMemory::Memcpy(&Filter, Bytes.GetData() + At + 12, 4);
				// Layer 0 ("unidentified") turns up in every file from another structure of the same
				// shape; real bodies always have a layer.
				if ((Filter & 0x7F) != 0)
				{
					Out.CollisionLayers.AddUnique(uint8(Filter & 0x7F));
				}
			}
		}

		/** The first bhkPhysicsSystem's bodies and constraints (byte count, then a Havok packfile). */
		void ReadPhysics(const FBlock& Block)
		{
			if (Out.Physics.Bodies.Num() > 0 || Block.Size < 4)
			{
				return;
			}
			uint32 Size = 0;
			FMemory::Memcpy(&Size, Bytes.GetData() + Block.Offset, 4);
			FString Error;
			FHavokPhysics Physics;
			if (Size <= Block.Size - 4 && CEData::ReadHavokPhysics(TConstArrayView<uint8>(Bytes.GetData() + Block.Offset + 4, int32(Size)), Physics, Error))
			{
				Out.Physics = MoveTemp(Physics);
			}
		}

		/** Names the node each body moves; dynamic bodies held by a constraint (hinged gates, swings) become moving parts. */
		void MarkPhysicsParts()
		{
			// Only the system that was read: another's body ids would name bodies of this one.
			for (int32 i = BodyTargets.Num() - 1; i >= 0; --i)
			{
				if (BodyTargetSystems.IsValidIndex(i) && BodyTargetSystems[i] != PhysicsBlock && PhysicsBlock != INDEX_NONE)
				{
					BodyTargets.RemoveAt(i);
					BodyTargetSystems.RemoveAt(i);
				}
			}
			for (const TPair<uint32, int32>& Pair : BodyTargets)
			{
				const FString* Name = NodeNames.Find(Pair.Value);
				if (Out.Physics.Bodies.IsValidIndex(int32(Pair.Key)) && Name)
				{
					Out.Physics.Bodies[Pair.Key].Node = *Name;
				}
			}
			// A ragdoll's joints are an actor's bones (a robot part's arm chain): the skeleton moves them, not a loose part.
			for (const FHavokConstraint& C : bPhysicsIsRagdoll ? TArray<FHavokConstraint>() : Out.Physics.Constraints)
			{
				if (C.Type == EHavokConstraint::Unsupported) continue;
				for (const int32 Body : { C.BodyA, C.BodyB })
				{
					const FHavokBody& B = Out.Physics.Bodies[Body];
					if (B.bDynamic && !B.Node.IsEmpty()) AnimatedNodes.Add(B.Node);
				}
			}
		}

		/**
		 * After the walk: each body's part, and its shapes and constraint frames in that part's frame (mesh space without
		 * one). A body's shapes and joint frames are in its node's frame: the vanilla skeletons' joints meet exactly there,
		 * while the body info's position is elsewhere along the bone (a centre of mass, it seems). Only bodies without a
		 * node use that position.
		 */
		void ResolvePhysics()
		{
			TArray<FNifTransform> ToFrame;
			for (FHavokBody& Body : Out.Physics.Bodies)
			{
				const int32 BodyIndex = int32(&Body - Out.Physics.Bodies.GetData());
				const int32* Part = Body.Node.IsEmpty() ? nullptr : PartByName.Find(Body.Node);
				Body.Part = Part ? *Part : INDEX_NONE;
				const TPair<uint32, int32>* Target = BodyTargets.FindByPredicate([BodyIndex](const TPair<uint32, int32>& P) { return int32(P.Key) == BodyIndex; });
				FNifTransform T; // a part's frame is its node's
				// A body on a node inside a moving part (a lift's floor under its platform bone): in that part, placed by
				// the node's offset from the part's node.
				int32 AncestorPart = INDEX_NONE, AncestorNode = INDEX_NONE;
				if (!Part && Target && NodeWorld.IsValidIndex(Target->Value) && NodeWorld[Target->Value].IsSet())
				{
					int32 Node = Target->Value;
					for (int32 Depth = 0; Node != INDEX_NONE && Depth < 256; ++Depth)
					{
						const FString* Name = NodeNames.Find(Node);
						if (const int32* Found = Name ? PartByName.Find(*Name) : nullptr) { AncestorPart = *Found; AncestorNode = Node; break; }
						const int32* Parent = NodeParent.Find(Node);
						Node = Parent ? *Parent : INDEX_NONE;
					}
				}
				if (AncestorPart != INDEX_NONE && NodeWorld.IsValidIndex(AncestorNode) && NodeWorld[AncestorNode].IsSet())
				{
					Body.Part = AncestorPart;
					T = ToTransform(Inverse(*NodeWorld[AncestorNode]).Compose(*NodeWorld[Target->Value]));
				}
				else if (!Part)
				{
					if (Target && NodeWorld.IsValidIndex(Target->Value) && NodeWorld[Target->Value].IsSet())
					{
						T = ToTransform(*NodeWorld[Target->Value]);
					}
					else
					{
						T.Rotation = Body.Rotation;
						T.Translation = Body.Position;
					}
				}
				for (FHavokConvex& Convex : Body.Convexes)
				{
					for (FVector3f& V : Convex.Vertices) V = T.Apply(V);
					Convex.Radius *= T.Scale;
				}
				ToFrame.Add(T);
			}
			for (FHavokConstraint& C : Out.Physics.Constraints)
			{
				if (C.BodyA == INDEX_NONE) continue;
				const FNifTransform& A = ToFrame[C.BodyA];
				const FNifTransform& B = ToFrame[C.BodyB];
				C.PivotA = A.Apply(C.PivotA); C.AxisA = A.Rotation.RotateVector(C.AxisA); C.PerpA = A.Rotation.RotateVector(C.PerpA);
				C.PivotB = B.Apply(C.PivotB); C.AxisB = B.Rotation.RotateVector(C.AxisB); C.PerpB = B.Rotation.RotateVector(C.PerpB);
			}
		}

		/** Keys of a NiFloatInterpolator (its pose value as one key when it has no data). */
		void ReadFloatKeyList(int32 InterpolatorIndex, TArray<TPair<float, float>>& OutKeys) const
		{
			if (!Blocks.IsValidIndex(InterpolatorIndex) || Blocks[InterpolatorIndex].Type != TEXT("NiFloatInterpolator")) return;
			const FBlock& I = Blocks[InterpolatorIndex];
			FNifReader IR(Bytes, I.Offset, I.Offset + I.Size);
			const float Pose = IR.Get<float>();
			const int32 DataIndex = IR.Get<int32>();
			if (!IR.Ok()) return;
			if (Blocks.IsValidIndex(DataIndex) && Blocks[DataIndex].Type == TEXT("NiFloatData"))
			{
				FNifReader R(Bytes, Blocks[DataIndex].Offset, Blocks[DataIndex].Offset + Blocks[DataIndex].Size);
				ReadKeyGroup<1>(R, [&](float Time, const float* V) { OutKeys.Add({ Time, V[0] }); });
			}
			if (OutKeys.IsEmpty() && FMath::IsFinite(Pose) && FMath::Abs(Pose) < 3.0e38f) OutKeys.Add({ 0.f, Pose });
		}

		/** Keys of a NiBoolInterpolator / NiBoolTimelineInterpolator (its value as one key when it has no data). */
		void ReadBoolKeyList(int32 InterpolatorIndex, TArray<TPair<float, bool>>& OutKeys) const
		{
			if (!Blocks.IsValidIndex(InterpolatorIndex)) return;
			const FBlock& I = Blocks[InterpolatorIndex];
			if (I.Type != TEXT("NiBoolInterpolator") && I.Type != TEXT("NiBoolTimelineInterpolator")) return;
			FNifReader IR(Bytes, I.Offset, I.Offset + I.Size);
			const uint8 Value = IR.Get<uint8>();
			const int32 DataIndex = IR.Get<int32>();
			if (!IR.Ok()) return;
			if (Blocks.IsValidIndex(DataIndex) && Blocks[DataIndex].Type == TEXT("NiBoolData"))
			{
				FNifReader R(Bytes, Blocks[DataIndex].Offset, Blocks[DataIndex].Offset + Blocks[DataIndex].Size);
				const uint32 Num = R.Get<uint32>();
				if (Num > 0 && Num < 100000)
				{
					// Byte keys: time, value (+ two tangent bytes when quadratic, + TBC floats).
					const uint32 Interpolation = R.Get<uint32>();
					const int32 Extra = Interpolation == 2 ? 2 : Interpolation == 3 ? 12 : 0;
					for (uint32 k = 0; k < Num && R.Ok(); ++k)
					{
						const float Time = R.Get<float>();
						const uint8 Key = R.Get<uint8>();
						R.Skip(Extra);
						if (R.Ok()) OutKeys.Add({ Time, Key != 0 });
					}
				}
			}
			if (OutKeys.IsEmpty() && Value <= 1) OutKeys.Add({ 0.f, Value != 0 });
		}

		/** A node's frame relative to the moving part it's in (or mesh space), and that part. */
		FNifXform FrameInPart(int32 Node, int32& OutPart) const
		{
			OutPart = PartOfNode(Node);
			const FNifXform World = NodeWorld.IsValidIndex(Node) && NodeWorld[Node].IsSet() ? *NodeWorld[Node] : FNifXform();
			if (OutPart == INDEX_NONE) return World;
			const int32* PartNode = NodeIndexByName.Find(Out.Parts[OutPart].Node);
			const FNifXform PartWorld = PartNode && NodeWorld[*PartNode].IsSet() ? *NodeWorld[*PartNode] : FNifXform();
			return Inverse(PartWorld).Compose(World);
		}

		/** Points spread over a mesh emitter's triangles (and their face normals), in mesh space. */
		void SampleEmitterMesh(int32 ShapeIndex, TArray<FVector3f>& OutPoints, TArray<FVector3f>& OutNormals, FRandomStream& Random) const
		{
			if (!Blocks.IsValidIndex(ShapeIndex) || !IsShapeType(Blocks[ShapeIndex].Type)) return;
			const FBlock& B = Blocks[ShapeIndex];
			FNifReader R(Bytes, B.Offset, B.Offset + B.Size);
			ReadObjectNet(R);
			uint32 Flags = 0;
			const FNifXform Local = ReadAvObject(R, Flags);
			const int32* ParentNode = ChildParent.Find(ShapeIndex);
			const FNifXform ParentWorld = ParentNode && NodeWorld.IsValidIndex(*ParentNode) && NodeWorld[*ParentNode].IsSet() ? *NodeWorld[*ParentNode] : FNifXform();
			const FNifXform World = ParentWorld.Compose(Local);
			FVector3f Center;
			Center.X = R.Get<float>(); Center.Y = R.Get<float>(); Center.Z = R.Get<float>();
			const float Radius = R.Get<float>();
			R.Skip(12);
			const uint64 Desc = R.Get<uint64>();
			const uint32 NumTris = R.Get<uint32>();
			const uint16 NumVerts = R.Get<uint16>();
			const uint32 DataSize = R.Get<uint32>();
			const int32 Stride = int32(Desc & 0xF) * 4;
			if (!R.Ok()) return;
			if (Stride == 0 || DataSize == 0 || NumVerts == 0 || NumTris == 0 || int64(DataSize) != int64(Stride) * NumVerts + 6 * int64(NumTris))
			{
				// Emitter meshes are often stored without their vertices (Vault 111's gear door): only the bounding
				// sphere says where they are. Points through it, facing out.
				if (Radius <= 0.f || !FMath::IsFinite(Radius)) return;
				for (int32 k = 0; k < 128; ++k)
				{
					const FVector3f Dir(Random.GetUnitVector());
					OutPoints.Add(World.Apply(Center + Dir * Radius * FMath::Pow(Random.FRand(), 1.f / 3.f)));
					OutNormals.Add(World.Rotate(Dir).GetSafeNormal());
				}
				return;
			}
			const bool bFull = (uint32(Desc >> 44) & VA_FullPrecision) != 0;
			const uint8* Verts = R.Peek(int64(Stride) * NumVerts);
			R.Skip(int64(Stride) * NumVerts);
			const uint8* Tris = R.Peek(int64(NumTris) * 6);
			if (!Verts || !Tris) return;
			auto Vertex = [&](uint16 v)
			{
				const uint8* V = Verts + int64(v) * Stride;
				FVector3f P;
				if (bFull) FMemory::Memcpy(&P, V, 12);
				else { uint16 H[3]; FMemory::Memcpy(H, V, 6); P = FVector3f(HalfToFloat(H[0]), HalfToFloat(H[1]), HalfToFloat(H[2])); }
				return World.Apply(P);
			};
			// Area-weighted: pick triangles by area, then a point in each.
			TArray<float> Cumulative;
			float Total = 0;
			for (uint32 t = 0; t < NumTris; ++t)
			{
				uint16 I[3]; FMemory::Memcpy(I, Tris + t * 6, 6);
				const bool bOk = I[0] < NumVerts && I[1] < NumVerts && I[2] < NumVerts;
				Total += bOk ? FVector3f::CrossProduct(Vertex(I[1]) - Vertex(I[0]), Vertex(I[2]) - Vertex(I[0])).Size() * 0.5f : 0.f;
				Cumulative.Add(Total);
			}
			if (Total <= 0) return;
			for (int32 k = 0; k < 256; ++k)
			{
				const float Pick = Random.FRand() * Total;
				const int32 t = FMath::Min(Algo::LowerBound(Cumulative, Pick), int32(NumTris) - 1);
				uint16 I[3]; FMemory::Memcpy(I, Tris + t * 6, 6);
				if (I[0] >= NumVerts || I[1] >= NumVerts || I[2] >= NumVerts) continue;
				const FVector3f A = Vertex(I[0]), Bv = Vertex(I[1]), C = Vertex(I[2]);
				float U = Random.FRand(), V = Random.FRand();
				if (U + V > 1) { U = 1 - U; V = 1 - V; }
				OutPoints.Add(A + (Bv - A) * U + (C - A) * V);
				OutNormals.Add(FVector3f::CrossProduct(Bv - A, C - A).GetSafeNormal());
			}
		}

		/** A NiParticleSystem and its modifiers (nif.xml, Fallout 4 layouts). False if it can't be read. */
		bool ReadParticleSystem(int32 Index, int32 WalkPart)
		{
			const FBlock& B = Blocks[Index];
			FNifReader R(Bytes, B.Offset, B.Offset + B.Size);
			FNifParticleSystem P;
			int32 Controller = -1;
			P.Name = ReadObjectNet(R, &Controller);
			uint32 Flags = 0;
			ReadAvObject(R, Flags);
			R.Skip(16);                     // bounding sphere
			R.Get<int32>();                 // skin
			const int32 ShaderRef = R.Get<int32>();
			const int32 AlphaRef = R.Get<int32>();
			R.Get<uint64>();                // vertex desc
			R.Skip(8);                      // LOD distances
			const int32 DataRef = R.Get<int32>();
			P.bWorldSpace = R.Get<uint8>() != 0;
			const uint32 NumModifiers = R.Get<uint32>();
			TArray<int32> Modifiers;
			for (uint32 i = 0; i < NumModifiers && i < 256 && R.Ok(); ++i) Modifiers.Add(R.Get<int32>());
			if (!R.Ok() || (Flags & AV_Hidden)) return false;
			ReadShader(ShaderRef, P.Shader);
			ReadAlpha(AlphaRef, P.Shader);
			P.Part = WalkPart;

			// Particle data: texture frames and aspect.
			if (Blocks.IsValidIndex(DataRef) && Blocks[DataRef].Type.Contains(TEXT("PSysData")))
			{
				FNifReader D(Bytes, Blocks[DataRef].Offset, Blocks[DataRef].Offset + Blocks[DataRef].Size);
				D.Skip(4 + 2 + 1 + 1 + 1);  // group id, max vertices, keep / compress flags, has vertices
				D.Skip(2 + 4 + 1 + 16 + 1 + 2 + 4); // data flags, material CRC, has normals, bound, has colours, consistency, additional data
				D.Skip(1 + 2 + 1 + 1 + 1 + 1 + 1); // has radii, active count, has sizes / rotations / angles / axes / texture indices
				const uint32 NumFrames = D.Get<uint32>();
				for (uint32 f = 0; f < NumFrames && f < 1024 && D.Ok(); ++f)
				{
					FVector4f Frame; Frame.X = D.Get<float>(); Frame.Y = D.Get<float>(); Frame.Z = D.Get<float>(); Frame.W = D.Get<float>();
					P.Frames.Add(Frame);
				}
				P.AspectRatio = D.Get<float>();
				const uint16 AspectFlags = D.Get<uint16>();
				P.bVelocityAligned = (AspectFlags & 1) != 0;
				if (!D.Ok() || !FMath::IsFinite(P.AspectRatio) || P.AspectRatio <= 0) { P.Frames.Reset(); P.AspectRatio = 1; P.bVelocityAligned = false; }
			}

			FRandomStream Random(Index * 7919 + 17);
			bool bHasEmitter = false;
			FString EmitterName;
			for (const int32 M : Modifiers)
			{
				if (!Blocks.IsValidIndex(M)) continue;
				const FString& T = Blocks[M].Type;
				FNifReader Mr(Bytes, Blocks[M].Offset, Blocks[M].Offset + Blocks[M].Size);
				const FString ModName = GetString(Mr.Get<int32>());
				Mr.Get<uint32>();   // order
				Mr.Get<int32>();    // target
				const bool bModActive = Mr.Get<uint8>() != 0;
				if (!Mr.Ok()) continue;
				auto ReadEmitter = [&]()
				{
					P.Speed = Mr.Get<float>(); P.SpeedVariation = Mr.Get<float>();
					P.Declination = Mr.Get<float>(); P.DeclinationVariation = Mr.Get<float>();
					P.PlanarAngle = Mr.Get<float>(); P.PlanarAngleVariation = Mr.Get<float>();
					P.Color.R = Mr.Get<float>(); P.Color.G = Mr.Get<float>(); P.Color.B = Mr.Get<float>(); P.Color.A = Mr.Get<float>();
					P.Radius = Mr.Get<float>(); P.RadiusVariation = Mr.Get<float>();
					P.LifeSpan = Mr.Get<float>(); P.LifeSpanVariation = Mr.Get<float>();
					EmitterName = ModName;
				};
				auto ReadVec = [&]() { FVector3f V; V.X = Mr.Get<float>(); V.Y = Mr.Get<float>(); V.Z = Mr.Get<float>(); return V; };
				if (T == TEXT("NiPSysBoxEmitter") || T == TEXT("NiPSysSphereEmitter") || T == TEXT("NiPSysCylinderEmitter"))
				{
					if (bHasEmitter) continue;
					ReadEmitter();
					const int32 Object = Mr.Get<int32>();
					if (T == TEXT("NiPSysBoxEmitter")) { P.Shape = FNifParticleSystem::Box; P.Extent = ReadVec(); }
					else if (T == TEXT("NiPSysSphereEmitter")) { P.Shape = FNifParticleSystem::Sphere; P.Extent.X = Mr.Get<float>(); }
					else { P.Shape = FNifParticleSystem::Cylinder; P.Extent.X = Mr.Get<float>(); P.Extent.Y = Mr.Get<float>(); }
					if (!Mr.Ok()) return false;
					int32 Part = INDEX_NONE;
					P.Emitter = ToTransform(FrameInPart(Object, Part));
					P.Part = Part;
					bHasEmitter = true;
				}
				else if (T == TEXT("NiPSysMeshEmitter"))
				{
					if (bHasEmitter) continue;
					ReadEmitter();
					const uint32 NumMeshes = Mr.Get<uint32>();
					TArray<int32> Meshes;
					for (uint32 i = 0; i < NumMeshes && i < 64 && Mr.Ok(); ++i) Meshes.Add(Mr.Get<int32>());
					P.VelocityType = uint8(Mr.Get<uint32>());
					Mr.Get<uint32>();   // emission type (surface points are used for all)
					P.EmissionAxis = ReadVec();
					if (!Mr.Ok()) return false;
					P.Shape = FNifParticleSystem::Mesh;
					// Into the frame of the part the first mesh is on.
					int32 Part = INDEX_NONE;
					FNifXform ToPart;
					if (Meshes.Num() > 0)
					{
						const int32* ParentNode = ChildParent.Find(Meshes[0]);
						const FNifXform InPart = ParentNode ? FrameInPart(*ParentNode, Part) : FNifXform();
						const FNifXform World = ParentNode && NodeWorld[*ParentNode].IsSet() ? *NodeWorld[*ParentNode] : FNifXform();
						ToPart = InPart.Compose(Inverse(World));
					}
					for (const int32 Mesh : Meshes) SampleEmitterMesh(Mesh, P.Points, P.PointNormals, Random);
					for (FVector3f& Point : P.Points) Point = ToPart.Apply(Point);
					for (FVector3f& Normal : P.PointNormals) Normal = ToPart.Rotate(Normal).GetSafeNormal();
					P.Part = Part;
					if (P.Points.IsEmpty()) return false;
					bHasEmitter = true;
				}
				else if (!bModActive)
				{
					continue;
				}
				else if (T == TEXT("NiPSysGravityModifier"))
				{
					const int32 Object = Mr.Get<int32>();
					const FVector3f Axis = ReadVec();
					Mr.Get<float>();    // decay
					const float Strength = Mr.Get<float>();
					const uint32 Force = Mr.Get<uint32>();
					Mr.Skip(8);         // turbulence, turbulence scale
					const bool bWorldAligned = Mr.Get<uint8>() != 0;
					if (!Mr.Ok() || Force != 0) continue;
					// Planar: a constant pull against the axis (the axis points "up" from the pull).
					const FVector3f Dir = bWorldAligned || !NodeWorld.IsValidIndex(Object) || !NodeWorld[Object].IsSet() ? Axis : NodeWorld[Object]->Rotate(Axis);
					P.Acceleration -= Dir.GetSafeNormal() * Strength;
				}
				else if (T == TEXT("NiPSysDragModifier"))
				{
					Mr.Get<int32>(); ReadVec();
					const float Percentage = Mr.Get<float>();
					if (Mr.Ok()) P.Drag = FMath::Clamp(P.Drag + Percentage, 0.f, 1.f);
				}
				else if (T == TEXT("NiPSysGrowFadeModifier"))
				{
					P.GrowTime = Mr.Get<float>(); Mr.Get<uint16>();
					P.FadeTime = Mr.Get<float>();
				}
				else if (T == TEXT("NiPSysRotationModifier"))
				{
					P.RotationSpeed = Mr.Get<float>(); P.RotationSpeedVariation = Mr.Get<float>();
					P.RotationAngle = Mr.Get<float>(); P.RotationAngleVariation = Mr.Get<float>();
					P.bRandomRotationSign = Mr.Get<uint8>() != 0;
				}
				else if (T == TEXT("BSPSysSimpleColorModifier"))
				{
					P.FadeIn = Mr.Get<float>(); P.FadeOut = Mr.Get<float>();
					P.Color1End = Mr.Get<float>(); P.Color1Start = Mr.Get<float>();
					P.Color2End = Mr.Get<float>(); P.Color2Start = Mr.Get<float>();
					for (FLinearColor& C : P.Colors) { C.R = Mr.Get<float>(); C.G = Mr.Get<float>(); C.B = Mr.Get<float>(); C.A = Mr.Get<float>(); }
					P.bSimpleColor = Mr.Ok();
				}
				else if (T == TEXT("BSPSysScaleModifier"))
				{
					const uint32 Num = Mr.Get<uint32>();
					for (uint32 i = 0; i < Num && i < 1024 && Mr.Ok(); ++i) P.Scales.Add(Mr.Get<float>());
					if (!Mr.Ok()) P.Scales.Reset();
				}
				else if (T == TEXT("BSPSysSubTexModifier"))
				{
					P.StartFrame = Mr.Get<float>(); P.StartFrameFudge = Mr.Get<float>(); P.EndFrame = Mr.Get<float>();
					P.LoopStartFrame = Mr.Get<float>(); P.LoopStartFrameFudge = Mr.Get<float>();
					P.FrameCount = Mr.Get<float>(); P.FrameCountFudge = Mr.Get<float>();
					P.bAnimateFrames = Mr.Ok();
				}
			}
			if (!bHasEmitter) return false;

			// Its own emitter controller: what it does when no sequence drives it.
			for (int32 C = Controller, Guard = 0; Blocks.IsValidIndex(C) && Guard < 64; ++Guard)
			{
				FNifReader Cr(Bytes, Blocks[C].Offset, Blocks[C].Offset + Blocks[C].Size);
				const int32 Next = Cr.Get<int32>();
				const FString& T = Blocks[C].Type;
				if (T == TEXT("NiPSysEmitterCtlr") || T == TEXT("BSPSysMultiTargetEmitterCtlr"))
				{
					Cr.Get<uint16>(); Cr.Get<float>(); Cr.Get<float>();   // flags, frequency, phase
					P.IdleStart = Cr.Get<float>(); P.IdleStop = Cr.Get<float>();
					Cr.Get<int32>();
					const int32 Rate = Cr.Get<int32>();
					Cr.Get<int32>();    // modifier name
					const int32 Visibility = Cr.Get<int32>();
					if (Cr.Ok())
					{
						// Blend interpolators: run by sequences (a door's stages), quiet until one plays.
						ReadFloatKeyList(Rate, P.Idle.BirthRate);
						ReadBoolKeyList(Visibility, P.Idle.Active);
						P.BirthRate = P.Idle.BirthRate.Num() ? P.Idle.BirthRate[0].Value : 0.f;
						P.bActive = P.Idle.BirthRate.Num() > 0 && (P.Idle.Active.IsEmpty() || P.Idle.Active.ContainsByPredicate([](const TPair<float, bool>& K) { return K.Value; }));
					}
					break;
				}
				C = Next;
			}
			Out.Particles.Add(MoveTemp(P));
			return true;
		}

		void ReadTextKeys(int32 Index, TArray<TPair<float, FString>>& OutKeys) const
		{
			if (!Blocks.IsValidIndex(Index) || Blocks[Index].Type != TEXT("NiTextKeyExtraData"))
			{
				return;
			}
			FNifReader R(Bytes, Blocks[Index].Offset, Blocks[Index].Offset + Blocks[Index].Size);
			R.Get<int32>(); // name
			const uint32 Num = R.Get<uint32>();
			for (uint32 k = 0; k < Num && k < 4096 && R.Ok(); ++k)
			{
				const float Time = R.Get<float>();
				const FString Text = GetString(R.Get<int32>());
				if (R.Ok()) OutKeys.Add({ Time, Text });
			}
		}

		void ReadTransformSequences()
		{
			for (const FBlock& B : Blocks)
			{
				if (B.Type != TEXT("NiControllerSequence"))
				{
					continue;
				}
				FNifReader R(Bytes, B.Offset, B.Offset + B.Size);
				FNifSequence Sequence;
				Sequence.Name = GetString(R.Get<int32>());
				const uint32 NumBlocks = R.Get<uint32>();
				R.Get<uint32>(); // array grow-by
				if (!R.Ok() || NumBlocks > 4096)
				{
					continue;
				}
				TArray<TPair<FString, FNifTrack>> Tracks;
				TMap<FString, FNifEmitterTrack> Emitters;
				for (uint32 i = 0; i < NumBlocks && R.Ok(); ++i)
				{
					const int32 Interpolator = R.Get<int32>();
					const int32 Controller = R.Get<int32>();
					R.Get<uint8>();    // priority
					const FString Node = GetString(R.Get<int32>());
					R.Get<int32>();    // property type
					const FString ControllerType = GetString(R.Get<int32>());
					R.Get<int32>();    // controller id (the emitter modifier's name)
					const FString InterpolatorId = GetString(R.Get<int32>());
					// A particle system's emitter: its birth rate and on/off keys.
					if (!Node.IsEmpty() && (ControllerType == TEXT("NiPSysEmitterCtlr") || ControllerType == TEXT("BSPSysMultiTargetEmitterCtlr")))
					{
						FNifEmitterTrack& Emitter = Emitters.FindOrAdd(Node);
						if (InterpolatorId == TEXT("BirthRate")) ReadFloatKeyList(Interpolator, Emitter.BirthRate);
						else if (InterpolatorId == TEXT("EmitterActive")) ReadBoolKeyList(Interpolator, Emitter.Active);
						continue;
					}
					// A node shown and hidden (NiVisController): its track's visibility keys.
					if (!Node.IsEmpty() && ControllerType == TEXT("NiVisController"))
					{
						TArray<TPair<float, bool>> Keys;
						ReadBoolKeyList(Interpolator, Keys);
						if (Keys.IsEmpty()) continue;
						TPair<FString, FNifTrack>* Existing = Tracks.FindByPredicate([&](const TPair<FString, FNifTrack>& T) { return T.Key == Node; });
						if (!Existing) Existing = &Tracks.Emplace_GetRef(Node, FNifTrack());
						Existing->Value.Visible = MoveTemp(Keys);
						continue;
					}
					// A shape's texture offset stepped by the sequence (a TV's picture: frames of an atlas, each news line
					// its own run of them). The shape is moved to a part of its own so its offset can follow the keys.
					if (!Node.IsEmpty() && (ControllerType == TEXT("BSEffectShaderPropertyFloatController") || ControllerType == TEXT("BSLightingShaderPropertyFloatController")))
					{
						const uint32 Variable = ShaderControllerVariable(Controller);
						const bool bEffect = ControllerType == TEXT("BSEffectShaderPropertyFloatController");
						const bool bU = Variable == (bEffect ? 6u : 20u), bV = Variable == (bEffect ? 8u : 22u);
						if (!bU && !bV) continue;
						TArray<TPair<float, float>> Keys;
						ReadFloatKeyList(Interpolator, Keys);
						if (Keys.IsEmpty()) continue;
						TPair<FString, FNifTrack>* Existing = Tracks.FindByPredicate([&](const TPair<FString, FNifTrack>& T) { return T.Key == Node; });
						if (!Existing) Existing = &Tracks.Emplace_GetRef(Node, FNifTrack());
						(bU ? Existing->Value.UOffset : Existing->Value.VOffset) = MoveTemp(Keys);
						continue;
					}
					if (!Blocks.IsValidIndex(Interpolator) || Blocks[Interpolator].Type != TEXT("NiTransformInterpolator") || Node.IsEmpty())
					{
						continue;
					}
					const FBlock& I = Blocks[Interpolator];
					FNifReader IR(Bytes, I.Offset, I.Offset + I.Size);
					// Pose (translation, rotation w x y z, scale; +-FLT_MAX where unset): the value when there are no keys.
					FVector3f PoseT;
					PoseT.X = IR.Get<float>(); PoseT.Y = IR.Get<float>(); PoseT.Z = IR.Get<float>();
					const float W = IR.Get<float>(), X = IR.Get<float>(), Y = IR.Get<float>(), Z = IR.Get<float>();
					const float PoseS = IR.Get<float>();
					const int32 Data = IR.Get<int32>();
					FNifTrack Track;
					if (!IR.Ok())
					{
						continue;
					}
					if (Data >= 0)
					{
						ReadTransformData(Data, Track);
					}
					// Channels without keys hold the interpolator's pose (Vault 111's walkway in Stage1 / Stage3 has no data
					// at all; its gear door's Stage3 keys only turn it, the pose keeps it rolled aside).
					constexpr float Unset = 3.0e38f;
					if (Track.Translations.IsEmpty() && FMath::Abs(PoseT.X) < Unset) Track.Translations.Add({ 0.f, PoseT });
					const FQuat4f Q(X, Y, Z, W);
					if (Track.Rotations.IsEmpty() && FMath::Abs(W) < Unset && !Q.ContainsNaN() && Q.SizeSquared() > 0.25f) Track.Rotations.Add({ 0.f, Q.GetNormalized() });
					if (Track.Scales.IsEmpty() && FMath::Abs(PoseS) < Unset) Track.Scales.Add({ 0.f, PoseS });
					if (Track.Rotations.Num() || Track.Translations.Num() || Track.Scales.Num())
					{
						if (TPair<FString, FNifTrack>* Existing = Tracks.FindByPredicate([&](const TPair<FString, FNifTrack>& T) { return T.Key == Node; }))
						{
							Track.Visible = MoveTemp(Existing->Value.Visible);
							Existing->Value = MoveTemp(Track);
						}
						else Tracks.Add({ Node, MoveTemp(Track) });
					}
				}
				R.Get<float>();  // weight
				ReadTextKeys(R.Get<int32>(), Sequence.TextKeys);
				Sequence.Cycle = R.Get<uint32>();
				R.Get<float>();  // frequency
				Sequence.StartTime = R.Get<float>();
				Sequence.StopTime = R.Get<float>();
				if (!R.Ok() || (Tracks.Num() == 0 && Emitters.Num() == 0))
				{
					continue;
				}
				for (const auto& Pair : Tracks)
				{
					AnimatedNodes.Add(Pair.Key);
					if (Pair.Value.Visible.Num()) VisibilityKeyedNodes.Add(Pair.Key);
				}
				PendingSequences.Add({ MoveTemp(Sequence), MoveTemp(Tracks) });
				PendingEmitters.Add(MoveTemp(Emitters));
			}
		}

		/** After the walk: point tracks at parts; drop tracks whose node wasn't drawn. */
		void ResolveTracks()
		{
			for (int32 q = 0; q < PendingSequences.Num(); ++q)
			{
				auto& Pending = PendingSequences[q];
				FNifSequence& Sequence = Pending.Key;
				for (auto& Pair : Pending.Value)
				{
					if (const int32* Part = PartByName.Find(Pair.Key))
					{
						Pair.Value.Part = *Part;
						Sequence.Tracks.Add(MoveTemp(Pair.Value));
					}
				}
				for (TPair<FString, FNifEmitterTrack>& Pair : PendingEmitters[q])
				{
					const int32 System = Out.Particles.IndexOfByPredicate([&](const FNifParticleSystem& P) { return P.Name == Pair.Key; });
					if (System == INDEX_NONE) continue;
					Pair.Value.System = System;
					Sequence.Emitters.Add(MoveTemp(Pair.Value));
				}
				if (Sequence.Tracks.Num() > 0 || Sequence.Emitters.Num() > 0)
				{
					Out.Sequences.Add(MoveTemp(Sequence));
				}
			}
		}

		/** NiAVObject after NiObjectNET: flags, transform, collision. */
		static FNifXform ReadAvObject(FNifReader& R, uint32& OutFlags)
		{
			FNifXform X;
			OutFlags = R.Get<uint32>();
			X.T.X = R.Get<float>(); X.T.Y = R.Get<float>(); X.T.Z = R.Get<float>();
			for (int32 i = 0; i < 3; ++i)
				for (int32 j = 0; j < 3; ++j)
					X.M[i][j] = R.Get<float>();
			X.S = R.Get<float>();
			R.Get<int32>(); // collision
			return X;
		}

		/** A plain-valued extra data block (see FNifNode::FExtraData); false for other blocks. */
		bool ReadExtraData(int32 Index, FNifNode::FExtraData& OutData) const
		{
			if (!Blocks.IsValidIndex(Index)) return false;
			const FString& Type = Blocks[Index].Type;
			FNifReader R(Bytes, Blocks[Index].Offset, Blocks[Index].Offset + Blocks[Index].Size);
			OutData.Name = GetString(R.Get<int32>());
			auto Count = [&R]() { const uint32 N = R.Get<uint32>(); return R.Ok() && N <= 4096 ? N : 0u; };
			if (Type == TEXT("NiBooleanExtraData")) { OutData.Kind = 'b'; OutData.Ints.Add(R.Get<uint8>()); }
			else if (Type == TEXT("NiIntegerExtraData") || Type == TEXT("BSXFlags")) { OutData.Kind = 'i'; OutData.Ints.Add(int32(R.Get<uint32>())); }
			else if (Type == TEXT("NiFloatExtraData")) { OutData.Kind = 'f'; OutData.Floats.Add(R.Get<float>()); }
			else if (Type == TEXT("NiStringExtraData")) { OutData.Kind = 's'; OutData.Strings.Add(GetString(R.Get<int32>())); }
			else if (Type == TEXT("NiIntegersExtraData")) { OutData.Kind = 'I'; for (uint32 i = 0, N = Count(); i < N && R.Ok(); ++i) OutData.Ints.Add(int32(R.Get<uint32>())); }
			else if (Type == TEXT("NiFloatsExtraData")) { OutData.Kind = 'F'; for (uint32 i = 0, N = Count(); i < N && R.Ok(); ++i) OutData.Floats.Add(R.Get<float>()); }
			else if (Type == TEXT("NiStringsExtraData"))
			{
				OutData.Kind = 'S';
				for (uint32 i = 0, N = Count(); i < N && R.Ok(); ++i)
				{
					const uint32 Length = R.Get<uint32>();
					if (!R.Ok() || Length > 4096) break;
					FString Text;
					for (uint32 c2 = 0; c2 < Length; ++c2) Text.AppendChar(TCHAR(R.Get<uint8>()));
					OutData.Strings.Add(MoveTemp(Text));
				}
			}
			else return false;
			return R.Ok();
		}

		/** An "AttachT" strings extra data's named node ("NamedNode&Pelvis" -> "Pelvis"), else "". */
		FString ReadAttachT(int32 Index) const
		{
			// "Prn": the bone a held object (an animation object, a weapon) hangs from, by name ("ArmPalm|0", "WEAPON").
			if (Blocks.IsValidIndex(Index) && Blocks[Index].Type == TEXT("NiStringExtraData"))
			{
				FNifReader S(Bytes, Blocks[Index].Offset, Blocks[Index].Offset + Blocks[Index].Size);
				if (GetString(S.Get<int32>()) != TEXT("Prn")) return FString();
				const FString Value = GetString(S.Get<int32>());
				return S.Ok() ? Value : FString();
			}
			if (!Blocks.IsValidIndex(Index) || Blocks[Index].Type != TEXT("NiStringsExtraData")) return FString();
			FNifReader R(Bytes, Blocks[Index].Offset, Blocks[Index].Offset + Blocks[Index].Size);
			if (GetString(R.Get<int32>()) != TEXT("AttachT")) return FString();
			const uint32 Num = R.Get<uint32>();
			for (uint32 i = 0; i < Num && R.Ok() && i < 16; ++i)
			{
				const uint32 Length = R.Get<uint32>();
				if (!R.Ok() || Length > 1024) return FString();
				FString Text;
				for (uint32 c = 0; c < Length; ++c) Text.AppendChar(TCHAR(R.Get<uint8>()));
				static const FString Named(TEXT("NamedNode&"));
				if (Text.StartsWith(Named)) return Text.Mid(Named.Len());
			}
			return FString();
		}

		/** A block's place among its nearest BSOrderedNode ancestor's children (the branch it's in), or INDEX_NONE. */
		int32 OrderedDrawIndex(int32 Block) const
		{
			int32 Child = Block;
			for (int32 Depth = 0; Depth < 256; ++Depth)
			{
				const int32* Parent = ChildParent.Find(Child);
				if (!Parent || !Blocks.IsValidIndex(*Parent)) return INDEX_NONE;
				if (Blocks[*Parent].Type == TEXT("BSOrderedNode"))
				{
					FNifReader R(Bytes, Blocks[*Parent].Offset, Blocks[*Parent].Offset + Blocks[*Parent].Size);
					R.Get<int32>(); // name
					const uint32 NumExtra = R.Get<uint32>();
					R.Skip(int64(NumExtra) * 4);
					R.Get<int32>(); // controller
					uint32 Flags = 0;
					ReadAvObject(R, Flags);
					const uint32 NumChildren = R.Get<uint32>();
					for (uint32 i = 0; i < NumChildren && R.Ok() && i < 100000; ++i)
					{
						if (R.Get<int32>() == Child) return int32(i);
					}
					return INDEX_NONE;
				}
				Child = *Parent;
			}
			return INDEX_NONE;
		}

		static bool IsNodeType(const FString& T)
		{
			return T.EndsWith(TEXT("Node")) || T == TEXT("BSDamageStage") || T == TEXT("BSBlastNode");
		}

		static bool IsShapeType(const FString& T)
		{
			return T == TEXT("BSTriShape") || T == TEXT("BSMeshLODTriShape") || T == TEXT("BSSubIndexTriShape") || T == TEXT("BSDynamicTriShape");
		}

		/** Every node's frame in mesh space as the file poses it (the root's own transform dropped, as in Walk), for skinning. */
		void ComputeNodeWorlds(int32 Index, const FNifXform& Parent, bool bRoot = false, int32 Depth = 0, int32 ParentNode = INDEX_NONE)
		{
			if (!Blocks.IsValidIndex(Index) || !IsNodeType(Blocks[Index].Type) || Depth > 256 || NodeWorld[Index].IsSet())
			{
				return;
			}
			FNifReader R(Bytes, Blocks[Index].Offset, Blocks[Index].Offset + Blocks[Index].Size);
			const FString Name = GetString(R.Get<int32>());
			const uint32 NumExtra = R.Get<uint32>();
			FString AttachTo;
			TArray<FNifNode::FExtraData> Extra;
			for (uint32 e = 0; e < NumExtra && R.Ok() && e < 256; ++e)
			{
				const int32 ExtraIndex = R.Get<int32>();
				const FString Attach = ReadAttachT(ExtraIndex);
				if (!Attach.IsEmpty()) AttachTo = Attach;
				if (FNifNode::FExtraData X; ReadExtraData(ExtraIndex, X)) Extra.Add(MoveTemp(X));
			}
			R.Get<int32>(); // controller
			uint32 Flags = 0;
			const FNifXform Local = ReadAvObject(R, Flags);
			const FNifXform World = bRoot ? FNifXform() : Parent.Compose(Local);
			NodeWorld[Index] = World;
			NodeIndexByName.FindOrAdd(Name, Index);
			NodeNames.FindOrAdd(Index, Name);
			const int32 Node = Out.Nodes.Num();
			FNifNode& Added = Out.Nodes.AddDefaulted_GetRef();
			Added.Name = Name;
			Added.Parent = ParentNode;
			Added.Local = bRoot ? FNifTransform() : ToTransform(Local);
			Added.World = ToTransform(World);
			Added.AttachTo = AttachTo;
			Added.ExtraData = MoveTemp(Extra);
			const uint32 NumChildren = R.Get<uint32>();
			for (uint32 i = 0; i < NumChildren && R.Ok() && i < 100000; ++i)
			{
				const int32 Child = R.Get<int32>();
				if (Blocks.IsValidIndex(Child)) ChildParent.FindOrAdd(Child, Index);
				if (Blocks.IsValidIndex(Child) && IsNodeType(Blocks[Child].Type) && !NodeWorld[Child].IsSet()) NodeParent.Add(Child, Index);
				ComputeNodeWorlds(Child, World, false, Depth + 1, Node);
			}
		}

		/**
		 * A skinned shape's bones: for each, skin space -> mesh space (the bone's posed frame after its skin-to-bone
		 * transform from BSSkin::BoneData). Empty if the shape isn't skinned or the data doesn't add up.
		 */
		TArray<FNifXform> ReadSkin(int32 SkinRef, TArray<int32>* OutBoneNodes = nullptr) const
		{
			TArray<FNifXform> Bones;
			if (!Blocks.IsValidIndex(SkinRef) || Blocks[SkinRef].Type != TEXT("BSSkin::Instance"))
			{
				return Bones;
			}
			FNifReader R(Bytes, Blocks[SkinRef].Offset, Blocks[SkinRef].Offset + Blocks[SkinRef].Size);
			R.Get<int32>(); // skeleton root
			const int32 DataRef = R.Get<int32>();
			const uint32 NumBones = R.Get<uint32>();
			TArray<int32> BoneRefs;
			for (uint32 i = 0; i < NumBones && R.Ok() && i < 1024; ++i) BoneRefs.Add(R.Get<int32>());
			if (!R.Ok() || !Blocks.IsValidIndex(DataRef) || Blocks[DataRef].Type != TEXT("BSSkin::BoneData"))
			{
				return Bones;
			}
			FNifReader D(Bytes, Blocks[DataRef].Offset, Blocks[DataRef].Offset + Blocks[DataRef].Size);
			if (D.Get<uint32>() != uint32(BoneRefs.Num()))
			{
				return Bones;
			}
			for (const int32 Bone : BoneRefs)
			{
				D.Skip(16); // bounding sphere
				FNifXform SkinToBone;
				for (int32 i = 0; i < 3; ++i)
					for (int32 j = 0; j < 3; ++j)
						SkinToBone.M[i][j] = D.Get<float>();
				SkinToBone.T.X = D.Get<float>(); SkinToBone.T.Y = D.Get<float>(); SkinToBone.T.Z = D.Get<float>();
				SkinToBone.S = D.Get<float>();
				if (!D.Ok() || !NodeWorld.IsValidIndex(Bone) || !NodeWorld[Bone].IsSet())
				{
					Bones.Reset();
					return Bones;
				}
				Bones.Add(NodeWorld[Bone]->Compose(SkinToBone));
			}
			if (OutBoneNodes) *OutBoneNodes = BoneRefs;
			return Bones;
		}

		/** The moving part a node is in (itself or its nearest moving ancestor), or INDEX_NONE. */
		int32 PartOfNode(int32 Node) const
		{
			for (int32 Depth = 0; Node != INDEX_NONE && Depth < 256; ++Depth)
			{
				const FString* Name = NodeNames.Find(Node);
				if (const int32* Part = Name ? PartByName.Find(*Name) : nullptr) return *Part;
				const int32* Parent = NodeParent.Find(Node);
				Node = Parent ? *Parent : INDEX_NONE;
			}
			return INDEX_NONE;
		}

		/** Whether a node or any of its ancestors is moved by a sequence. */
		bool NodeMoves(int32 Node) const
		{
			for (int32 Depth = 0; Node != INDEX_NONE && Depth < 256; ++Depth)
			{
				const FString* Name = NodeNames.Find(Node);
				if (Name && AnimatedNodes.Contains(*Name)) return true;
				const int32* Parent = NodeParent.Find(Node);
				Node = Parent ? *Parent : INDEX_NONE;
			}
			return false;
		}

		static FNifXform Inverse(const FNifXform& X)
		{
			FNifXform Out;
			for (int32 i = 0; i < 3; ++i)
				for (int32 j = 0; j < 3; ++j)
					Out.M[i][j] = X.M[j][i];
			Out.S = X.S != 0.f ? 1.f / X.S : 1.f;
			Out.T = -Out.Rotate(X.T) * Out.S;
			return Out;
		}

		/** Parent: the parent's frame relative to the enclosing part's frame (or mesh space when Part is INDEX_NONE). */
		void Walk(int32 Index, const FNifXform& Parent, int32 Part, bool bRoot = false)
		{
			if (!Blocks.IsValidIndex(Index) || Visited[Index])
			{
				return;
			}
			Visited[Index] = true;
			const FBlock& B = Blocks[Index];
			FNifReader R(Bytes, B.Offset, B.Offset + B.Size);

			if (IsNodeType(B.Type))
			{
				const FString Name = ReadObjectNet(R);
				uint32 Flags = 0;
				const FNifXform Local = bRoot ? (ReadAvObject(R, Flags), FNifXform()) : ReadAvObject(R, Flags);
				FNifXform World = Parent.Compose(Local);
				// Hidden nodes aren't drawn, unless a sequence's visibility keys show them (they start hidden).
				const bool bHiddenNode = (Flags & AV_Hidden) != 0;
				if (!R.Ok() || (bHiddenNode && !VisibilityKeyedNodes.Contains(Name)) || Name.StartsWith(TEXT("EditorMarker"), ESearchCase::IgnoreCase))
				{
					return;
				}
				// A node an Open/Close sequence moves starts a part: its subtree is stored in its own frame.
				if (AnimatedNodes.Contains(Name))
				{
					Part = AddPart(Name, Part, Parent, Local);
					Out.Parts[Part].bStartsHidden = bHiddenNode;
					World = FNifXform();
				}
				const uint32 NumChildren = R.Get<uint32>();
				TArray<int32> Children;
				for (uint32 i = 0; i < NumChildren && R.Ok() && i < 100000; ++i) Children.Add(R.Get<int32>());
				// An add-on node: the ADDN index after the children (then a flags byte).
				if (B.Type == TEXT("BSValueNode") && R.Ok())
				{
					const int32 Value = R.Get<int32>();
					if (R.Ok()) Out.AddOnNodes.Add({ Name, Value, ToTransform(World), Part });
				}
				// Switch and LOD nodes show one child at a time: take the first.
				if ((B.Type == TEXT("NiSwitchNode") || B.Type == TEXT("NiLODNode")) && Children.Num() > 1)
				{
					Children.SetNum(1);
				}
				const bool bBillboard = B.Type == TEXT("NiBillboardNode");
				BillboardDepth += bBillboard ? 1 : 0;
				for (const int32 Child : Children)
				{
					Walk(Child, World, Part);
				}
				BillboardDepth -= bBillboard ? 1 : 0;
			}
			else if (IsShapeType(B.Type))
			{
				ReadShape(B, R, Parent, Part, bRoot);
			}
			else if (B.Type == TEXT("NiParticleSystem") || B.Type == TEXT("BSStripParticleSystem"))
			{
				// Read after the walk, once every moving part (an emitter may ride one) exists.
				PendingParticles.Add({ Index, Part });
			}
			else
			{
				Out.SkippedBlocks.FindOrAdd(B.Type)++;
			}
		}

		void ReadShape(const FBlock& B, FNifReader& R, const FNifXform& Parent, int32 Part, bool bRoot = false)
		{
			FNifShape Shape;
			Shape.Name = ReadObjectNet(R);
			uint32 Flags = 0;
			const FNifXform Local = bRoot ? (ReadAvObject(R, Flags), FNifXform()) : ReadAvObject(R, Flags);
			FNifXform World = Parent.Compose(Local);
			if (AnimatedNodes.Contains(Shape.Name))
			{
				Part = AddPart(Shape.Name, Part, Parent, Local);
				World = FNifXform();
			}
			Shape.Part = Part;
			Shape.DrawOrder = OrderedDrawIndex(int32(&B - Blocks.GetData()));
			R.Skip(16);                                 // bounding sphere
			const int32 SkinRef = R.Get<int32>();
			const int32 ShaderRef = R.Get<int32>();
			const int32 AlphaRef = R.Get<int32>();
			const uint64 Desc = R.Get<uint64>();
			const uint32 NumTris = R.Get<uint32>();
			const uint16 NumVerts = R.Get<uint16>();
			const uint32 DataSize = R.Get<uint32>();
			if (!R.Ok() || (Flags & AV_Hidden))
			{
				return;
			}

			const uint32 Attributes = uint32(Desc >> 44);
			const int32 Stride = int32(Desc & 0xF) * 4;
			const int32 UVOffset = int32((Desc >> 8) & 0xF) * 4;
			const int32 NormalOffset = int32((Desc >> 16) & 0xF) * 4;
			const int32 ColorOffset = int32((Desc >> 24) & 0xF) * 4;
			const int32 SkinOffset = int32((Desc >> 28) & 0xF) * 4;
			// Skinned (outside moving parts): posed by its bones as the file has them, the way the game draws it at
			// rest. The raw vertices are in the modelling pose, which can differ (Vault 111's gear door walkway).
			TArray<int32> BoneNodes;
			const TArray<FNifXform> SkinBones = (Attributes & VA_Skinned) && Part == INDEX_NONE && SkinOffset + 12 <= Stride
				? ReadSkin(SkinRef, &BoneNodes) : TArray<FNifXform>();
			// On bones that animate: read once every moving part exists, then split into rigid pieces (SplitSkinned).
			const bool bMovingSkin = CVarSkinMoving.GetValueOnAnyThread() && SkinBones.Num() > 0 && BoneNodes.ContainsByPredicate([this](int32 Node) { return NodeMoves(Node); });
			const bool bSplit = bMovingSkin && CVarSplitSkinned.GetValueOnAnyThread();
			if (bMovingSkin && !bSplitPass)
			{
				DeferredSkinned.Add({ int32(&B - Blocks.GetData()), Parent, Part, bRoot });
				return;
			}
			TArray<uint8> Dominant;
			if (bSplit) Dominant.SetNumZeroed(NumVerts);
			// Part of each skin bone (the moving part its node is in, or mesh space).
			TArray<int32> BonePart;
			if (bMovingSkin && !bSplit)
			{
				Shape.Skin.SetNum(NumVerts);
				for (const int32 Node : BoneNodes) BonePart.Add(PartOfNode(Node));
			}
			if (SkinBones.Num() > 0 && !bSplit && SkinBones.Num() <= 256)
			{
				for (const int32 Node : BoneNodes)
				{
					const FString* Name = NodeNames.Find(Node);
					Shape.Bones.Add(Name ? *Name : FString());
				}
				Shape.BoneWeights.SetNum(NumVerts);
			}
			const bool bFull = (Attributes & VA_FullPrecision) != 0;
			const bool bDynamic = B.Type == TEXT("BSDynamicTriShape");

			if (DataSize == 0 || Stride == 0 || !(Attributes & VA_Vertex) && !bDynamic)
			{
				Out.SkippedBlocks.FindOrAdd(B.Type + TEXT(" (no vertex data)"))++;
				return;
			}
			if (int64(DataSize) != int64(Stride) * NumVerts + 6 * int64(NumTris))
			{
				Out.SkippedBlocks.FindOrAdd(B.Type + TEXT(" (size mismatch)"))++;
				return;
			}

			const uint8* Verts = R.Peek(int64(Stride) * NumVerts);
			R.Skip(int64(Stride) * NumVerts);
			const uint8* Tris = R.Peek(int64(NumTris) * 6);
			R.Skip(int64(NumTris) * 6);
			if (!Verts || !Tris)
			{
				return;
			}

			// BSMeshLODTriShape's three trailing sizes split the triangles into groups for distant LOD; they
			// always add up to NumTris (all 12,587 such shapes in Fallout4 - Meshes.ba2), and up close every
			// group is drawn. The first size is often 0, so it can't be read as "the triangles to draw".
			uint32 FirstTri = 0;
			uint32 DrawTris = NumTris;
			if (const int32 Group = CVarDebugMeshLodGroup.GetValueOnAnyThread(); Group >= 0 && B.Type == TEXT("BSMeshLODTriShape") && B.Size >= 12)
			{
				uint32 Sizes[3];
				FMemory::Memcpy(Sizes, Bytes.GetData() + B.Offset + B.Size - 12, 12);
				if (Group >= 3)
				{
					DrawTris = 0; // 3: hide these shapes altogether
				}
				else if (Sizes[0] + Sizes[1] + Sizes[2] == NumTris)
				{
					for (int32 g = 0; g < Group; ++g) FirstTri += Sizes[g];
					DrawTris = Sizes[Group];
				}
			}
			if (DrawTris == 0)
			{
				return;
			}

			Shape.Positions.SetNumUninitialized(NumVerts);
			Shape.Normals.SetNumUninitialized(NumVerts);
			Shape.UVs.SetNumZeroed(NumVerts);
			if (Attributes & VA_Colors) Shape.Colors.SetNumUninitialized(NumVerts);
			for (int32 i = 0; i < NumVerts; ++i)
			{
				const uint8* V = Verts + int64(i) * Stride;
				FVector3f P;
				if (bFull)
				{
					FMemory::Memcpy(&P, V, 12);
				}
				else
				{
					uint16 H[3];
					FMemory::Memcpy(H, V, 6);
					P = FVector3f(HalfToFloat(H[0]), HalfToFloat(H[1]), HalfToFloat(H[2]));
				}
				FVector3f N(0, 0, 1);
				if ((Attributes & VA_Normal) && NormalOffset + 3 <= Stride)
				{
					N = FVector3f(ByteToUnit(V[NormalOffset]), ByteToUnit(V[NormalOffset + 1]), ByteToUnit(V[NormalOffset + 2]));
				}
				bool bSkinned = false;
				if (SkinBones.Num() > 0)
				{
					uint16 W[4];
					FMemory::Memcpy(W, V + SkinOffset, 8);
					const uint8* Index = V + SkinOffset + 8;
					FVector3f SP = FVector3f::ZeroVector, SN = FVector3f::ZeroVector;
					float Total = 0.f, Strongest = 0.f;
					for (int32 k = 0; k < 4; ++k)
					{
						const float Weight = HalfToFloat(W[k]);
						if (Weight > 0.f && Index[k] < SkinBones.Num())
						{
							if (Weight > Strongest && Dominant.Num()) { Strongest = Weight; Dominant[i] = Index[k]; }
							SP += SkinBones[Index[k]].Apply(P) * Weight;
							SN += SkinBones[Index[k]].Rotate(N) * Weight;
							if (Shape.BoneWeights.Num())
							{
								FNifBoneWeights& BW = Shape.BoneWeights[i];
								BW.Bones[k] = Index[k];
								BW.Weights[k] = Weight;
							}
							Total += Weight;
							if (Shape.Skin.Num())
							{
								// Bones in one part add up.
								FNifSkinWeights& S = Shape.Skin[i];
								const int32 Part = BonePart.IsValidIndex(Index[k]) ? BonePart[Index[k]] : INDEX_NONE;
								for (int32 j = 0; j < 4; ++j)
								{
									if (S.Weights[j] == 0.f || S.Parts[j] == Part)
									{
										S.Parts[j] = int16(Part);
										S.Weights[j] += Weight;
										break;
									}
								}
							}
						}
					}
					if (Total > 0.f)
					{
						if (Shape.Skin.Num())
						{
							for (float& Share : Shape.Skin[i].Weights) Share /= Total;
						}
						if (Shape.BoneWeights.Num())
						{
							for (float& Share : Shape.BoneWeights[i].Weights) Share /= Total;
						}
						Shape.Positions[i] = SP / Total;
						Shape.Normals[i] = SN.GetSafeNormal(UE_SMALL_NUMBER, FVector3f(0, 0, 1));
						bSkinned = true;
					}
					else if (!bSplit && !Shape.Skin.Num())
					{
						// No weight at all (a few in hair made for cloth simulation): its coordinates are still in skin
						// space, so it goes with the first bone rather than staying at the mesh's origin.
						Shape.Positions[i] = SkinBones[0].Apply(P);
						Shape.Normals[i] = SkinBones[0].Rotate(N).GetSafeNormal(UE_SMALL_NUMBER, FVector3f(0, 0, 1));
						if (Shape.BoneWeights.Num())
						{
							Shape.BoneWeights[i].Bones[0] = 0;
							Shape.BoneWeights[i].Weights[0] = 1.f;
						}
						bSkinned = true;
					}
				}
				if (!bSkinned)
				{
					Shape.Positions[i] = World.Apply(P);
					Shape.Normals[i] = World.Rotate(N).GetSafeNormal(UE_SMALL_NUMBER, FVector3f(0, 0, 1));
				}

				if ((Attributes & VA_UV) && UVOffset + 4 <= Stride)
				{
					uint16 H[2];
					FMemory::Memcpy(H, V + UVOffset, 4);
					Shape.UVs[i] = FVector2f(HalfToFloat(H[0]), HalfToFloat(H[1]));
				}
				if ((Attributes & VA_Colors) && ColorOffset + 4 <= Stride)
				{
					Shape.Colors[i] = FColor(V[ColorOffset], V[ColorOffset + 1], V[ColorOffset + 2], V[ColorOffset + 3]);
				}
			}

			// BSDynamicTriShape: full-precision positions follow the triangles.
			if (bDynamic)
			{
				const uint32 DynamicSize = R.Get<uint32>();
				if (R.Ok() && DynamicSize == uint32(NumVerts) * 16)
				{
					for (int32 i = 0; i < NumVerts; ++i)
					{
						FVector3f P;
						P.X = R.Get<float>(); P.Y = R.Get<float>(); P.Z = R.Get<float>(); R.Get<float>();
						Shape.Positions[i] = World.Apply(P);
					}
				}
			}

			Shape.Indices.Reserve(DrawTris * 3);
			for (uint32 t = 0; t < DrawTris; ++t)
			{
				uint16 Idx[3];
				FMemory::Memcpy(Idx, Tris + int64(FirstTri + t) * 6, 6);
				if (Idx[0] >= NumVerts || Idx[1] >= NumVerts || Idx[2] >= NumVerts)
				{
					Out.SkippedBlocks.FindOrAdd(B.Type + TEXT(" (bad index)"))++;
					return;
				}
				Shape.Indices.Append({ Idx[0], Idx[1], Idx[2] });
			}

			ReadShader(ShaderRef, Shape.Shader);
			ReadAlpha(AlphaRef, Shape.Shader);
			if (Shape.Shader.bEffect)
			{
				++Out.NumEffectShapes;
			}
			// Heat haze on a camera-facing card (NiBillboardNode): drawn fixed it's a hard-edged shard in the air (Mr.
			// Handy's thruster), so it isn't drawn until billboards turn to the camera.
			if (BillboardDepth > 0 && Shape.Shader.IsRefraction())
			{
				Out.SkippedBlocks.FindOrAdd(TEXT("billboard refraction"))++;
				return;
			}
			if (bSplit)
			{
				SplitSkinned(Shape, Dominant, BoneNodes);
				return;
			}
			Out.Shapes.Add(MoveTemp(Shape));
		}

		/** A posed skinned shape (mesh space) cut into one shape per moving part its triangles follow, in that part's frame. */
		void SplitSkinned(const FNifShape& Shape, const TArray<uint8>& Dominant, const TArray<int32>& BoneNodes)
		{
			TMap<int32, int32> PieceOfPart;
			TArray<FNifShape> Pieces;
			TArray<TMap<uint32, uint32>> Remap;
			TArray<FNifXform> ToPart;
			for (int32 t = 0; t + 2 < Shape.Indices.Num(); t += 3)
			{
				const uint8 Bone = Dominant.IsValidIndex(int32(Shape.Indices[t])) ? Dominant[Shape.Indices[t]] : 0;
				const int32 Part = BoneNodes.IsValidIndex(Bone) ? PartOfNode(BoneNodes[Bone]) : INDEX_NONE;
				int32 Piece = INDEX_NONE;
				if (const int32* Found = PieceOfPart.Find(Part))
				{
					Piece = *Found;
				}
				else
				{
					FNifShape& New = Pieces.AddDefaulted_GetRef();
					New.Name = Shape.Name;
					New.Part = Part;
					New.Shader = Shape.Shader;
					Remap.AddDefaulted();
					const int32* Node = Part != INDEX_NONE ? NodeIndexByName.Find(Out.Parts[Part].Node) : nullptr;
					ToPart.Add(Node && NodeWorld[*Node].IsSet() ? Inverse(*NodeWorld[*Node]) : FNifXform());
					Piece = Pieces.Num() - 1;
					PieceOfPart.Add(Part, Piece);
				}
				FNifShape& Target = Pieces[Piece];
				for (int32 c = 0; c < 3; ++c)
				{
					const uint32 V = Shape.Indices[t + c];
					uint32 Mapped;
					if (const uint32* Found = Remap[Piece].Find(V))
					{
						Mapped = *Found;
					}
					else
					{
						Mapped = Target.Positions.Num();
						Remap[Piece].Add(V, Mapped);
						Target.Positions.Add(ToPart[Piece].Apply(Shape.Positions[V]));
						Target.Normals.Add(ToPart[Piece].Rotate(Shape.Normals[V]).GetSafeNormal(UE_SMALL_NUMBER, FVector3f(0, 0, 1)));
						Target.UVs.Add(Shape.UVs[V]);
						if (Shape.Colors.Num()) Target.Colors.Add(Shape.Colors[V]);
					}
					Target.Indices.Add(Mapped);
				}
			}
			for (FNifShape& Piece : Pieces)
			{
				Out.Shapes.Add(MoveTemp(Piece));
			}
		}

		void ReadShader(int32 Index, FNifShader& Shader) const
		{
			if (!Blocks.IsValidIndex(Index))
			{
				return;
			}
			const FBlock& B = Blocks[Index];
			FNifReader R(Bytes, B.Offset, B.Offset + B.Size);
			if (B.Type == TEXT("BSEffectShaderProperty"))
			{
				// Fallout 4 layout (nif.xml, BSVER 130).
				Shader.bEffect = true;
				int32 Controller = -1;
				const FString Name = ReadObjectNet(R, &Controller);
				ReadShaderControllers(Controller, true, Shader);
				if (Name.EndsWith(TEXT(".bgem"), ESearchCase::IgnoreCase))
				{
					Shader.MaterialPath = CEData::MaterialDataPath(Name);
				}
				Shader.Flags1 = R.Get<uint32>();
				Shader.Flags2 = R.Get<uint32>();
				Shader.UVOffset.X = R.Get<float>(); Shader.UVOffset.Y = R.Get<float>();
				Shader.UVScale.X = R.Get<float>(); Shader.UVScale.Y = R.Get<float>();
				Shader.EffectTexture = CEData::TextureDataPath(R.SizedString());
				Shader.EffectClampMode = R.Get<uint8>();
				Shader.EffectLightingInfluence = R.Get<uint8>() / 255.f;
				R.Get<uint8>(); // environment map min LOD
				R.Get<uint8>(); // unknown
				Shader.FalloffStartAngle = R.Get<float>();
				Shader.FalloffStopAngle = R.Get<float>();
				Shader.FalloffStartOpacity = R.Get<float>();
				Shader.FalloffStopOpacity = R.Get<float>();
				Shader.EffectColor.R = R.Get<float>(); Shader.EffectColor.G = R.Get<float>();
				Shader.EffectColor.B = R.Get<float>(); Shader.EffectColor.A = R.Get<float>();
				Shader.EffectColorScale = R.Get<float>();
				Shader.EffectSoftDepth = R.Get<float>();
				Shader.EffectPalette = CEData::TextureDataPath(R.SizedString());
				Shader.EffectEnvMap = CEData::TextureDataPath(R.SizedString());
				Shader.EffectNormal = CEData::TextureDataPath(R.SizedString());
				Shader.EffectEnvMask = CEData::TextureDataPath(R.SizedString());
				Shader.EffectEnvScale = R.Get<float>();
				Shader.bEffectBlockExact = R.Ok() && R.Tell() == B.Offset + B.Size;
				Shader.bTwoSided = (Shader.Flags2 & SLSF2_DoubleSided) != 0;
				Shader.bVertexColors = (Shader.Flags2 & SLSF2_VertexColors) != 0;
				return;
			}
			if (B.Type == TEXT("BSWaterShaderProperty"))
			{
				Shader.bWater = true;
				return;
			}
			if (B.Type != TEXT("BSLightingShaderProperty"))
			{
				return;
			}
			R.Get<uint32>(); // shader type
			int32 Controller = -1;
			const FString Name = ReadObjectNet(R, &Controller);
			ReadShaderControllers(Controller, false, Shader);
			const uint32 Flags1 = R.Get<uint32>();
			const uint32 Flags2 = R.Get<uint32>();
			Shader.UVOffset.X = R.Get<float>(); Shader.UVOffset.Y = R.Get<float>();
			Shader.UVScale.X = R.Get<float>(); Shader.UVScale.Y = R.Get<float>();
			const int32 TextureSet = R.Get<int32>();
			if (!R.Ok())
			{
				return;
			}
			FLinearColor Emissive(0, 0, 0, 1);
			Emissive.R = R.Get<float>(); Emissive.G = R.Get<float>(); Emissive.B = R.Get<float>();
			const float EmissiveMultiple = R.Get<float>();
			R.Get<int32>(); // wet material (string index)
			R.Get<uint32>(); // texture clamp mode
			const float Alpha = R.Get<float>();
			const float Refraction = R.Get<float>();
			if (R.Ok())
			{
				Shader.Alpha = Alpha;
				Shader.RefractionStrength = Refraction;
				Shader.EmissiveColor = Emissive;
				Shader.EmissiveMultiple = EmissiveMultiple;
			}
			Shader.Flags1 = Flags1;
			Shader.Flags2 = Flags2;
			Shader.bTwoSided = (Flags2 & SLSF2_DoubleSided) != 0;
			Shader.bVertexColors = (Flags2 & SLSF2_VertexColors) != 0;
			if (Name.EndsWith(TEXT(".bgsm"), ESearchCase::IgnoreCase))
			{
				Shader.MaterialPath = CEData::MaterialDataPath(Name);
			}
			if (Blocks.IsValidIndex(TextureSet) && Blocks[TextureSet].Type == TEXT("BSShaderTextureSet"))
			{
				const FBlock& T = Blocks[TextureSet];
				FNifReader TR(Bytes, T.Offset, T.Offset + T.Size);
				const uint32 Num = TR.Get<uint32>();
				for (uint32 i = 0; i < Num && i < 16 && TR.Ok(); ++i)
				{
					const FString Path = TR.SizedString();
					if (TR.Ok()) Shader.Textures.Add(CEData::TextureDataPath(Path));
				}
			}
		}

		void ReadAlpha(int32 Index, FNifShader& Shader) const
		{
			if (!Blocks.IsValidIndex(Index) || Blocks[Index].Type != TEXT("NiAlphaProperty"))
			{
				return;
			}
			const FBlock& B = Blocks[Index];
			FNifReader R(Bytes, B.Offset, B.Offset + B.Size);
			ReadObjectNet(R);
			const uint16 Flags = R.Get<uint16>();
			const uint8 Threshold = R.Get<uint8>();
			if (R.Ok())
			{
				Shader.bAlphaBlend = (Flags & 0x1) != 0;
				Shader.SourceBlend = uint8((Flags >> 1) & 0xF);
				Shader.DestinationBlend = uint8((Flags >> 5) & 0xF);
				Shader.bAlphaTest = (Flags & 0x200) != 0;
				Shader.AlphaThreshold = Threshold;
			}
		}

		TConstArrayView64<uint8> Bytes;
		FNifMesh& Out;
		uint32 BsVersion = 0;
		TArray<FBlock> Blocks;
		TArray<FString> Strings;
		TArray<bool> Visited;
		TArray<TOptional<FNifXform>> NodeWorld;
		TMap<int32, int32> NodeParent;
		TMap<int32, FString> NodeNames;
		TMap<FString, int32> NodeIndexByName;
		struct FDeferredShape { int32 Block; FNifXform Parent; int32 Part; bool bRoot; };
		TArray<FDeferredShape> DeferredSkinned;
		bool bSplitPass = false;
		TSet<FString> AnimatedNodes;
		/** Nodes a sequence shows and hides (NiVisController keys). */
		TSet<FString> VisibilityKeyedNodes;
		/** NiBillboardNodes the walk is inside. */
		int32 BillboardDepth = 0;
		/** bhkNPCollisionObject body ids and their target nodes. */
		TArray<TPair<uint32, int32>> BodyTargets;
		/** Per body target: the physics system block it names (a skeleton has its ragdoll and a separate bumper, both with a body 0). */
		TArray<int32> BodyTargetSystems;
		/** The physics system block whose bodies were read. */
		int32 PhysicsBlock = INDEX_NONE;
		bool bPhysicsIsRagdoll = false;
		TMap<FString, int32> PartByName;
		TArray<TPair<FNifSequence, TArray<TPair<FString, FNifTrack>>>> PendingSequences;
		/** Per pending sequence: emitter keys by particle system name. */
		TArray<TMap<FString, FNifEmitterTrack>> PendingEmitters;
		/** Particle systems met in the walk, and the part they were under. */
		TArray<TPair<int32, int32>> PendingParticles;
		/** Every block's parent node (shapes and particle systems too). */
		TMap<int32, int32> ChildParent;
	};

	template <typename T, typename FLerp>
	T SampleKeys(const TArray<TPair<float, T>>& Keys, float Time, const T& Default, FLerp&& Lerp)
	{
		if (Keys.Num() == 0) return Default;
		if (Time <= Keys[0].Key) return Keys[0].Value;
		for (int32 k = 1; k < Keys.Num(); ++k)
		{
			if (Time <= Keys[k].Key)
			{
				const float Span = Keys[k].Key - Keys[k - 1].Key;
				return Lerp(Keys[k - 1].Value, Keys[k].Value, Span > 0 ? (Time - Keys[k - 1].Key) / Span : 1.f);
			}
		}
		return Keys.Last().Value;
	}
}

float FNifEmitterTrack::SampleBirthRate(float Time, float Default) const
{
	if (BirthRate.IsEmpty()) return Default;
	if (Time <= BirthRate[0].Key) return BirthRate[0].Value;
	for (int32 k = 1; k < BirthRate.Num(); ++k)
	{
		if (Time <= BirthRate[k].Key)
		{
			const float Span = BirthRate[k].Key - BirthRate[k - 1].Key;
			return FMath::Lerp(BirthRate[k - 1].Value, BirthRate[k].Value, Span > 0 ? (Time - BirthRate[k - 1].Key) / Span : 1.f);
		}
	}
	return BirthRate.Last().Value;
}

float FNifTrack::SampleHeld(const TArray<TPair<float, float>>& Keys, float Time)
{
	if (Keys.IsEmpty()) return 0.f;
	float Value = Keys[0].Value;
	for (const TPair<float, float>& Key : Keys)
	{
		if (Key.Key > Time + 1e-4f) break;
		Value = Key.Value;
	}
	return Value;
}

bool FNifTrack::SampleVisible(float Time) const
{
	if (Visible.IsEmpty()) return true;
	bool bShown = Visible[0].Value;
	for (const TPair<float, bool>& Key : Visible)
	{
		if (Key.Key > Time) break;
		bShown = Key.Value;
	}
	return bShown;
}

bool FNifEmitterTrack::SampleActive(float Time) const
{
	if (Active.IsEmpty()) return true;
	bool bOn = Active[0].Value;
	for (const TPair<float, bool>& Key : Active)
	{
		if (Key.Key > Time) break;
		bOn = Key.Value;
	}
	return bOn;
}

FLinearColor FNifParticleSystem::ColorAt(float Age) const
{
	if (!bSimpleColor) return FLinearColor(1, 1, 1, 1);
	const float T = FMath::Clamp(Age, 0.f, 1.f);
	// Opacity: the first colour's fading in to the second's by FadeIn, held, then out to the third's from FadeOut.
	float A = Colors[1].A;
	if (T < FadeIn && FadeIn > 0) A = FMath::Lerp(Colors[0].A, Colors[1].A, T / FadeIn);
	else if (T > FadeOut && FadeOut < 1) A = FMath::Lerp(Colors[1].A, Colors[2].A, (T - FadeOut) / (1 - FadeOut));
	// Colour: the first until Color1End, blending to the second by Color1Start, held to Color2End, blending to the
	// third by Color2Start. All zero: the second throughout.
	FLinearColor C = Colors[1];
	if (Color2Start > 0)
	{
		if (T <= Color1End) C = Colors[0];
		else if (T < Color1Start) C = Colors[0] + (Colors[1] - Colors[0]) * ((T - Color1End) / FMath::Max(Color1Start - Color1End, 1e-4f));
		else if (T <= Color2End) C = Colors[1];
		else if (T < Color2Start) C = Colors[1] + (Colors[2] - Colors[1]) * ((T - Color2End) / FMath::Max(Color2Start - Color2End, 1e-4f));
		else C = Colors[2];
	}
	return FLinearColor(C.R, C.G, C.B, A);
}

float FNifParticleSystem::ScaleAt(float Age, float Seconds, float Life) const
{
	float S = 1.f;
	if (Scales.Num() == 1) S = Scales[0];
	else if (Scales.Num() > 1)
	{
		const float X = FMath::Clamp(Age, 0.f, 1.f) * (Scales.Num() - 1);
		const int32 I = FMath::Min(int32(X), Scales.Num() - 2);
		S = FMath::Lerp(Scales[I], Scales[I + 1], X - I);
	}
	if (GrowTime > 0 && Seconds < GrowTime) S *= Seconds / GrowTime;
	if (FadeTime > 0 && Life - Seconds < FadeTime) S *= FMath::Max(0.f, Life - Seconds) / FadeTime;
	return S;
}

FNifTransform FNifMesh::PartToMesh(int32 Part, const FNifSequence* Sequence, float Time) const
{
	return PartToMesh(Parts, Part, Sequence, Time);
}

FNifTransform FNifMesh::PartToMesh(TConstArrayView<FNifPart> Parts, int32 Part, const FNifSequence* Sequence, float Time)
{
	if (!Parts.IsValidIndex(Part))
	{
		return FNifTransform();
	}
	const FNifPart& P = Parts[Part];
	FNifTransform Local = P.Rest;
	if (Sequence)
	{
		if (const FNifTrack* Track = Sequence->Tracks.FindByPredicate([&](const FNifTrack& T) { return T.Part == Part; }))
		{
			Local.Rotation = SampleKeys(Track->Rotations, Time, Local.Rotation, [](const FQuat4f& A, const FQuat4f& B, float t) { return FQuat4f::Slerp(A, B, t); });
			Local.Translation = SampleKeys(Track->Translations, Time, Local.Translation, [](const FVector3f& A, const FVector3f& B, float t) { return FMath::Lerp(A, B, t); });
			Local.Scale = SampleKeys(Track->Scales, Time, Local.Scale, [](float A, float B, float t) { return FMath::Lerp(A, B, t); });
		}
	}
	return PartToMesh(Parts, P.Parent, Sequence, Time).Then(P.ParentFrame).Then(Local);
}

bool CEData::ReadNif(TConstArrayView64<uint8> Bytes, FNifMesh& Out, FString& OutError, bool bActorModel)
{
	Out = FNifMesh();
	return FNifParser(Bytes, Out, bActorModel).Parse(OutError);
}

FString CEData::MaterialDataPath(const FString& Path)
{
	if (Path.IsEmpty())
	{
		return FString();
	}
	const FString Normalized = NormalizeDataPath(Path);
	if (Normalized.StartsWith(TEXT("materials/")))
	{
		return Normalized;
	}
	const int32 At = Normalized.Find(TEXT("/materials/"));
	return At != INDEX_NONE ? Normalized.RightChop(At + 1) : TEXT("materials/") + Normalized;
}

FString CEData::TextureDataPath(const FString& Path)
{
	if (Path.TrimStartAndEnd().IsEmpty())
	{
		return FString();
	}
	const FString Normalized = NormalizeDataPath(Path);
	if (Normalized.StartsWith(TEXT("textures/")))
	{
		return Normalized;
	}
	const int32 At = Normalized.Find(TEXT("/textures/"));
	return At != INDEX_NONE ? Normalized.RightChop(At + 1) : TEXT("textures/") + Normalized;
}

bool FNifMesh::IsLayerPassable(uint8 Layer)
{
	switch (Layer)
	{
	case 11: case 12: case 15: case 16: case 18: case 19: case 21: case 23: case 24: case 25:
		return true;
	default:
		return false;
	}
}

bool FNifMesh::BlocksCharacters() const
{
	if (!bHasCollision)
	{
		return false;
	}
	if (CollisionLayers.Num() == 0)
	{
		return true; // unread Havok data: assume solid
	}
	for (const uint8 Layer : CollisionLayers)
	{
		if (!IsLayerPassable(Layer))
		{
			return true;
		}
	}
	return false;
}
