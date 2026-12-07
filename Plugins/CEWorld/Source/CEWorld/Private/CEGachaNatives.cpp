// SPDX-License-Identifier: MIT
// Custom Magazine Gacha Shop's F4SE plugin (AddUniqueManga.dll), done by the engine: the AU_AddUniqueManga global
// natives its minigame quests call (Othello, Connect 4, Pentago, Hex 9x9, Minesweeper). Worked out from the mod's
// compiled Papyrus (what each quest passes and what it does with the answers); nothing of the plugin itself is used.
//
// The quests keep the boards on the table themselves and ask the plugin for the rules and the computer's moves:
//  - Othello: 64 cells (row * 8 + column), 0 empty, 1 black (the player), 2 white (the computer), 3 a legal move.
//    getOthelloComputerLocation's answer is the cell plus a tenth of the seconds it thought (the quest waits the rest
//    of 0.8 s), -1 for none.
//  - Connect 4: 7 columns of 6, the player 1, the computer 2, only in here (the quest keeps the stack heights).
//    calcConnectGameStat: 0 on, 1 the computer won, 2 the player won, 3 a full board.
//  - Pentago: 6x6 (row * 6 + column), the player 1, the computer -1, quadrants 0 top left, 1 top right, 2 bottom left,
//    3 bottom right, turned -1 anticlockwise or +1 clockwise. checkPentagoWin: [state as Connect 4's, line (0 a row,
//    1 a column, 2 a diagonal down to the right, 3 one down to the left), its top (leftmost) cell's row and column].
//  - Hex 9x9 (row * 9 + column, each row half a cell further right): the player joins top and bottom, the computer
//    left and right; the computer weighs its moves by random playouts (more on harder games).
//  - Minesweeper: 10x10, 9 a mine, else how many mines are next to the cell; never a mine on or by the first cell.

#include "CEOthello.h"
#include "CEWorld/CEGameData.h"
#include "CEWorld/CEScriptSubsystem.h"
#include "CEWorld/CEWorldLog.h"
#include "CEScript/ScriptVM.h"
#include "HAL/PlatformTime.h"
#include "Math/RandomStream.h"

using namespace CEScript;

namespace
{
	using SV = FScriptValue;
	const TCHAR* GachaClass = TEXT("AU_AddUniqueManga");

	SV IntArray(const TArray<int32>& Values)
	{
		TSharedPtr<CEScript::FScriptArray> Out = MakeShared<CEScript::FScriptArray>();
		Out->ElementType = TEXT("Int");
		for (int32 V : Values) Out->Items.Add(SV::MakeInt(V));
		return SV::MakeArray(Out);
	}
	TArray<int32> IntsOf(const FNativeCall& C, int32 i)
	{
		TArray<int32> Out;
		if (C.Args.IsValidIndex(i) && C.Args[i].Array) for (const SV& V : C.Args[i].Array->Items) Out.Add(V.AsInt());
		return Out;
	}
	int32 IntArg(const FNativeCall& C, int32 i, int32 Default = 0) { return C.Args.IsValidIndex(i) ? C.Args[i].AsInt() : Default; }

