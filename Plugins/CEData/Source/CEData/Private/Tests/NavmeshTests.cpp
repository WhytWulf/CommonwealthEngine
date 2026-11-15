// SPDX-License-Identifier: MIT
#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "CEData/Navmesh.h"
#include "CEData/RecordData.h"
#include "CEData/PluginHeader.h"
#include "Misc/AutomationTest.h"

namespace NavmeshTests
{
	template <typename T> void Put(TArray<uint8>& Out, const T& V) { Out.Append(reinterpret_cast<const uint8*>(&V), sizeof(T)); }

	FRecordData Record(const TArray<uint8>& Nvnm)
	{
		FRecordData R;
		R.Type = CEData::MakeTag("NAVM");
		R.Plugin = FName(TEXT("Test.esm"));
		const uint32 Tag = CEData::MakeTag("NVNM");
		R.Data.Append(reinterpret_cast<const uint8*>(&Tag), 4);
		const uint16 Size = uint16(Nvnm.Num());
		R.Data.Append(reinterpret_cast<const uint8*>(&Size), 2);
		R.Data.Append(Nvnm);
		FString Error;
		R.ParseFields(Error);
		return R;
	}
}

/** NVNM: an interior navmesh's vertices, triangles (with an edge link), edge links and door links. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCENavmeshDecodeTest, "CommonwealthEngine.Data.Navmesh",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FCENavmeshDecodeTest::RunTest(const FString&)
{
	using namespace NavmeshTests;
	TArray<uint8> B;
	Put(B, uint32(15));
	Put(B, uint32(0xA5A5A5A5)); // CRC
	Put(B, uint32(0));          // no worldspace: an interior
	Put(B, uint32(0x1E5D));     // its cell
	Put(B, uint32(3));
	for (const FVector3f V : { FVector3f(0, 0, 0), FVector3f(100, 0, 0), FVector3f(0, 100, 5) }) { Put(B, V.X); Put(B, V.Y); Put(B, V.Z); }
	Put(B, uint32(1));
	Put(B, uint16(0)); Put(B, uint16(1)); Put(B, uint16(2));
	Put(B, int16(-1)); Put(B, int16(0)); Put(B, int16(-1)); // edge 1-2: edge link 0
	Put(B, 0.f); Put(B, uint8(0));
	Put(B, uint16(0x2 | 0x400)); // edge 1-2 link, door
	Put(B, uint16(0));
	Put(B, uint32(1));
	Put(B, uint32(0)); Put(B, uint32(0x1234)); Put(B, int16(7)); Put(B, uint8(2));
	Put(B, uint32(1));
	Put(B, int16(0)); Put(B, uint32(0xBEEF)); Put(B, uint32(0x5678));
	for (int32 i = 0; i < 3; ++i) Put(B, uint32(0)); // cover, cover map, waypoints

	FNavmesh Mesh;
	FString Error;
	if (!TestTrue(FString::Printf(TEXT("decodes (%s)"), *Error), CEData::DecodeNavmesh(Record(B), Mesh, &Error))) return false;
	TestEqual(TEXT("its cell"), Mesh.Cell.LocalId, 0x1E5Du);
	TestTrue(TEXT("no worldspace"), Mesh.World.IsNull());
	TestEqual(TEXT("vertices"), Mesh.Vertices.Num(), 3);
	TestEqual(TEXT("vertex height"), Mesh.Vertices[2].Z, 5.f);
	if (!TestEqual(TEXT("triangles"), Mesh.Triangles.Num(), 1)) return false;
	TestTrue(TEXT("edge 1-2 links out"), Mesh.Triangles[0].IsEdgeLink(1));
	TestEqual(TEXT("to link 0"), int32(Mesh.Triangles[0].Edge[1]), 0);
	TestTrue(TEXT("a door triangle"), (Mesh.Triangles[0].Flags & FNavmesh::FTriangle::Door) != 0);
	if (TestEqual(TEXT("edge links"), Mesh.EdgeLinks.Num(), 1))
	{
		TestEqual(TEXT("into navmesh"), Mesh.EdgeLinks[0].Navmesh.LocalId, 0x1234u);
		TestEqual(TEXT("its triangle"), int32(Mesh.EdgeLinks[0].Triangle), 7);
	}
	if (TestEqual(TEXT("door links"), Mesh.DoorLinks.Num(), 1)) TestEqual(TEXT("the door"), Mesh.DoorLinks[0].Door.LocalId, 0x5678u);

	TArray<uint8> Short = B;
	Short.SetNum(40);
	TestFalse(TEXT("cut short fails"), CEData::DecodeNavmesh(Record(Short), Mesh));
	TArray<uint8> Old = B;
	Old[0] = 12;
	TestFalse(TEXT("other versions fail"), CEData::DecodeNavmesh(Record(Old), Mesh));
	return true;
}

#endif
