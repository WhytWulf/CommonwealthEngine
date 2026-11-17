// SPDX-License-Identifier: MIT
// Test helper: writes small Fallout 4 style NIF files (nodes, triangle shapes,
// shader properties, texture sets, alpha properties).
#pragma once

#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace CEDataTest
{
	class FNifWriter
	{
	public:
		struct FXform
		{
			FVector3f T = FVector3f::ZeroVector;
			float M[9] = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
			float S = 1.f;
		};

		int32 AddString(const FString& S) { return Strings.AddUnique(S); }

		/** NiNode (or another node type) with children by block index. */
		int32 Node(const FString& Name, const FXform& X, const TArray<int32>& Children, uint32 Flags = 0x0E, const TCHAR* Type = TEXT("NiNode"))
		{
			TArray<uint8> B;
			ObjectNet(B, Name);
			AvObject(B, X, Flags);
			Put<uint32>(B, Children.Num());
			for (int32 C : Children) Put<int32>(B, C);
			return AddBlock(Type, MoveTemp(B));
		}

		struct FShape
		{
			FString Name;
			FXform X;
			TArray<FVector3f> Positions;
			TArray<FVector2f> UVs;
			TArray<uint16> Indices;
			int32 Shader = -1;
			int32 Alpha = -1;
			bool bFullPrecision = false;
			uint32 Flags = 0x0E;
			/** For BSMeshLODTriShape: the first LOD group's triangle count (the rest go in the second). */
			int32 Lod0 = -1;
			/** Skinned: a BSSkin::Instance block, and per vertex up to four (bone index, weight). */
			int32 Skin = -1;
			TArray<TArray<TPair<uint8, float>>> Weights;
		};

		int32 Shape(const FShape& S)
		{
			TArray<uint8> B;
			ObjectNet(B, S.Name);
			AvObject(B, S.X, S.Flags);
			for (int32 i = 0; i < 4; ++i) Put<float>(B, 0.f); // bounds
			Put<int32>(B, S.Skin);
			Put<int32>(B, S.Shader);
			Put<int32>(B, S.Alpha);
			// Vertex: position (half: 8 bytes incl. w, full: 16), UV (4), normal + bitangent Y (4), then when skinned
			// four half weights and four bone indices (12).
			const bool bSkin = S.Skin >= 0;
			const uint32 PosBytes = S.bFullPrecision ? 16 : 8;
			const uint32 Stride = PosBytes + 8 + (bSkin ? 12 : 0);
			const uint64 Attributes = 0x1 | 0x2 | 0x8 | (bSkin ? 0x40 : 0) | (S.bFullPrecision ? 0x400 : 0);
			const uint64 Desc = uint64(Stride / 4) | (uint64(PosBytes / 4) << 8) | (uint64((PosBytes + 4) / 4) << 16)
				| (bSkin ? uint64((PosBytes + 8) / 4) << 28 : 0) | (Attributes << 44);
			Put<uint64>(B, Desc);
			const uint32 NumTris = S.Indices.Num() / 3;
			Put<uint32>(B, NumTris);
			Put<uint16>(B, uint16(S.Positions.Num()));
			Put<uint32>(B, Stride * S.Positions.Num() + 6 * NumTris);
			for (int32 v = 0; v < S.Positions.Num(); ++v)
			{
				const FVector3f& P = S.Positions[v];
				if (S.bFullPrecision)
				{
					Put<float>(B, P.X); Put<float>(B, P.Y); Put<float>(B, P.Z); Put<float>(B, 0.f);
				}
				else
				{
					Put<FFloat16>(B, FFloat16(P.X)); Put<FFloat16>(B, FFloat16(P.Y)); Put<FFloat16>(B, FFloat16(P.Z)); Put<uint16>(B, 0);
				}
				const FVector2f UV = S.UVs.IsValidIndex(v) ? S.UVs[v] : FVector2f::ZeroVector;
				Put<FFloat16>(B, FFloat16(UV.X)); Put<FFloat16>(B, FFloat16(UV.Y));
				Put<uint8>(B, 128); Put<uint8>(B, 128); Put<uint8>(B, 255); Put<uint8>(B, 128); // normal +Z
				if (bSkin)
				{
					const TArray<TPair<uint8, float>> None;
					const TArray<TPair<uint8, float>>& W = S.Weights.IsValidIndex(v) ? S.Weights[v] : None;
					for (int32 k = 0; k < 4; ++k) Put<FFloat16>(B, FFloat16(W.IsValidIndex(k) ? W[k].Value : 0.f));
					for (int32 k = 0; k < 4; ++k) Put<uint8>(B, W.IsValidIndex(k) ? W[k].Key : 0);
				}
			}
			for (uint16 I : S.Indices) Put<uint16>(B, I);
			if (S.Lod0 >= 0)
			{
				Put<uint32>(B, S.Lod0); Put<uint32>(B, NumTris - S.Lod0); Put<uint32>(B, 0);
				return AddBlock(TEXT("BSMeshLODTriShape"), MoveTemp(B));
			}
			return AddBlock(TEXT("BSTriShape"), MoveTemp(B));
		}

		/** BSSkin::Instance: its bones (node indices) and BSSkin::BoneData block. */
		int32 SkinInstance(int32 Data, const TArray<int32>& Bones)
		{
			TArray<uint8> B;
			Put<int32>(B, -1); // skeleton root
			Put<int32>(B, Data);
			Put<uint32>(B, Bones.Num());
			for (const int32 Bone : Bones) Put<int32>(B, Bone);
			return AddBlock(TEXT("BSSkin::Instance"), MoveTemp(B));
		}

		/** BSSkin::BoneData with identity skin-to-bone transforms (skin space = each bone's frame). */
		int32 SkinBoneData(int32 NumBones)
		{
			TArray<uint8> B;
			Put<uint32>(B, NumBones);
			for (int32 b = 0; b < NumBones; ++b)
			{
				for (int32 i = 0; i < 4; ++i) Put<float>(B, 0.f); // bounding sphere
				for (int32 i = 0; i < 3; ++i)
					for (int32 j = 0; j < 3; ++j)
						Put<float>(B, i == j ? 1.f : 0.f);
				Put<float>(B, 0.f); Put<float>(B, 0.f); Put<float>(B, 0.f);
				Put<float>(B, 1.f);
			}
			return AddBlock(TEXT("BSSkin::BoneData"), MoveTemp(B));
		}

		int32 LightingShader(const FString& MaterialName, int32 TextureSet, uint32 Flags2 = 0x1, uint32 Flags1 = 0x80400000, float Refraction = 0.f, int32 Controller = -1)
		{
			TArray<uint8> B;
			Put<uint32>(B, 0); // shader type
			ObjectNet(B, MaterialName, Controller);
			Put<uint32>(B, Flags1);
			Put<uint32>(B, Flags2);
			Put<float>(B, 0.f); Put<float>(B, 0.f); Put<float>(B, 1.f); Put<float>(B, 1.f);
			Put<int32>(B, TextureSet);
			Put<float>(B, 0.f); Put<float>(B, 0.f); Put<float>(B, 0.f); // emissive colour
			Put<float>(B, 1.f);   // emissive multiple
			Put<int32>(B, -1);    // wet material
			Put<uint32>(B, 3);    // clamp mode
			Put<float>(B, 1.f);   // alpha
			Put<float>(B, Refraction);
			for (int32 i = 0; i < 16; ++i) Put<float>(B, 0.f); // rest of the property (unused here)
			return AddBlock(TEXT("BSLightingShaderProperty"), MoveTemp(B));
		}

		struct FEffect
		{
			FString Material;
			uint32 Flags1 = 0x80000000;
			uint32 Flags2 = 0x20;
			FString Texture;
			FString Palette;
			float Falloff[4] = { 1, 1, 1, 1 };
			FLinearColor Color = FLinearColor::White;
			float ColorScale = 1.f;
			uint8 ClampMode = 3;
			uint8 LightingInfluence = 0;
			int32 Controller = -1;
		};

		int32 EffectShader(const FEffect& E)
		{
			TArray<uint8> B;
			ObjectNet(B, E.Material, E.Controller);
			Put<uint32>(B, E.Flags1);
			Put<uint32>(B, E.Flags2);
			Put<float>(B, 0.f); Put<float>(B, 0.f); Put<float>(B, 1.f); Put<float>(B, 1.f);
			Sized(B, E.Texture);
			Put<uint8>(B, E.ClampMode); Put<uint8>(B, E.LightingInfluence); Put<uint8>(B, 0); Put<uint8>(B, 0);
			for (float F : E.Falloff) Put<float>(B, F);
			Put<float>(B, E.Color.R); Put<float>(B, E.Color.G); Put<float>(B, E.Color.B); Put<float>(B, E.Color.A);
			Put<float>(B, E.ColorScale);
			Put<float>(B, 100.f); // soft depth
			Sized(B, E.Palette);
			Sized(B, FString()); Sized(B, FString()); Sized(B, FString());
			Put<float>(B, 1.f);
			return AddBlock(TEXT("BSEffectShaderProperty"), MoveTemp(B));
		}

		/** Shader float controller (NiTimeController header, interpolator, controlled variable). Flags 0x8 = active, cycle loop. */
		int32 FloatController(const TCHAR* Type, int32 Next, int32 Interpolator, uint32 Variable, float Frequency = 1.f, uint16 Flags = 0x8)
		{
			TArray<uint8> B;
			Put<int32>(B, Next);
			Put<uint16>(B, Flags);
			Put<float>(B, Frequency); Put<float>(B, 0.f); Put<float>(B, 0.f); Put<float>(B, 10.f);
			Put<int32>(B, 0); // target
			Put<int32>(B, Interpolator);
			Put<uint32>(B, Variable);
			return AddBlock(Type, MoveTemp(B));
		}

		int32 FloatInterpolator(int32 Data)
		{
			TArray<uint8> B;
			Put<float>(B, 0.f);
			Put<int32>(B, Data);
			return AddBlock(TEXT("NiFloatInterpolator"), MoveTemp(B));
		}

		/** NiControllerSequence with (interpolator, controller) controlled blocks, optionally named and with target node names. */
		int32 ControllerSequence(const TArray<TPair<int32, int32>>& Controlled, uint32 Cycle, float Frequency,
			const FString& Name = FString(), const TArray<FString>& Nodes = {}, float Stop = 4.f)
		{
			TArray<uint8> B;
			Put<int32>(B, Name.IsEmpty() ? -1 : AddString(Name));
			Put<uint32>(B, Controlled.Num());
			Put<uint32>(B, 1);
			for (int32 c = 0; c < Controlled.Num(); ++c)
			{
				Put<int32>(B, Controlled[c].Key); Put<int32>(B, Controlled[c].Value); Put<uint8>(B, 0);
				Put<int32>(B, Nodes.IsValidIndex(c) ? AddString(Nodes[c]) : -1);
				for (int32 i = 0; i < 4; ++i) Put<int32>(B, -1);
			}
			Put<float>(B, 1.f); Put<int32>(B, -1); Put<uint32>(B, Cycle); Put<float>(B, Frequency);
			Put<float>(B, 0.f); Put<float>(B, Stop); Put<int32>(B, -1); Put<int32>(B, -1); Put<uint16>(B, 0);
			return AddBlock(TEXT("NiControllerSequence"), MoveTemp(B));
		}

		/** NiTransformInterpolator with an unset pose (FLT_MAX), driven by Data. */
		int32 TransformInterpolator(int32 Data)
		{
			TArray<uint8> B;
			for (int32 i = 0; i < 8; ++i) Put<float>(B, FLT_MAX);
			Put<int32>(B, Data);
			return AddBlock(TEXT("NiTransformInterpolator"), MoveTemp(B));
		}

		/** NiTransformData: X-axis Euler rotation keys (time, radians) and translation keys, all linear. */
		int32 TransformData(const TArray<FVector2f>& XRotation, const TArray<TPair<float, FVector3f>>& Translations)
		{
			TArray<uint8> B;
			Put<uint32>(B, XRotation.Num() ? 1 : 0);
			if (XRotation.Num())
			{
				Put<uint32>(B, 4); // XYZ rotation: three float key groups
				Put<uint32>(B, XRotation.Num()); Put<uint32>(B, 1);
				for (const FVector2f& K : XRotation) { Put<float>(B, K.X); Put<float>(B, K.Y); }
				Put<uint32>(B, 0); Put<uint32>(B, 0);
			}
			Put<uint32>(B, Translations.Num());
			if (Translations.Num())
			{
				Put<uint32>(B, 1);
				for (const auto& K : Translations) { Put<float>(B, K.Key); Put<float>(B, K.Value.X); Put<float>(B, K.Value.Y); Put<float>(B, K.Value.Z); }
			}
			Put<uint32>(B, 0); // scales
			return AddBlock(TEXT("NiTransformData"), MoveTemp(B));
		}

		/** Linear keys (time, value). */
		int32 FloatData(const TArray<FVector2f>& Keys)
		{
			TArray<uint8> B;
			Put<uint32>(B, Keys.Num());
			Put<uint32>(B, 1);
			for (const FVector2f& K : Keys) { Put<float>(B, K.X); Put<float>(B, K.Y); }
			return AddBlock(TEXT("NiFloatData"), MoveTemp(B));
		}

		int32 TextureSet(const TArray<FString>& Paths)
		{
			TArray<uint8> B;
			Put<uint32>(B, Paths.Num());
			for (const FString& P : Paths)
			{
				Put<uint32>(B, P.Len());
				B.Append(reinterpret_cast<const uint8*>(TCHAR_TO_ANSI(*P)), P.Len());
			}
			return AddBlock(TEXT("BSShaderTextureSet"), MoveTemp(B));
		}

		int32 AlphaProperty(uint16 Flags, uint8 Threshold)
		{
			TArray<uint8> B;
			ObjectNet(B, FString());
			Put<uint16>(B, Flags);
			Put<uint8>(B, Threshold);
			return AddBlock(TEXT("NiAlphaProperty"), MoveTemp(B));
		}

		/** A bhkPhysicsSystem whose Havok data holds one body description per collision filter (layer in the low 7 bits). */
		int32 PhysicsSystem(const TArray<uint32>& Filters)
		{
			TArray<uint8> Havok;
			Havok.AddZeroed(16); // stand-in for the packfile header
			for (const uint32 Filter : Filters)
			{
				Put<uint32>(Havok, 0);           // shape pointer (low half)
				Put<uint32>(Havok, 0);           // shape pointer (high half)
				Put<uint32>(Havok, 0x7FFFFFFF);  // reserved body id: invalid
				Put<uint32>(Havok, 0x7FFFFFFF);  // motion id
				Put<uint8>(Havok, 0xFF);         // quality
				Put<uint8>(Havok, 0);            // padding
				Put<uint16>(Havok, 0);           // material
				Put<uint32>(Havok, Filter);      // collision filter info
				Havok.AddZeroed(8);
			}
			TArray<uint8> B;
			Put<uint32>(B, uint32(Havok.Num()));
			B.Append(Havok);
			return AddBlock(TEXT("bhkPhysicsSystem"), MoveTemp(B));
		}

		/** A bhkPhysicsSystem holding a Havok packfile as is. */
		int32 PhysicsData(const TArray<uint8>& Packfile)
		{
			TArray<uint8> B;
			Put<uint32>(B, uint32(Packfile.Num()));
			B.Append(Packfile);
			return AddBlock(TEXT("bhkPhysicsSystem"), MoveTemp(B));
		}

		/** bhkNPCollisionObject: the node a body of a physics system moves. */
		int32 CollisionObject(int32 Target, int32 System, uint32 Body)
		{
			TArray<uint8> B;
			Put<int32>(B, Target);
			Put<uint16>(B, 0x80);
			Put<int32>(B, System);
			Put<uint32>(B, Body);
			return AddBlock(TEXT("bhkNPCollisionObject"), MoveTemp(B));
		}

		/** NiPSysMeshEmitter emitting from the given shapes (the rest of the emitter zeroed). */
		int32 MeshEmitter(const TArray<int32>& Meshes)
		{
			TArray<uint8> B;
			B.AddZeroed(69); // modifier (name, order, target, active) and emitter (speeds, angles, colour, radius, life)
			Put<uint32>(B, Meshes.Num());
			for (int32 M : Meshes) Put<int32>(B, M);
			B.AddZeroed(20); // initial velocity type, emission type, emission axis
			return AddBlock(TEXT("NiPSysMeshEmitter"), MoveTemp(B));
		}

		int32 Opaque(const TCHAR* Type, int32 Size)
		{
			TArray<uint8> B;
			B.AddZeroed(Size);
			return AddBlock(Type, MoveTemp(B));
		}

		TArray<uint8> Build(int32 Root = 0) const
		{
			TArray<uint8> Out;
			const char* Header = "Gamebryo File Format, Version 20.2.0.7\n";
			Out.Append(reinterpret_cast<const uint8*>(Header), FCStringAnsi::Strlen(Header));
			Put<uint32>(Out, 0x14020007);
			Put<uint8>(Out, 1);
			Put<uint32>(Out, 12);
			Put<uint32>(Out, Blocks.Num());
			Put<uint32>(Out, 130);
			for (int32 i = 0; i < 3; ++i) { Put<uint8>(Out, 1); Put<uint8>(Out, 0); } // author, process, export
			Put<uint8>(Out, 1); Put<uint8>(Out, 0);                                    // max filepath
			Put<uint16>(Out, Types.Num());
			for (const FString& T : Types) { Put<uint32>(Out, T.Len()); Out.Append(reinterpret_cast<const uint8*>(TCHAR_TO_ANSI(*T)), T.Len()); }
			for (const FBlock& B : Blocks) Put<uint16>(Out, uint16(B.Type));
			for (const FBlock& B : Blocks) Put<uint32>(Out, B.Data.Num());
			Put<uint32>(Out, Strings.Num());
			Put<uint32>(Out, 64);
			for (const FString& S : Strings) { Put<uint32>(Out, S.Len()); Out.Append(reinterpret_cast<const uint8*>(TCHAR_TO_ANSI(*S)), S.Len()); }
			Put<uint32>(Out, 0); // groups
			for (const FBlock& B : Blocks) Out.Append(B.Data);
			Put<uint32>(Out, 1);
			Put<int32>(Out, Root);
			return Out;
		}

		// Block helpers, public for tests writing block types this writer has no helper for.
		struct FBlock
		{
			int32 Type = 0;
			TArray<uint8> Data;
		};

		template <typename T> static void Put(TArray<uint8>& B, T V) { const int32 At = B.AddUninitialized(sizeof(T)); FMemory::Memcpy(B.GetData() + At, &V, sizeof(T)); }

		static void Sized(TArray<uint8>& B, const FString& S)
		{
			Put<uint32>(B, S.Len());
			B.Append(reinterpret_cast<const uint8*>(TCHAR_TO_ANSI(*S)), S.Len());
		}

		void ObjectNet(TArray<uint8>& B, const FString& Name, int32 Controller = -1)
		{
			Put<int32>(B, Name.IsEmpty() ? -1 : AddString(Name));
			Put<uint32>(B, 0);  // extra data
			Put<int32>(B, Controller);
		}

		static void AvObject(TArray<uint8>& B, const FXform& X, uint32 Flags)
		{
			Put<uint32>(B, Flags);
			Put<float>(B, X.T.X); Put<float>(B, X.T.Y); Put<float>(B, X.T.Z);
			for (float F : X.M) Put<float>(B, F);
			Put<float>(B, X.S);
			Put<int32>(B, -1); // collision
		}

		int32 AddBlock(const TCHAR* Type, TArray<uint8>&& Data)
		{
			FBlock& B = Blocks.AddDefaulted_GetRef();
			B.Type = Types.AddUnique(Type);
			B.Data = MoveTemp(Data);
			return Blocks.Num() - 1;
		}

		TArray<FString> Types;
		TArray<FString> Strings;
		TArray<FBlock> Blocks;
	};
}

#endif
