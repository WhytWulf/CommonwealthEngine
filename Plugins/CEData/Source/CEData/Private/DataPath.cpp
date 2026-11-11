// SPDX-License-Identifier: MIT
#include "CEData/DataPath.h"

FString CEData::NormalizeDataPath(FStringView Path)
{
	FString Out(Path);
	Out.ReplaceCharInline(TEXT('\\'), TEXT('/'));
	Out.ToLowerInline();

	int32 Start = 0;
	while (Start < Out.Len() && Out[Start] == TEXT('/'))
	{
		++Start;
	}
	if (FStringView(Out).Mid(Start).StartsWith(TEXT("data/")))
	{
		Start += 5;
	}
	if (Start > 0)
	{
		Out.RightChopInline(Start);
	}
	return Out;
}
