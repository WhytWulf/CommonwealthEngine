#include "CETextureStreaming.h"

#include "CEWorld/CEWorldLog.h"
#include "Engine/Texture2D.h"
#include "HAL/IConsoleManager.h"
#include "Streaming/TextureMipDataProvider.h"
#include "TextureResource.h"
#include "RHIStats.h"
#include "DynamicRHI.h"
#include "Engine/TextureDefines.h"
#include "Serialization/BulkData.h"

namespace
{
	/** The texture budget (the pool's most) and the pool now (r.Streaming.PoolSize, bytes). */
	int64 PoolCeiling = -1, PoolSet = -1;
	double LastAdapt = 0;

	void SetPool(int64 Bytes)
	{
		if (Bytes == PoolSet) return;
		PoolSet = Bytes;
		if (IConsoleVariable* Pool = IConsoleManager::Get().FindConsoleVariable(TEXT("r.Streaming.PoolSize"))) Pool->Set(int32(Bytes >> 20), ECVF_SetByCode);
	}

	TAutoConsoleVariable<bool> CVarAdaptPool(TEXT("ce.Texture.AdaptPool"), true,
		TEXT("The texture streaming pool shrinks when the game's video memory nears the budget Windows gives it, and grows back slowly, up to the texture budget."));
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
	if (BudgetBytes <= 0 || BudgetBytes == PoolCeiling) return;
	PoolCeiling = BudgetBytes;
	SetPool(CVarAdaptPool.GetValueOnGameThread() && PoolSet > 0 ? FMath::Min(PoolSet, BudgetBytes) : BudgetBytes);
	UE_LOG(LogCEWorld, Log, TEXT("Texture streaming: pool up to %lld MB"), BudgetBytes >> 20);
}

void CETextureStreaming::UpdateVideoMemory()
{
	const double Now = FPlatformTime::Seconds();
	if (Now - LastAdapt < 1.0) return;
	LastAdapt = Now;
	FRHIMemoryStats Stats;
	RHIGetMemoryStats(Stats);
	if (Stats.BudgetLocal == 0) return;
	FTextureMemoryStats Textures;
	RHIGetTextureMemoryStats(Textures);
	const int64 Budget = int64(Stats.BudgetLocal), Used = int64(Stats.UsedLocal), Streamed = FMath::Max<int64>(0, Textures.StreamingMemorySize);

	// The pool is a ceiling: the rest of the renderer (Nanite and shadow pools, meshes, screen-size buffers that grow
	// with the resolution) takes what it takes, and Windows gives the process well under the card's size (5.3 of
	// 7.9 GB at 2560x1440 in Sanctuary): a fixed pool of 40% of the card had ~900 MB paged out to system memory
	// ("video memory has been exhausted"). Here the pool is what's left of 90% of the budget once everything but
	// streamed textures is counted: cut at once when over, grown back 128 MB a second (D3D12's own adjustment
	// jumped straight back up, and the streamer dropped and re-loaded a gigabyte of mips every few seconds).
	if (CVarAdaptPool.GetValueOnGameThread() && PoolCeiling > 0)
	{
		constexpr int64 MB = 1ll << 20;
		const int64 Others = FMath::Max<int64>(0, Used - Streamed);
		const int64 Ideal = FMath::Clamp(int64(double(Budget) * 0.9) - Others, 256 * MB, PoolCeiling);
		const int64 Current = PoolSet > 0 ? PoolSet : PoolCeiling;
		int64 Next = Current;
		if (Ideal < Current - 64 * MB) Next = Ideal;
		else if (Ideal > Current + 128 * MB) Next = FMath::Min(Ideal, Current + 128 * MB);
		if (Next != Current)
		{
			SetPool(Next);
			UE_LOG(LogCEWorld, Verbose, TEXT("Texture streaming: pool %lld MB (budget %lld MB, %lld MB besides streamed textures)"), Next / MB, Budget / MB, Others / MB);
		}
	}
	else if (PoolCeiling > 0)
	{
		SetPool(PoolCeiling);
	}

	static int64 LastUsed = 0, LastDemoted = 0;
	constexpr int64 Step = 128ll << 20;
	const int64 Demoted = int64(Stats.DemotedLocal);
	if (FMath::Abs(Used - LastUsed) < Step && FMath::Abs(Demoted - LastDemoted) < Step / 4 && (Demoted > 0) == (LastDemoted > 0)) return;
	LastUsed = Used;
	LastDemoted = Demoted;
	UE_LOG(LogCEWorld, Log, TEXT("Video memory: %lld of %lld MB budget used, %lld MB demoted to system memory; texture pool %lld MB (%lld MB streamed in)"),
		Used >> 20, Budget >> 20, Demoted >> 20, Textures.TexturePoolSize >> 20, Streamed >> 20);
}