	// ---------------------------------------------------------------- Connect 4
	constexpr int32 C4Cols = 7, C4Rows = 6;
	struct FConnect4
	{
		int32 Cells[C4Cols][C4Rows] = {}; // [column][row from the bottom]
		int32 Heights[C4Cols] = {};
		bool Drop(int32 Col, int32 Who)
		{
			if (Col < 0 || Col >= C4Cols || Heights[Col] >= C4Rows) return false;
			Cells[Col][Heights[Col]++] = Who;
			return true;
		}
		void Undo(int32 Col) { Cells[Col][--Heights[Col]] = 0; }
		bool Full() const { for (int32 H : Heights) if (H < C4Rows) return false; return true; }
		int32 At(int32 Col, int32 Row) const { return Col >= 0 && Col < C4Cols && Row >= 0 && Row < C4Rows ? Cells[Col][Row] : -1; }
		bool Won(int32 Who) const
		{
			static const int32 Dirs[4][2] = { { 1, 0 }, { 0, 1 }, { 1, 1 }, { 1, -1 } };
			for (int32 c = 0; c < C4Cols; ++c) for (int32 r = 0; r < C4Rows; ++r)
			{
				if (Cells[c][r] != Who) continue;
				for (const auto& D : Dirs)
				{
					int32 n = 1;
					while (n < 4 && At(c + D[0] * n, r + D[1] * n) == Who) ++n;
					if (n == 4) return true;
				}
			}
			return false;
		}
		/** Every window of four: open ones (no stones of the other) count for whoever is in them. */
		int32 Score(int32 Who) const
		{
			static const int32 Dirs[4][2] = { { 1, 0 }, { 0, 1 }, { 1, 1 }, { 1, -1 } };
			static const int32 Worth[5] = { 0, 1, 8, 60, 100000 };
			int32 Total = 0;
			for (int32 c = 0; c < C4Cols; ++c) for (int32 r = 0; r < C4Rows; ++r) for (const auto& D : Dirs)
			{
				if (At(c + D[0] * 3, r + D[1] * 3) < 0) continue;
				int32 Mine = 0, Theirs = 0;
				for (int32 n = 0; n < 4; ++n) { const int32 V = At(c + D[0] * n, r + D[1] * n); Mine += V == Who; Theirs += V == 3 - Who; }
				if (!Theirs) Total += Worth[Mine];
				else if (!Mine) Total -= Worth[Theirs] + (Theirs == 3 ? 40 : 0);
			}
			for (int32 r = 0; r < C4Rows; ++r) Total += (Cells[3][r] == Who ? 3 : Cells[3][r] == 3 - Who ? -3 : 0);
			return Total;
		}
		int32 Search(int32 Me, int32 ToMove, int32 Depth, int32 Alpha, int32 Beta)
		{
			if (Won(Me)) return 1000000 + Depth;
			if (Won(3 - Me)) return -1000000 - Depth;
			if (Full()) return 0;
			if (Depth <= 0) return Score(Me);
			static const int32 Order[C4Cols] = { 3, 2, 4, 1, 5, 0, 6 };
			const bool bMine = ToMove == Me;
			for (int32 Col : Order)
			{
				if (!Drop(Col, ToMove)) continue;
				const int32 V = Search(Me, 3 - ToMove, Depth - 1, Alpha, Beta);
				Undo(Col);
				if (bMine) Alpha = FMath::Max(Alpha, V); else Beta = FMath::Min(Beta, V);
				if (Alpha >= Beta) break;
			}
			return bMine ? Alpha : Beta;
		}
	};

