#include "CETextureStreaming.h"

#include "CEWorld/CEWorldLog.h"
#include "Engine/Texture2D.h"
#include "HAL/IConsoleManager.h"
#include "Streaming/TextureMipDataProvider.h"
#include "TextureResource.h"
#include "Engine/TextureDefines.h"
#include "Serialization/BulkData.h"

namespace
{
	TAutoConsoleVariable<int32> CVarTextureStream(TEXT("ce.Texture.Stream"), 1,
		TEXT("Textures with mips stream them by on-screen size through Unreal's texture streamer (pool: the texture budget), instead of all mips in video memory. For textures loaded from then on."));

	/** Copies the requested mips from the texture's platform data (the DDS's mips, kept in memory). */
	class FCETextureMipProvider final : public FTextureMipDataProvider
	{
	public:
		explicit FCETextureMipProvider(const UTexture* Texture)
			: FTextureMipDataProvider(Texture, ETickState::Init, ETickThread::Async)
		{
		}

		virtual void Init(const FTextureUpdateContext& Context, const FTextureUpdateSyncOptions& SyncOptions) override
		{
			AdvanceTo(ETickState::GetMips, ETickThread::Async);
		}

		virtual int32 GetMips(const FTextureUpdateContext& Context, int32 StartingMipIndex, const FTextureMipInfoArray& MipInfos, const FTextureUpdateSyncOptions& SyncOptions) override
		{
			for (int32 MipIndex = StartingMipIndex; MipIndex < CurrentFirstLODIdx; ++MipIndex)
			{
				const FTexture2DMipMap* Mip = Context.MipsView.IsValidIndex(MipIndex) ? Context.MipsView[MipIndex] : nullptr;
				const FTextureMipInfo* Info = MipInfos.IsValidIndex(MipIndex) ? &MipInfos[MipIndex] : nullptr;
				const int64 Size = Mip ? Mip->BulkData.GetBulkDataSize() : 0;
				if (!Info || !Info->DestData || Size <= 0 || (Info->DataSize && uint64(Size) > Info->DataSize))
				{
					bFailed = true;
					AdvanceTo(ETickState::CleanUp, ETickThread::Async);
					return MipIndex; // the update is cancelled
				}
				const void* Src = Mip->BulkData.LockReadOnly();
				FMemory::Memcpy(Info->DestData, Src, Size);
				Mip->BulkData.Unlock();
				// The streamer's buffer can be padded past the mip (alignment).
				if (Info->DataSize > uint64(Size)) FMemory::Memzero(static_cast<uint8*>(Info->DestData) + Size, Info->DataSize - Size);
			}
			AdvanceTo(ETickState::PollMips, ETickThread::Async);
			return CurrentFirstLODIdx;
		}

		virtual bool PollMips(const FTextureUpdateSyncOptions& SyncOptions) override
		{
			AdvanceTo(ETickState::CleanUp, ETickThread::Async);
			return !bFailed;
		}

		virtual void CleanUp(const FTextureUpdateSyncOptions& SyncOptions) override
		{
			AdvanceTo(ETickState::Done, ETickThread::None);
		}

		virtual void Cancel(const FTextureUpdateSyncOptions& SyncOptions) override
		{
			AdvanceTo(ETickState::Done, ETickThread::None);
		}

		virtual ETickThread GetCancelThread() const override
		{
			return ETickThread::None;
		}

	private:
		bool bFailed = false;
	};
}

FTextureMipDataProvider* UCETextureMipProviderFactory::AllocateMipDataProvider(UTexture* Asset)
{
	return Asset ? new FCETextureMipProvider(Asset) : nullptr;
}

bool CETextureStreaming::IsEnabled()
{
	return CVarTextureStream.GetValueOnGameThread() != 0;
}

void CETextureStreaming::MakeStreamable(UTexture2D& Texture, UCETextureMipProviderFactory& Factory)
{
	Texture.NeverStream = false;
	Texture.AddAssetUserData(&Factory);
	// A packaged game streams only the mips a cooked texture keeps outside its package (FTexturePlatformData::
	// GetNumNonStreamingMips counts from the top mip down while the payload is "not inline"); ours are all in memory.
	// Mark the top ones so, leaving the smallest resident as the editor does. The flag changes nothing else: the data
	// stays loaded (it has no chunk to load from, so it's never discarded) and our provider copies from it.
	if (FPlatformProperties::RequiresCookedData())
	{
		if (FTexturePlatformData* Platform = Texture.GetPlatformData())
		{
			const int32 Resident = FMath::Clamp(UTexture2D::GetStaticMinTextureResidentMipCount(), 1, Platform->Mips.Num());
			for (int32 MipIndex = 0; MipIndex < Platform->Mips.Num() - Resident; ++MipIndex)
			{
				Platform->Mips[MipIndex].BulkData.SetBulkDataFlags(BULKDATA_PayloadAtEndOfFile);
			}
		}
	}
}

void CETextureStreaming::ApplyPoolSize(int64 BudgetBytes)
{
	static int64 Applied = -1;
	if (BudgetBytes <= 0 || BudgetBytes == Applied) return;
	Applied = BudgetBytes;
	if (IConsoleVariable* Pool = IConsoleManager::Get().FindConsoleVariable(TEXT("r.Streaming.PoolSize")))
	{
		const int32 MB = int32(BudgetBytes / 1048576);
		Pool->Set(MB, ECVF_SetByCode);
		UE_LOG(LogCEWorld, Log, TEXT("Texture streaming: pool %d MB"), MB);
	}
}
