// SPDX-License-Identifier: MIT
#include "CEData/NifFile.h"
#include "HAL/IConsoleManager.h"
#include "CEData/DataPath.h"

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
		FNifParser(TConstArrayView64<uint8> InBytes, FNifMesh& InOut) : Bytes(InBytes), Out(InOut) {}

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
					C.Get<int32>();
					const uint32 Body = C.Get<uint32>();
					if (C.Ok()) BodyTargets.Add({ Body, Target });
				}
				if (Block.Type == TEXT("bhkPhysicsSystem"))
				{
					ReadCollisionLayers(Block);
					ReadPhysics(Block);
				}
				if (Block.Type == TEXT("NiStringExtraData"))
				{
					// Name, then the string. "BODYTRI" names the body morph file (BodySlide's, data path under Meshes).
					FNifReader E(Bytes, Block.Offset, Block.Offset + Block.Size);
					const FString Name = GetString(E.Get<int32>());
					const FString Value = GetString(E.Get<int32>());
					if (E.Ok() && Name == TEXT("BODYTRI") && !Value.IsEmpty()) Out.BodyTri = Value;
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
			ResolveTracks();
			ResolvePhysics();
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
				if (Cycle == 0 && ReadFloatRate(Interpolator, OutRate))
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
					TArray<float> Times;
					for (const auto& Keys : Axis) for (const auto& K : Keys) Times.AddUnique(K.Key);
					Times.Sort();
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
			for (const TPair<uint32, int32>& Pair : BodyTargets)
			{
				const FString* Name = NodeNames.Find(Pair.Value);
				if (Out.Physics.Bodies.IsValidIndex(int32(Pair.Key)) && Name)
				{
					Out.Physics.Bodies[Pair.Key].Node = *Name;
				}
			}
			for (const FHavokConstraint& C : Out.Physics.Constraints)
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
				for (uint32 i = 0; i < NumBlocks && R.Ok(); ++i)
				{
					const int32 Interpolator = R.Get<int32>();
					R.Get<int32>();    // controller
					R.Get<uint8>();    // priority
					const FString Node = GetString(R.Get<int32>());
					R.Skip(4 * 4);     // property type, controller type, controller id, interpolator id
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
						Tracks.Add({ Node, MoveTemp(Track) });
					}
				}
				R.Get<float>();  // weight
				ReadTextKeys(R.Get<int32>(), Sequence.TextKeys);
				Sequence.Cycle = R.Get<uint32>();
				R.Get<float>();  // frequency
				Sequence.StartTime = R.Get<float>();
				Sequence.StopTime = R.Get<float>();
				if (!R.Ok() || Tracks.Num() == 0)
				{
					continue;
				}
				for (const auto& Pair : Tracks)
				{
					AnimatedNodes.Add(Pair.Key);
				}
				PendingSequences.Add({ MoveTemp(Sequence), MoveTemp(Tracks) });
			}
		}

		/** After the walk: point tracks at parts; drop tracks whose node wasn't drawn. */
		void ResolveTracks()
		{
			for (auto& Pending : PendingSequences)
			{
				FNifSequence& Sequence = Pending.Key;
				for (auto& Pair : Pending.Value)
				{
					if (const int32* Part = PartByName.Find(Pair.Key))
					{
						Pair.Value.Part = *Part;
						Sequence.Tracks.Add(MoveTemp(Pair.Value));
					}
				}
				if (Sequence.Tracks.Num() > 0)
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
			const FString Name = ReadObjectNet(R);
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
			const uint32 NumChildren = R.Get<uint32>();
			for (uint32 i = 0; i < NumChildren && R.Ok() && i < 100000; ++i)
			{
				const int32 Child = R.Get<int32>();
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
				if (!R.Ok() || (Flags & AV_Hidden) || Name.StartsWith(TEXT("EditorMarker"), ESearchCase::IgnoreCase))
				{
					return;
				}
				// A node an Open/Close sequence moves starts a part: its subtree is stored in its own frame.
				if (AnimatedNodes.Contains(Name))
				{
					Part = AddPart(Name, Part, Parent, Local);
					World = FNifXform();
				}
				const uint32 NumChildren = R.Get<uint32>();
				TArray<int32> Children;
				for (uint32 i = 0; i < NumChildren && R.Ok() && i < 100000; ++i) Children.Add(R.Get<int32>());
				// Switch and LOD nodes show one child at a time: take the first.
				if ((B.Type == TEXT("NiSwitchNode") || B.Type == TEXT("NiLODNode")) && Children.Num() > 1)
				{
					Children.SetNum(1);
				}
				for (const int32 Child : Children)
				{
					Walk(Child, World, Part);
				}
			}
			else if (IsShapeType(B.Type))
			{
				ReadShape(B, R, Parent, Part, bRoot);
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
				R.SizedString(); // environment map
				R.SizedString(); // normal map
				R.SizedString(); // environment mask
				R.Get<float>();  // environment map scale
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
		/** bhkNPCollisionObject body ids and their target nodes. */
		TArray<TPair<uint32, int32>> BodyTargets;
		TMap<FString, int32> PartByName;
		TArray<TPair<FNifSequence, TArray<TPair<FString, FNifTrack>>>> PendingSequences;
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

bool CEData::ReadNif(TConstArrayView64<uint8> Bytes, FNifMesh& Out, FString& OutError)
{
	Out = FNifMesh();
	return FNifParser(Bytes, Out).Parse(OutError);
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