	// ---------------------------------------------------------------- Pentago
	struct FPentago
	{
		int32 Cells[36] = {};
		int32 At(int32 R, int32 C) const { return Cells[R * 6 + C]; }
		void Rotate(int32 Quad, int32 Dir)
		{
			const int32 R0 = (Quad / 2) * 3, C0 = (Quad % 2) * 3;
			int32 Old[3][3];
			for (int32 r = 0; r < 3; ++r) for (int32 c = 0; c < 3; ++c) Old[r][c] = Cells[(R0 + r) * 6 + C0 + c];
			for (int32 r = 0; r < 3; ++r) for (int32 c = 0; c < 3; ++c)
			{
				Cells[(R0 + r) * 6 + C0 + c] = Dir > 0 ? Old[2 - c][r] : Old[c][2 - r];
			}
		}
		bool Full() const { for (int32 V : Cells) if (!V) return false; return true; }
		/** A line of five of Who's: its kind (0 row, 1 column, 2 down right, 3 down left) and top cell. */
		bool Five(int32 Who, int32& Kind, int32& Row, int32& Col) const
		{
			static const int32 Dirs[4][2] = { { 0, 1 }, { 1, 0 }, { 1, 1 }, { 1, -1 } };
			for (int32 k = 0; k < 4; ++k) for (int32 r = 0; r < 6; ++r) for (int32 c = 0; c < 6; ++c)
			{
				const int32 Er = r + Dirs[k][0] * 4, Ec = c + Dirs[k][1] * 4;
				if (Er < 0 || Er > 5 || Ec < 0 || Ec > 5) continue;
				int32 n = 0;
				while (n < 5 && At(r + Dirs[k][0] * n, c + Dirs[k][1] * n) == Who) ++n;
				if (n == 5) { Kind = k; Row = r; Col = c; return true; }
			}
			return false;
		}
		bool Five(int32 Who) const { int32 K, R, C; return Five(Who, K, R, C); }
		int32 Score(int32 Who) const
		{
			static const int32 Dirs[4][2] = { { 0, 1 }, { 1, 0 }, { 1, 1 }, { 1, -1 } };
			static const int32 Worth[6] = { 0, 1, 6, 40, 300, 100000 };
			int32 Total = 0;
			for (int32 k = 0; k < 4; ++k) for (int32 r = 0; r < 6; ++r) for (int32 c = 0; c < 6; ++c)
			{
				const int32 Er = r + Dirs[k][0] * 4, Ec = c + Dirs[k][1] * 4;
				if (Er < 0 || Er > 5 || Ec < 0 || Ec > 5) continue;
				int32 Mine = 0, Theirs = 0;
				for (int32 n = 0; n < 5; ++n) { const int32 V = At(r + Dirs[k][0] * n, c + Dirs[k][1] * n); Mine += V == Who; Theirs += V == -Who; }
				if (!Theirs) Total += Worth[Mine];
				else if (!Mine) Total -= Worth[Theirs] * 2;
			}
			// The quadrants' centres hold their stones through every turn.
			for (int32 Centre : { 7, 10, 25, 28 }) Total += Cells[Centre] == Who ? 4 : Cells[Centre] == -Who ? -4 : 0;
			return Total;
		}
		/** After a whole turn: Who's lines and the other's (a line each is a draw). */
		int32 Outcome(int32 Who) const
		{
			const bool bMine = Five(Who), bTheirs = Five(-Who);
			if (bMine && bTheirs) return 0;
			if (bMine) return 1000000;
			if (bTheirs) return -1000000;
			return INT32_MIN;
		}
	};
	struct FPentagoMove { int32 Cell, Quad, Dir; };

	// ---------------------------------------------------------------- Hex
	struct FHex
	{
		int32 Size = 9;
		TArray<int32> Cells; // 0 empty, 1 the player (top to bottom), 2 the computer (left to right)
		void Reset(int32 InSize) { Size = FMath::Clamp(InSize, 3, 19); Cells.Init(0, Size * Size); }
		template <typename F> void Neighbours(int32 Cell, F&& Visit) const
		{
			const int32 R = Cell / Size, C = Cell % Size;
			static const int32 D[6][2] = { { 0, -1 }, { 0, 1 }, { -1, 0 }, { -1, 1 }, { 1, 0 }, { 1, -1 } };
			for (const auto& d : D)
			{
				const int32 r = R + d[0], c = C + d[1];
				if (r >= 0 && r < Size && c >= 0 && c < Size) Visit(r * Size + c);
			}
		}
		bool Joined(const TArray<int32>& Board, int32 Who) const
		{
			TArray<int32, TInlineAllocator<128>> Open;
			TBitArray<> Seen(false, Board.Num());
			for (int32 i = 0; i < Size; ++i)
			{
				const int32 Start = Who == 1 ? i : i * Size;
				if (Board[Start] == Who) { Open.Add(Start); Seen[Start] = true; }
			}
			while (Open.Num())
			{
				const int32 Cell = Open.Pop(EAllowShrinking::No);
				if ((Who == 1 ? Cell / Size : Cell % Size) == Size - 1) return true;
				Neighbours(Cell, [&](int32 N) { if (!Seen[N] && Board[N] == Who) { Seen[N] = true; Open.Add(N); } });
			}
			return false;
		}
		/** The computer's move: each empty cell's share of won random fills it was the computer's in. */
		int32 Choose(int32 Playouts, FRandomStream& Random) const
		{
			TArray<int32> Empty;
			for (int32 i = 0; i < Cells.Num(); ++i) if (!Cells[i]) Empty.Add(i);
			if (Empty.IsEmpty()) return INDEX_NONE;
			// A win now, or the player's next move's win blocked.
			for (const int32 Who : { 2, 1 })
			{
				TArray<int32> B = Cells;
				for (int32 Cell : Empty) { B[Cell] = Who; if (Joined(B, Who)) return Cell; B[Cell] = 0; }
			}
			TArray<int32> Wins, Plays;
			Wins.Init(0, Cells.Num());
			Plays.Init(0, Cells.Num());
			TArray<int32> Order = Empty, B;
			for (int32 p = 0; p < Playouts; ++p)
			{
				for (int32 i = Order.Num() - 1; i > 0; --i) Order.Swap(i, Random.RandRange(0, i));
				B = Cells;
				for (int32 i = 0; i < Order.Num(); ++i) B[Order[i]] = i % 2 == 0 ? 2 : 1;
				const bool bWon = !Joined(B, 1); // (a full Hex board has one winner)
				for (int32 i = 0; i < Order.Num(); i += 2) { ++Plays[Order[i]]; if (bWon) ++Wins[Order[i]]; }
			}
			int32 Best = Empty[0];
			float BestRate = -1.f;
			for (int32 Cell : Empty)
			{
				const float Rate = Plays[Cell] ? float(Wins[Cell]) / float(Plays[Cell]) : 0.f;
				if (Rate > BestRate) { BestRate = Rate; Best = Cell; }
			}
			return Best;
		}
	};
}

