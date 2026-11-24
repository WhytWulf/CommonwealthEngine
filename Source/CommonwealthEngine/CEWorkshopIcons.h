// SPDX-License-Identifier: MIT
#pragma once

#include "CoreMinimal.h"
#include "CEData/FormKey.h"
#include "UObject/GCObject.h"
#include "Widgets/SLeafWidget.h"

class FPreviewScene;
class UCEWorkshopSubsystem;
class UGameInstance;
class UMaterialInstanceDynamic;
class USceneCaptureComponent2D;
class UTextureRenderTarget2D;
struct FSlateBrush;

/**
 * The workshop menu's pictures: each thing that can be built, rendered once from its own model (as the game draws its
 * menu row: the object itself, lit, three-quarter on, on nothing), kept for as long as workshop mode lives. Rendered in
 * a scene of its own (no sky, fog or weather of the world), a few a frame, the ones asked for first.
 */
class FCEWorkshopIcons : public FGCObject
{
public:
	explicit FCEWorkshopIcons(UGameInstance* GameInstance);
	virtual ~FCEWorkshopIcons() override;

	/** A base's picture; null while it waits its turn, or if it has nothing to draw (an actor, a list of nothing). */
	const FSlateBrush* Get(const FFormKey& Base);
	/** Whether Get will never give a picture for it. */
	bool IsEmpty(const FFormKey& Base) const;
	/** Renders up to Budget of those asked for since. */
	void Tick(UCEWorkshopSubsystem& Workshops, int32 Budget = 3);
	int32 NumRendered() const { return Rendered; }

	virtual void AddReferencedObjects(FReferenceCollector& Collector) override;
	virtual FString GetReferencerName() const override { return TEXT("FCEWorkshopIcons"); }

	static constexpr int32 Width = 256, Height = 192;

private:
	struct FIcon
	{
		TObjectPtr<UTextureRenderTarget2D> Target = nullptr;
		TObjectPtr<UMaterialInstanceDynamic> Material = nullptr;
		TSharedPtr<FSlateBrush> Brush;
		bool bEmpty = false;
		bool bDone = false;
	};
	TMap<FFormKey, FIcon> Icons;
	TArray<FFormKey> Wanted;
	TUniquePtr<FPreviewScene> Scene;
	TObjectPtr<USceneCaptureComponent2D> Capture = nullptr;
	TObjectPtr<UMaterialInterface> IconMaterial = nullptr;
	int32 Rendered = 0;
	bool Render(UCEWorkshopSubsystem& Workshops, const FFormKey& Base, FIcon& Icon);
};

/** Pictures laid over the menu movie, in its stage space (the stage fit to the height and centred, as SSwfView draws). */
class SCEWorkshopRow : public SLeafWidget
{
public:
	SLATE_BEGIN_ARGS(SCEWorkshopRow) {}
	SLATE_END_ARGS()
	void Construct(const FArguments&) {}

	struct FPicture
	{
		FBox2f Stage;
		const FSlateBrush* Brush = nullptr;
		float Alpha = 1.f;
	};
	TArray<FPicture> Pictures;
	FVector2f StageSize = FVector2f(1280.f, 720.f);

	virtual FVector2D ComputeDesiredSize(float) const override { return FVector2D::ZeroVector; }
	virtual int32 OnPaint(const FPaintArgs& Args, const FGeometry& Geometry, const FSlateRect& Culling, FSlateWindowElementList& Out,
		int32 LayerId, const FWidgetStyle& Style, bool bParentEnabled) const override;
};
