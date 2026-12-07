// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"
#include "UObject/GCObject.h"
#include "Widgets/SLeafWidget.h"

class FPreviewScene;
class FCEGameData;
class UCEAssetCache;
class UGameInstance;
class UMaterialInstanceDynamic;
class USceneCaptureComponent2D;
class UStaticMeshComponent;
class UTextureRenderTarget2D;
struct FSlateBrush;

/**
 * The Pip-Boy INV page's item in 3D (the game shows the chosen item turning beside the list, in the Pip-Boy's colour):
 * rendered in a scene of its own (studio light, nothing of the world), captured each frame while shown, drawn over the
 * menu as a picture (so the blur and black behind the menu don't cover it).
 */
class FCEPipItem3D : public FGCObject
{
public:
	explicit FCEPipItem3D(UGameInstance* GameInstance);
	virtual ~FCEPipItem3D() override;

	/** Shows Item (as Mods make it; null: nothing) and renders it turned on by DeltaSeconds. */
	void Tick(const FCEGameData& Data, UCEAssetCache& Cache, const FFormKey& Item, const TArray<FFormKey>& Mods, float DeltaSeconds);
	/** Its picture, null while there's nothing to show. */
	const FSlateBrush* GetBrush() const;
	void SetMono(bool bMono);

	virtual void AddReferencedObjects(FReferenceCollector& Collector) override;
	virtual FString GetReferencerName() const override { return TEXT("FCEPipItem3D"); }

	static constexpr int32 Size = 512;

private:
	TUniquePtr<FPreviewScene> Scene;
	TObjectPtr<USceneCaptureComponent2D> Capture = nullptr;
	TObjectPtr<UTextureRenderTarget2D> Target = nullptr;
	TObjectPtr<UMaterialInstanceDynamic> Material = nullptr;
	TArray<TObjectPtr<UStaticMeshComponent>> Shown;
	TSharedPtr<FSlateBrush> Brush;
	FFormKey Item;
	TArray<FFormKey> Mods;
	FBox Bounds = FBox(ForceInit);
	float Time = 0.f;
	bool bHasItem = false;
	void Clear();
};

/**
 * The INV item's picture laid over the Pip-Boy: its middle at At, Height tall, both as fractions of this widget's
 * size (the screen, Baka's way), or of the menu's stage fit to the height and centred (StageSize set; as SSwfView).
 */
class SCEPipItem3D : public SLeafWidget
{
public:
	SLATE_BEGIN_ARGS(SCEPipItem3D) {}
	SLATE_END_ARGS()
	void Construct(const FArguments&) {}

	TFunction<const FSlateBrush*()> Brush;
	FVector2D At = FVector2D(0.74, 0.36);
	float Height = 0.32f;
	FVector2f StageSize = FVector2f::ZeroVector;
	FLinearColor Tint = FLinearColor::White;
	/** In the Pip-Boy's colour (its brightness alone, tinted), as the game draws it; else as it is. */
	bool bMono = true;

	virtual FVector2D ComputeDesiredSize(float) const override { return FVector2D::ZeroVector; }
	virtual int32 OnPaint(const FPaintArgs& Args, const FGeometry& Geometry, const FSlateRect& Culling, FSlateWindowElementList& Out,
		int32 LayerId, const FWidgetStyle& Style, bool bParentEnabled) const override;
};
