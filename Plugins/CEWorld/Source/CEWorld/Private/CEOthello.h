// SPDX-License-Identifier: MIT
// Othello for the mods' minigames (Commonwealth Home Shopping's, the magazine gacha shop's): the board as 64 cells
// (row * 8 + column), 0 empty, 1 and 2 the stones; moves, flips and an alpha-beta search.
#pragma once

#include "CoreMinimal.h"

namespace CEOthello
{
/** Othello: 64 cells, 0 empty, 1 and 2 the stones (3 marks a legal move for the menu). */
using FBoard = TArray<int32, TInlineAllocator<64>>;
inline constexpr int32 Directions[8][2] = { { -1, -1 }, { -1, 0 }, { -1, 1 }, { 0, -1 }, { 0, 1 }, { 1, -1 }, { 1, 0 }, { 1, 1 } };

inline TArray<int32> OthelloFlips(const FBoard& B, int32 Cell, int32 Color)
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
inline TArray<int32> OthelloMoves(const FBoard& B, int32 Color)
{
	TArray<int32> Moves;
	for (int32 i = 0; i < 64; ++i) if (B[i] == 0 && OthelloFlips(B, i, Color).Num()) Moves.Add(i);
	return Moves;
}
inline FBoard OthelloPlay(const FBoard& B, int32 Cell, int32 Color)
{
	FBoard Out = B;
	for (int32 F : OthelloFlips(B, Cell, Color)) Out[F] = Color;
	Out[Cell] = Color;
	return Out;
}
/** Corners best, the squares next to them worst, edges good: the classic weights, plus mobility. */
inline int32 OthelloScore(const FBoard& B, int32 Color)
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
inline int32 OthelloSearch(const FBoard& B, int32 Color, int32 ToMove, int32 Depth, int32 Alpha, int32 Beta)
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
}