/** The minigames' boards between the quests' calls. */
struct FCEGachaState
{
	CEOthello::FBoard Othello;
	TArray<int32> OthelloMoves;
	FConnect4 Connect4;
	int32 Connect4Depth = 4;
	FPentago Pentago;
	int32 PentagoLevel = 1;
	FHex Hex;
	int32 HexLevel = 0;
	float HexSimulation = 2.5f;
	TArray<int32> Bombs;
	FRandomStream Random{ int32(FPlatformTime::Cycles()) };
};

void UCEScriptSubsystem::RegisterGachaNatives()
{
	const TSharedPtr<const FCEGameData> Data = GameData();
	if (!Data || !Data->HasF4sePlugin(TEXT("AddUniqueManga.dll"))) return;
	UE_LOG(LogCEWorld, Log, TEXT("Custom Magazine Gacha Shop: minigame natives"));
	FScriptVM& V = *VM;
	const FName Class(GachaClass);
	TSharedRef<FCEGachaState> S = MakeShared<FCEGachaState>();

	// ---- Shared
	V.RegisterNative(Class, TEXT("connectCalcTime"), [](FNativeCall& C) { C.Result = SV::MakeFloat(float(FPlatformTime::Seconds() - GStartTime)); });
	V.RegisterNative(Class, TEXT("setWorkshopBuildOrder"), [](FNativeCall&)
	{
		// (Its MCM's button: what the plugin reorders isn't in the mod's files; the build menu keeps its order.)
		UE_LOG(LogCEWorld, Log, TEXT("Custom Magazine Gacha Shop: setWorkshopBuildOrder (nothing to reorder)"));
	});

	// ---- Othello
	V.RegisterNative(Class, TEXT("getOtelloGameBoard"), [S](FNativeCall& C)
	{
		const TArray<int32> In = IntsOf(C, 0);
		const int32 Turn = IntArg(C, 1, 1) == 2 ? 2 : 1;
		S->Othello.SetNumZeroed(64);
		for (int32 i = 0; i < 64; ++i) S->Othello[i] = In.IsValidIndex(i) && (In[i] == 1 || In[i] == 2) ? In[i] : 0;
		S->OthelloMoves = CEOthello::OthelloMoves(S->Othello, Turn);
		TArray<int32> Out(S->Othello.GetData(), 64);
		for (int32 Move : S->OthelloMoves) Out[Move] = 3;
		C.Result = IntArray(Out);
	});
	V.RegisterNative(Class, TEXT("getOtelloCanLocations"), [S](FNativeCall& C) { C.Result = IntArray(S->OthelloMoves); });
	V.RegisterNative(Class, TEXT("getOthelloComputerLocation"), [S](FNativeCall& C)
	{
		const double Start = FPlatformTime::Seconds();
		const TArray<int32> In = IntsOf(C, 0);
		CEOthello::FBoard Board;
		Board.SetNumZeroed(64);
		for (int32 i = 0; i < 64; ++i) Board[i] = In.IsValidIndex(i) && (In[i] == 1 || In[i] == 2) ? In[i] : 0;
		const int32 Depth = FMath::Clamp(IntArg(C, 1, 3), 1, 6);
		const int32 Color = 2;
		const TArray<int32> Moves = CEOthello::OthelloMoves(Board, Color);
		if (Moves.IsEmpty()) { C.Result = SV::MakeFloat(-1.f); return; }
		int32 Best = Moves[0], BestScore = TNumericLimits<int32>::Lowest();
		for (int32 Move : Moves)
		{
			const int32 Score = CEOthello::OthelloSearch(CEOthello::OthelloPlay(Board, Move, Color), Color, 3 - Color, Depth - 1, TNumericLimits<int32>::Lowest(), TNumericLimits<int32>::Max());
			if (Score > BestScore || (Score == BestScore && S->Random.FRand() < 0.5f)) { BestScore = Score; Best = Move; }
		}
		// The time it thought, a tenth of it after the point (the quest waits out the rest of its 0.8 s).
		const float Thought = FMath::Clamp(float(FPlatformTime::Seconds() - Start), 0.f, 0.79f);
		C.Result = SV::MakeFloat(float(Best) + Thought / 10.f);
	});

	// ---- Connect 4
	V.RegisterNative(Class, TEXT("connect4Start"), [S](FNativeCall& C)
	{
		S->Connect4 = FConnect4();
		S->Connect4Depth = FMath::Clamp(IntArg(C, 0, 4), 1, 7);
	});
	V.RegisterNative(Class, TEXT("firstCPULocationDifficultHard"), [S](FNativeCall& C)
	{
		const int32 Col = S->Random.FRand() < 0.7f ? 3 : S->Random.RandRange(2, 4);
		S->Connect4.Drop(Col, 2);
		C.Result = SV::MakeInt(Col);
	});
	V.RegisterNative(Class, TEXT("buildConnectPlayerStone"), [S](FNativeCall& C) { C.Result = SV::MakeBool(S->Connect4.Drop(IntArg(C, 0, -1), 1)); });
	V.RegisterNative(Class, TEXT("connectCPUColumnLocation"), [S](FNativeCall& C)
	{
		FConnect4& B = S->Connect4;
		static const int32 Order[C4Cols] = { 3, 2, 4, 1, 5, 0, 6 };
		int32 Best = INDEX_NONE, BestScore = TNumericLimits<int32>::Lowest();
		for (int32 Col : Order)
		{
			if (!B.Drop(Col, 2)) continue;
			const int32 Score = B.Search(2, 1, S->Connect4Depth - 1, TNumericLimits<int32>::Lowest(), TNumericLimits<int32>::Max());
			B.Undo(Col);
			if (Score > BestScore) { BestScore = Score; Best = Col; }
		}
		if (Best != INDEX_NONE) B.Drop(Best, 2);
		C.Result = SV::MakeInt(Best == INDEX_NONE ? 0 : Best);
	});
	V.RegisterNative(Class, TEXT("calcConnectGameStat"), [S](FNativeCall& C)
	{
		const FConnect4& B = S->Connect4;
		C.Result = SV::MakeInt(B.Won(1) ? 2 : B.Won(2) ? 1 : B.Full() ? 3 : 0);
	});

	// ---- Pentago
	V.RegisterNative(Class, TEXT("pentagoGameStart"), [S](FNativeCall& C)
	{
		S->Pentago = FPentago();
		S->PentagoLevel = FMath::Clamp(IntArg(C, 0, 1), 0, 2);
	});
	V.RegisterNative(Class, TEXT("pentagoPlayerMove"), [S](FNativeCall& C)
	{
		const int32 Cell = IntArg(C, 0, -1);
		const bool bOk = Cell >= 0 && Cell < 36 && !S->Pentago.Cells[Cell];
		if (bOk) S->Pentago.Cells[Cell] = 1;
		C.Result = SV::MakeBool(bOk);
	});
	V.RegisterNative(Class, TEXT("pentagoPlayerRorate"), [S](FNativeCall& C)
	{
		const int32 Quad = IntArg(C, 0, -1);
		if (Quad >= 0 && Quad < 4) S->Pentago.Rotate(Quad, IntArg(C, 1, 1) < 0 ? -1 : 1);
	});
	auto QuadStones = [S](const FNativeCall& C, bool bColours)
	{
		const int32 Quad = FMath::Clamp(IntArg(C, 0, 0), 0, 3);
		const int32 R0 = (Quad / 2) * 3, C0 = (Quad % 2) * 3;
		TArray<int32> Out;
		for (int32 r = 0; r < 3; ++r) for (int32 c = 0; c < 3; ++c)
		{
			const int32 Cell = (R0 + r) * 6 + C0 + c;
			if (S->Pentago.Cells[Cell]) Out.Add(bColours ? S->Pentago.Cells[Cell] : Cell);
		}
		return IntArray(Out);
	};
	V.RegisterNative(Class, TEXT("getRotateStoneLocation"), [QuadStones](FNativeCall& C) { C.Result = QuadStones(C, false); });
	V.RegisterNative(Class, TEXT("getRotateStoneColor"), [QuadStones](FNativeCall& C) { C.Result = QuadStones(C, true); });
	V.RegisterNative(Class, TEXT("pentagoCpuMove"), [S](FNativeCall& C)
	{
		FPentago& B = S->Pentago;
		TArray<FPentagoMove> Moves;
		for (int32 Cell = 0; Cell < 36; ++Cell) if (!B.Cells[Cell]) for (int32 Quad = 0; Quad < 4; ++Quad) for (int32 Dir : { -1, 1 }) Moves.Add({ Cell, Quad, Dir });
		if (Moves.IsEmpty()) { C.Result = IntArray({ 0, 0, 0, 1 }); return; }
		auto Apply = [](FPentago P, const FPentagoMove& M, int32 Who) { P.Cells[M.Cell] = Who; P.Rotate(M.Quad, M.Dir); return P; };
		// Easy: the best placement now (with some noise); normal: now; hard: against the player's best answer.
		FPentagoMove Best = Moves[0];
		int32 BestScore = TNumericLimits<int32>::Lowest();
		for (const FPentagoMove& M : Moves)
		{
			const FPentago After = Apply(B, M, -1);
			int32 Score = After.Outcome(-1);
			if (Score == INT32_MIN)
			{
				if (S->PentagoLevel >= 2)
				{
					// The player's best reply (their placements only checked for a win or the position).
					Score = TNumericLimits<int32>::Max();
					for (const FPentagoMove& R : Moves)
					{
						if (R.Cell == M.Cell) continue;
						const FPentago Reply = Apply(After, R, 1);
						const int32 Result = Reply.Outcome(-1);
						Score = FMath::Min(Score, Result == INT32_MIN ? Reply.Score(-1) : Result);
						if (Score <= BestScore) break;
					}
				}
				else Score = After.Score(-1) + (S->PentagoLevel == 0 ? S->Random.RandRange(-60, 60) : 0);
			}
			if (Score > BestScore || (Score == BestScore && S->Random.FRand() < 0.3f)) { BestScore = Score; Best = M; }
		}
		B = Apply(B, Best, -1);
		C.Result = IntArray({ Best.Cell / 6, Best.Cell % 6, Best.Quad, Best.Dir });
	});
	V.RegisterNative(Class, TEXT("checkPentagoWin"), [S](FNativeCall& C)
	{
		const FPentago& B = S->Pentago;
		int32 PK = 0, PR = 0, PC = 0, CK = 0, CR = 0, CC = 0;
		const bool bPlayer = B.Five(1, PK, PR, PC), bCpu = B.Five(-1, CK, CR, CC);
		if (bPlayer && bCpu) C.Result = IntArray({ 3, PK, PR, PC });
		else if (bPlayer) C.Result = IntArray({ 2, PK, PR, PC });
		else if (bCpu) C.Result = IntArray({ 1, CK, CR, CC });
		else C.Result = IntArray({ B.Full() ? 3 : 0, 0, 0, 0 });
	});

	// ---- Hex
	V.RegisterNative(Class, TEXT("startGameHex9x9"), [S](FNativeCall& C)
	{
		S->HexLevel = FMath::Clamp(IntArg(C, 0, 0), 0, 2);
		S->HexSimulation = C.Args.IsValidIndex(1) ? FMath::Clamp(C.Args[1].AsFloat(), 0.5f, 10.f) : 2.5f;
		S->Hex.Reset(IntArg(C, 2, 9));
	});
	V.RegisterNative(Class, TEXT("hex9x9PlayerMove"), [S](FNativeCall& C)
	{
		FHex& H = S->Hex;
		const int32 R = IntArg(C, 0, -1), Col = IntArg(C, 1, -1);
		const bool bOk = R >= 0 && R < H.Size && Col >= 0 && Col < H.Size && !H.Cells[R * H.Size + Col];
		if (bOk) H.Cells[R * H.Size + Col] = 1;
		C.Result = SV::MakeBool(bOk);
	});
	V.RegisterNative(Class, TEXT("hex9x9CpuMove"), [S](FNativeCall& C)
	{
		FHex& H = S->Hex;
		const int32 Playouts = FMath::RoundToInt(S->HexSimulation * (S->HexLevel == 0 ? 120.f : 400.f));
		const int32 Cell = H.Choose(Playouts, S->Random);
		if (Cell == INDEX_NONE) { C.Result = IntArray({ 0, 0 }); return; }
		H.Cells[Cell] = 2;
		C.Result = IntArray({ Cell / H.Size, Cell % H.Size });
	});
	V.RegisterNative(Class, TEXT("checkGameWin"), [S](FNativeCall& C)
	{
		const bool bPlayer = C.Args.IsValidIndex(0) && C.Args[0].AsBool();
		C.Result = SV::MakeBool(S->Hex.Joined(S->Hex.Cells, bPlayer ? 1 : 2));
	});

	// ---- Minesweeper
	V.RegisterNative(Class, TEXT("getMineArray"), [S](FNativeCall& C)
	{
		const int32 First = FMath::Clamp(IntArg(C, 0, 0), 0, 99);
		const int32 Count = FMath::Clamp(IntArg(C, 1, 12), 1, 90);
		auto Near = [](int32 A, int32 B) { return FMath::Abs(A / 10 - B / 10) <= 1 && FMath::Abs(A % 10 - B % 10) <= 1; };
		TArray<int32> Free;
		for (int32 i = 0; i < 100; ++i) if (!Near(i, First)) Free.Add(i);
		for (int32 i = Free.Num() - 1; i > 0; --i) Free.Swap(i, S->Random.RandRange(0, i));
		S->Bombs = TArray<int32>(Free.GetData(), FMath::Min(Count, Free.Num()));
		TArray<int32> Out;
		Out.Init(0, 100);
		for (int32 Bomb : S->Bombs) Out[Bomb] = 9;
		for (int32 i = 0; i < 100; ++i)
		{
			if (Out[i] == 9) continue;
			for (int32 Bomb : S->Bombs) if (Near(i, Bomb)) ++Out[i];
		}
		C.Result = IntArray(Out);
	});
	V.RegisterNative(Class, TEXT("getBombArray"), [S](FNativeCall& C) { C.Result = IntArray(S->Bombs); });
}
