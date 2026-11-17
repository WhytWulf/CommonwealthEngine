// SPDX-License-Identifier: MIT
#include "Misc/AutomationTest.h"
#include "CEData/NifFile.h"
#include "NifTestWriter.h"

#if WITH_DEV_AUTOMATION_TESTS

using CEDataTest::FNifWriter;

namespace ParticleNifTests
{
	constexpr EAutomationTestFlags Flags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/** NiPSysModifier fields: name, order, target, active. */
	void Modifier(FNifWriter& W, TArray<uint8>& B, const FString& Name, int32 Target)
	{
		FNifWriter::Put<int32>(B, W.AddString(Name));
		FNifWriter::Put<uint32>(B, 3000);
		FNifWriter::Put<int32>(B, Target);
		FNifWriter::Put<uint8>(B, 1);
	}

	/**
	 * Root (0) holding an emitter node (1, at x = 10) and a particle system (2): box emitter on node 1, downward
	 * gravity, a colour and a scale modifier, four texture frames, its own emitter controller (5 a second, on), and a
	 * "Burst" sequence turning it up to 40 a second from 1 s and off at 2 s.
	 */
	TArray<uint8> Build()
	{
		FNifWriter W;
		// Fixed block order: 0 root, 1 emitter node, 2 system, 3 data, 4 box emitter, 5 gravity, 6 colour, 7 scale,
		// 8 controller, 9 rate interpolator, 10 rate data, 11 visibility interpolator, 12 sequence, 13 burst rate, 14 burst rate data,
		// 15 burst on/off, 16 its data.
		FNifWriter::FXform Emitter;
		Emitter.T = FVector3f(10, 0, 0);
		W.Node(TEXT("Root"), FNifWriter::FXform(), { 1, 2 });
		W.Node(TEXT("EmitterNode"), Emitter, {});
		{
			TArray<uint8> B;
			W.ObjectNet(B, TEXT("p_Steam"), 8);
			FNifWriter::AvObject(B, FNifWriter::FXform(), 0x0E);
			for (int32 i = 0; i < 4; ++i) FNifWriter::Put<float>(B, 0.f);
			FNifWriter::Put<int32>(B, -1); FNifWriter::Put<int32>(B, -1); FNifWriter::Put<int32>(B, -1); // skin, shader, alpha
			FNifWriter::Put<uint64>(B, 0);
			for (int32 i = 0; i < 4; ++i) FNifWriter::Put<uint16>(B, 0);
			FNifWriter::Put<int32>(B, 3);
			FNifWriter::Put<uint8>(B, 1);
			FNifWriter::Put<uint32>(B, 4);
			for (int32 m = 4; m <= 7; ++m) FNifWriter::Put<int32>(B, m);
			W.AddBlock(TEXT("NiParticleSystem"), MoveTemp(B));
		}
		{
			TArray<uint8> B;
			FNifWriter::Put<int32>(B, 0); FNifWriter::Put<uint16>(B, 0); FNifWriter::Put<uint8>(B, 0); FNifWriter::Put<uint8>(B, 0);
			FNifWriter::Put<uint8>(B, 1);                     // has vertices
			FNifWriter::Put<uint16>(B, 0); FNifWriter::Put<uint32>(B, 0); FNifWriter::Put<uint8>(B, 0);
			for (int32 i = 0; i < 4; ++i) FNifWriter::Put<float>(B, 0.f);
			FNifWriter::Put<uint8>(B, 1); FNifWriter::Put<uint16>(B, 0); FNifWriter::Put<int32>(B, -1);
			FNifWriter::Put<uint8>(B, 0); FNifWriter::Put<uint16>(B, 0);
			for (int32 i = 0; i < 5; ++i) FNifWriter::Put<uint8>(B, 0);
			FNifWriter::Put<uint32>(B, 4);
			for (int32 f = 0; f < 4; ++f) { FNifWriter::Put<float>(B, f * 0.25f); FNifWriter::Put<float>(B, 0.25f); FNifWriter::Put<float>(B, 0.f); FNifWriter::Put<float>(B, 1.f); }
			FNifWriter::Put<float>(B, 2.f);                   // aspect
			FNifWriter::Put<uint16>(B, 1);                    // velocity aligned
			for (int32 i = 0; i < 3; ++i) FNifWriter::Put<float>(B, 0.f);
			FNifWriter::Put<uint8>(B, 0);
			W.AddBlock(TEXT("NiPSysData"), MoveTemp(B));
		}
		{
			TArray<uint8> B;
			Modifier(W, B, TEXT("NiPSysBoxEmitter:0"), 2);
			const float Emit[] = { 100, 10, 0, 0.1f, 0, 3.14f, 1, 1, 1, 1, 8, 2, 1.5f, 0.5f };
			for (float F : Emit) FNifWriter::Put<float>(B, F);
			FNifWriter::Put<int32>(B, 1);
			FNifWriter::Put<float>(B, 4.f); FNifWriter::Put<float>(B, 6.f); FNifWriter::Put<float>(B, 2.f);
			W.AddBlock(TEXT("NiPSysBoxEmitter"), MoveTemp(B));
		}
		{
			TArray<uint8> B;
			Modifier(W, B, TEXT("NiPSysGravityModifier:1"), 2);
			FNifWriter::Put<int32>(B, -1);
			FNifWriter::Put<float>(B, 0.f); FNifWriter::Put<float>(B, 0.f); FNifWriter::Put<float>(B, 1.f);
			FNifWriter::Put<float>(B, 0.f); FNifWriter::Put<float>(B, 50.f); FNifWriter::Put<uint32>(B, 0);
			FNifWriter::Put<float>(B, 0.f); FNifWriter::Put<float>(B, 1.f); FNifWriter::Put<uint8>(B, 1);
			W.AddBlock(TEXT("NiPSysGravityModifier"), MoveTemp(B));
		}
		{
			TArray<uint8> B;
			Modifier(W, B, TEXT("BSPSysSimpleColorModifier:2"), 2);
			const float Percents[] = { 0.1f, 0.8f, 0.f, 0.2f, 0.5f, 1.f };
			for (float F : Percents) FNifWriter::Put<float>(B, F);
			const float Colors[] = { 1, 1, 1, 0, 1, 0.5f, 0, 1, 0, 0, 0, 0 };
			for (float F : Colors) FNifWriter::Put<float>(B, F);
			W.AddBlock(TEXT("BSPSysSimpleColorModifier"), MoveTemp(B));
		}
		{
			TArray<uint8> B;
			Modifier(W, B, TEXT("BSPSysScaleModifier:3"), 2);
			FNifWriter::Put<uint32>(B, 3);
			FNifWriter::Put<float>(B, 0.5f); FNifWriter::Put<float>(B, 1.f); FNifWriter::Put<float>(B, 2.f);
			W.AddBlock(TEXT("BSPSysScaleModifier"), MoveTemp(B));
		}
		{
			TArray<uint8> B;
			FNifWriter::Put<int32>(B, -1); FNifWriter::Put<uint16>(B, 0x48); FNifWriter::Put<float>(B, 1.f); FNifWriter::Put<float>(B, 0.f);
			FNifWriter::Put<float>(B, 0.f); FNifWriter::Put<float>(B, 4.f); FNifWriter::Put<int32>(B, 2);
			FNifWriter::Put<int32>(B, 9);
			FNifWriter::Put<int32>(B, W.AddString(TEXT("NiPSysBoxEmitter:0")));
			FNifWriter::Put<int32>(B, 11);
			W.AddBlock(TEXT("NiPSysEmitterCtlr"), MoveTemp(B));
		}
		auto FloatInterpolator = [&](float Pose, int32 Data) { TArray<uint8> B; FNifWriter::Put<float>(B, Pose); FNifWriter::Put<int32>(B, Data); W.AddBlock(TEXT("NiFloatInterpolator"), MoveTemp(B)); };
		auto FloatData = [&](const TArray<TPair<float, float>>& Keys)
		{
			TArray<uint8> B; FNifWriter::Put<uint32>(B, Keys.Num()); FNifWriter::Put<uint32>(B, 1);
			for (const auto& K : Keys) { FNifWriter::Put<float>(B, K.Key); FNifWriter::Put<float>(B, K.Value); }
			W.AddBlock(TEXT("NiFloatData"), MoveTemp(B));
		};
		FloatInterpolator(0.f, 10);
		FloatData({ { 0.f, 5.f } });
		{
			TArray<uint8> B; FNifWriter::Put<uint8>(B, 1); FNifWriter::Put<int32>(B, -1);
			W.AddBlock(TEXT("NiBoolInterpolator"), MoveTemp(B));
		}
		{
			TArray<uint8> B;
			FNifWriter::Put<int32>(B, W.AddString(TEXT("Burst")));
			FNifWriter::Put<uint32>(B, 2); FNifWriter::Put<uint32>(B, 1);
			auto Block = [&](int32 Interpolator, const TCHAR* Id)
			{
				FNifWriter::Put<int32>(B, Interpolator); FNifWriter::Put<int32>(B, 8); FNifWriter::Put<uint8>(B, 0);
				FNifWriter::Put<int32>(B, W.AddString(TEXT("p_Steam"))); FNifWriter::Put<int32>(B, -1);
				FNifWriter::Put<int32>(B, W.AddString(TEXT("NiPSysEmitterCtlr"))); FNifWriter::Put<int32>(B, W.AddString(TEXT("NiPSysBoxEmitter:0")));
				FNifWriter::Put<int32>(B, W.AddString(Id));
			};
			Block(13, TEXT("BirthRate"));
			Block(15, TEXT("EmitterActive"));
			FNifWriter::Put<float>(B, 1.f); FNifWriter::Put<int32>(B, -1); FNifWriter::Put<uint32>(B, 2); FNifWriter::Put<float>(B, 1.f);
			FNifWriter::Put<float>(B, 0.f); FNifWriter::Put<float>(B, 3.f); FNifWriter::Put<int32>(B, -1); FNifWriter::Put<int32>(B, -1);
			FNifWriter::Put<uint16>(B, 0);
			W.AddBlock(TEXT("NiControllerSequence"), MoveTemp(B));
		}
		FloatInterpolator(0.f, 14);
		FloatData({ { 0.f, 0.f }, { 1.f, 40.f } });
		{
			TArray<uint8> B; FNifWriter::Put<uint8>(B, 2); FNifWriter::Put<int32>(B, 16);
			W.AddBlock(TEXT("NiBoolTimelineInterpolator"), MoveTemp(B));
		}
		{
			TArray<uint8> B; FNifWriter::Put<uint32>(B, 2); FNifWriter::Put<uint32>(B, 5);
			FNifWriter::Put<float>(B, 0.f); FNifWriter::Put<uint8>(B, 1);
			FNifWriter::Put<float>(B, 2.f); FNifWriter::Put<uint8>(B, 0);
			W.AddBlock(TEXT("NiBoolData"), MoveTemp(B));
		}
		return W.Build(0);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCEParticleNifTest, "CommonwealthEngine.Data.Nif.Particles", ParticleNifTests::Flags)
bool FCEParticleNifTest::RunTest(const FString&)
{
	const TArray<uint8> Bytes = ParticleNifTests::Build();
	FNifMesh Mesh;
	FString Error;
	if (!TestTrue(FString::Printf(TEXT("parse: %s"), *Error), CEData::ReadNif(TConstArrayView64<uint8>(Bytes.GetData(), Bytes.Num()), Mesh, Error))) return false;
	if (!TestEqual(TEXT("one particle system"), Mesh.Particles.Num(), 1)) return false;
	const FNifParticleSystem& P = Mesh.Particles[0];
	TestEqual(TEXT("name"), P.Name, FString(TEXT("p_Steam")));
	TestEqual(TEXT("box emitter"), P.Shape, uint8(FNifParticleSystem::Box));
	TestTrue(TEXT("box size"), P.Extent.Equals(FVector3f(4, 6, 2)));
	TestTrue(TEXT("emitter at its node"), P.Emitter.Translation.Equals(FVector3f(10, 0, 0)));
	TestEqual(TEXT("speed"), P.Speed, 100.f);
	TestEqual(TEXT("life"), P.LifeSpan, 1.5f);
	TestEqual(TEXT("radius"), P.Radius, 8.f);
	TestTrue(TEXT("gravity pulls down"), P.Acceleration.Equals(FVector3f(0, 0, -50)));
	TestEqual(TEXT("frames"), P.Frames.Num(), 4);
	TestTrue(TEXT("velocity aligned, aspect 2"), P.bVelocityAligned && P.AspectRatio == 2.f);
	TestTrue(TEXT("own controller: on at 5 a second"), P.bActive && P.BirthRate == 5.f);
	// Colour: transparent white fading in to opaque orange by 10%, red from 50% on, fading out from 80%.
	TestTrue(TEXT("colour at birth"), P.ColorAt(0.f).Equals(FLinearColor(1, 1, 1, 0), 1e-3f));
	TestTrue(TEXT("colour at 30%"), P.ColorAt(0.3f).Equals(FLinearColor(1, 0.5f, 0, 1), 1e-3f));
	TestTrue(TEXT("faded out at the end"), P.ColorAt(1.f).A < 1e-3f);
	TestEqual(TEXT("scale halfway"), P.ScaleAt(0.5f, 0.75f, 1.5f), 1.f);
	TestEqual(TEXT("scale at the end"), P.ScaleAt(1.f, 1.5f, 1.5f), 2.f);
	const FNifSequence* Burst = Mesh.FindSequence(TEXT("Burst"));
	if (TestNotNull(TEXT("emitter-only sequence kept"), Burst) && TestEqual(TEXT("one emitter track"), Burst->Emitters.Num(), 1))
	{
		const FNifEmitterTrack& T = Burst->Emitters[0];
		TestEqual(TEXT("track's system"), T.System, 0);
		TestEqual(TEXT("rate rising"), T.SampleBirthRate(0.5f, 0.f), 20.f);
		TestTrue(TEXT("on, then off at 2 s"), T.SampleActive(1.5f) && !T.SampleActive(2.5f));
	}
	return true;
}

#endif
