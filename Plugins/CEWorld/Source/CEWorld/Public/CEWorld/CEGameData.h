// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/DataVfs.h"
#include "CEData/FormDatabase.h"
#include "CEData/LoadOrder.h"

/**
 * Everything read from the player's install that the world needs: load
 * order, form database and the mounted data folder (archives + loose files).
 * Immutable once loaded; safe to read from any thread.
 */
class CEWORLD_API FCEGameData
{
public:
	struct FSource
	{
		/** Mod Organizer 2 instance folder and profile (empty = the instance's selected one). */
		FString Mo2Instance;
		FString Mo2Profile;

		/**
		 * From the command line (-CEMo2="..." -CEMo2Profile="...") or, for
		 * development, TestData/testdata.ini [Mo2] Instance/Profile.
		 */
		static FSource FromCommandLineOrTestData();
		bool IsSet() const { return !Mo2Instance.IsEmpty(); }
	};

	static TSharedPtr<FCEGameData> Load(const FSource& Source, FString& OutError);

	const FLoadOrder& GetLoadOrder() const { return LoadOrder; }
	const FFormDatabase& GetDatabase() const { return Database; }
	const FDataVfs& GetVfs() const { return Vfs; }

private:
	FLoadOrder LoadOrder;
	FFormDatabase Database;
	FDataVfs Vfs;
};
