// SPDX-License-Identifier: MIT
#include "CEWorld/CECoordinates.h"
#include "CEData/RenderRecords.h"
#include "HAL/IConsoleManager.h"

namespace
{
	void Mul(const double A[3][3], const double B[3][3], double Out[3][3])
	{
		for (int32 i = 0; i < 3; ++i)
			for (int32 j = 0; j < 3; ++j)
				Out[i][j] = A[i][0] * B[0][j] + A[i][1] * B[1][j] + A[i][2] * B[2][j];
	}
}

void CEWorld::GameRotationMatrix(const FVector3f& R, double OutM[3][3])
{
	const double cx = FMath::Cos(-double(R.X)), sx = FMath::Sin(-double(R.X));
	const double cy = FMath::Cos(-double(R.Y)), sy = FMath::Sin(-double(R.Y));
	const double cz = FMath::Cos(-double(R.Z)), sz = FMath::Sin(-double(R.Z));
	const double Rx[3][3] = { { 1, 0, 0 }, { 0, cx, -sx }, { 0, sx, cx } };
	const double Ry[3][3] = { { cy, 0, sy }, { 0, 1, 0 }, { -sy, 0, cy } };
	const double Rz[3][3] = { { cz, -sz, 0 }, { sz, cz, 0 }, { 0, 0, 1 } };
	double XY[3][3];
	Mul(Rx, Ry, XY);
	Mul(XY, Rz, OutM);
}

FQuat CEWorld::ToUnrealRotation(const FVector3f& RadiansXYZ)
{
	double G[3][3];
	GameRotationMatrix(RadiansXYZ, G);
	// Mirror Y on both sides: U = S G S, S = diag(1, -1, 1).
	const double S[3] = { 1, -1, 1 };
	double U[3][3];
	for (int32 i = 0; i < 3; ++i)
		for (int32 j = 0; j < 3; ++j)
			U[i][j] = S[i] * G[i][j] * S[j];
	// FMatrix is row-vector: row i is the image of basis vector i (column i of U).
	const FMatrix M(
		FPlane(U[0][0], U[1][0], U[2][0], 0),
		FPlane(U[0][1], U[1][1], U[2][1], 0),
		FPlane(U[0][2], U[1][2], U[2][2], 0),
		FPlane(0, 0, 0, 1));
	return FQuat(M).GetNormalized();
}

FVector3f CEWorld::ToGameRotation(const FQuat& Rotation)
{
	// U (column vectors) from the row-vector matrix; G = S U S; G = Rx(a) Ry(b) Rz(c) with a, b, c the negated angles:
	// G[0][2] = sin b, G[1][2] = -sin a cos b, G[2][2] = cos a cos b, G[0][1] = -cos b sin c, G[0][0] = cos b cos c.
	const FMatrix M = FQuatRotationMatrix(Rotation.GetNormalized());
	const double S[3] = { 1, -1, 1 };
	double G[3][3];
	for (int32 i = 0; i < 3; ++i)
		for (int32 j = 0; j < 3; ++j)
			G[i][j] = S[i] * M.M[j][i] * S[j];
	const double B = FMath::Asin(FMath::Clamp(G[0][2], -1.0, 1.0));
	const double A = FMath::Atan2(-G[1][2], G[2][2]);
	const double C = FMath::Atan2(-G[0][1], G[0][0]);
	return FVector3f(float(-A), float(-B), float(-C));
}

FTransform CEWorld::ToUnrealTransform(const FPlacement& Placement)
{
	return FTransform(ToUnrealRotation(Placement.Rotation), ToUnrealPosition(Placement.Position), FVector(Placement.Scale));
}

FPlacement CEWorld::GlidePlacement(const FPlacement& From, const FPlacement& To, float Alpha)
{
	const float A = FMath::Clamp(Alpha, 0.f, 1.f);
	FPlacement Out = To;
	Out.Position = FMath::Lerp(From.Position, To.Position, A);
	Out.Scale = FMath::Lerp(From.Scale, To.Scale, A);
	for (int32 i = 0; i < 3; ++i)
	{
		const float Turn = FMath::UnwindRadians(To.Rotation[i] - From.Rotation[i]);
		Out.Rotation[i] = A >= 1.f ? To.Rotation[i] : From.Rotation[i] + Turn * A;
	}
	return Out;
}

float CEWorld::GlideSeconds(const FPlacement& From, const FPlacement& To, float Speed, float RotationSpeedDegrees)
{
	float Seconds = Speed > 0.f ? FVector3f::Dist(From.Position, To.Position) / Speed : 0.f;
	if (RotationSpeedDegrees > 0.f)
	{
		float Turn = 0.f;
		for (int32 i = 0; i < 3; ++i) Turn = FMath::Max(Turn, FMath::Abs(FMath::RadiansToDegrees(FMath::UnwindRadians(To.Rotation[i] - From.Rotation[i]))));
		Seconds = FMath::Max(Seconds, Turn / RotationSpeedDegrees);
	}
	return Seconds;
}

static TAutoConsoleVariable<bool> CVarAmbientSkyOnZNeg(TEXT("ce.Lighting.AmbientSkyOnZNeg"), true,
	TEXT("Directional ambient (weathers, cells, lighting templates): the game's Z- colour lights from above (true), ")
	TEXT("or read as the axis, Z+ from above (false; lit things from below with the sky)."));

bool CEWorld::AmbientSkyOnZNeg()
{
	return CVarAmbientSkyOnZNeg.GetValueOnAnyThread();
}
