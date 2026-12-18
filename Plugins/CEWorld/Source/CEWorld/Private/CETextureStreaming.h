#pragma once

#include "CoreMinimal.h"
#include "Engine/TextureMipDataProviderFactory.h"
#include "CETextureStreaming.generated.h"

class UTexture2D;

/**
 * Lets Unreal's texture streamer drive the game's textures: the mips a texture is drawn at on screen are kept in video
 * memory, the rest only in the cache's copy of the DDS mips (system memory), and streamed in when the texture gets
 * nearer. Attached to each streamed texture as asset user data; the mip data comes from the texture's own platform
 * data, which keeps every mip the DDS had.
 */
UCLASS()
class UCETextureMipProviderFactory : public UTextureMipDataProviderFactory
{
	GENERATED_BODY()

public:
	virtual FTextureMipDataProvider* AllocateMipDataProvider(UTexture* Asset) override;
	virtual bool WillProvideMipDataWithoutDisk() const override { return true; }
};

namespace CETextureStreaming
{
	/** ce.Texture.Stream: textures loaded from then on stream their mips (needs a mip chain). */
	bool IsEnabled();
	/** Makes a texture about to get its resource streamable (before UpdateResource). */
	void MakeStreamable(UTexture2D& Texture, UCETextureMipProviderFactory& Factory);
	/** Sets Unreal's streaming pool to the cache's texture budget (MB; 0 leaves it). */
	void ApplyPoolSize(int64 BudgetBytes);
	/** Keeps the streaming pool within what Windows gives the process, and logs video memory when it changes noticeably (game thread, each frame: works once a second). */
	void UpdateVideoMemory();
}
