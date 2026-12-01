// Copyright 2020-2026 Naotsun. All Rights Reserved.

#include "ViewportPrinter/WidgetPrinters/WidgetBlueprintDesignerPrinter.h"
#include "ViewportPrinter/WidgetPrinters/ViewportPrinter.h"
#include "WidgetPrinter/Utilities/WidgetPrinterUtils.h"
#include "WidgetPrinter/WidgetPrinters/InnerWidgetPrinter.h"
#include "Designer/SDesignSurface.h"
#include "Framework/Docking/TabManager.h"
#include "Misc/ScopeExit.h"
#include "Widgets/Docking/SDockTab.h"

#if UE_5_01_OR_LATER
#include UE_INLINE_GENERATED_CPP_BY_NAME(WidgetBlueprintDesignerPrinter)
#endif

namespace GraphPrinter
{
	static const TCHAR* DesignerTitle = TEXT("Widget Blueprint Designer");

	static bool IsDesignerView(const SWidget& Widget)
	{
		static const FName DesignerViewType(TEXT("SDesignerView"));
		static const FName ToolCompatibleDesignerViewType(TEXT("TToolCompatibleMixin<SDesignerView>"));
		const FName Type = Widget.GetType();
		return Type == DesignerViewType || Type == ToolCompatibleDesignerViewType;
	}

	static TSharedPtr<SWidget> FindZoomPan(const TSharedPtr<SWidget>& Designer)
	{
		static const FName ZoomPanType(TEXT("SZoomPan"));
		TSharedPtr<SWidget> ZoomPan;
		FWidgetPrinterUtils::EnumerateChildWidgets(Designer, [&ZoomPan](const TSharedPtr<SWidget>& ChildWidget)
		{
			if (!ZoomPan.IsValid() && ChildWidget->GetType() == ZoomPanType)
			{
				ZoomPan = ChildWidget;
			}
			return !ZoomPan.IsValid();
		});
		return ZoomPan;
	}

	// Access the protected view state on the existing Designer without downcasting to this helper.
	struct FDesignSurfaceAccess : SDesignSurface
	{
		static constexpr auto ZoomLevelsMember = &FDesignSurfaceAccess::ZoomLevels;
		static constexpr auto ZoomLevelMember = &FDesignSurfaceAccess::ZoomLevel;
		static constexpr auto PreviousZoomLevelMember = &FDesignSurfaceAccess::PreviousZoomLevel;
		static constexpr auto ViewOffsetMember = &FDesignSurfaceAccess::ViewOffset;
		static constexpr auto GridOriginMember = &FDesignSurfaceAccess::GridOrigin;
	};

	// A capture can require a scale between, or below, the interactive zoom steps.
	class FDesignerCaptureZoomLevels : public FZoomLevelsContainer
	{
	public:
		explicit FDesignerCaptureZoomLevels(const float InZoom) : Zoom(InZoom) {}

		virtual float GetZoomAmount(int32) const override { return Zoom; }
		virtual int32 GetNearestZoomLevel(float) const override { return 0; }
		virtual FText GetZoomText(int32) const override { return FText::AsPercent(Zoom); }
		virtual int32 GetNumZoomLevels() const override { return 1; }
		virtual int32 GetDefaultZoomLevel() const override { return 0; }
		virtual EGraphRenderingLOD::Type GetLOD(int32) const override { return EGraphRenderingLOD::DefaultDetail; }

	private:
		const float Zoom;
	};

	class FWidgetBlueprintDesignerPrinter : public FWidgetPrinter
	{
	public:
		using FWidgetPrinter::FWidgetPrinter;

	protected:
		virtual TSharedPtr<SWidget> FindTargetWidget(const TSharedPtr<SWidget>& SearchTarget) const override
		{
			TSharedPtr<SWidget> Candidate = SearchTarget;
			if (!Candidate.IsValid())
			{
				if (const TSharedPtr<SDockTab> ActiveTab = FGlobalTabmanager::Get()->GetActiveTab())
				{
					Candidate = ActiveTab->GetContent();
				}
			}

			for (; Candidate.IsValid(); Candidate = Candidate->GetParentWidget())
			{
				if (IsDesignerView(*Candidate))
				{
					return Candidate;
				}
			}
			return nullptr;
		}

		virtual bool CalculateDrawSize(FVector2D& DrawSize) override
		{
			const TSharedPtr<SWidget> ZoomPan = FindZoomPan(Widget);
			if (!ZoomPan.IsValid() || ZoomPan->GetChildren()->Num() != 1)
			{
				return false;
			}

			const FGeometry& PanelGeometry = Widget->GetTickSpaceGeometry();
			const FGeometry& CanvasGeometry = ZoomPan->GetTickSpaceGeometry();
			const FVector2D PanelSize = PanelGeometry.GetLocalSize();
			const FVector2D CanvasSize = CanvasGeometry.GetLocalSize();
			const FVector2D PreviewSize = ZoomPan->GetChildren()->GetChildAt(0)->GetDesiredSize();
			DrawSize = PanelGeometry.GetAbsoluteSize();
			if (PanelSize.X <= 0.f || PanelSize.Y <= 0.f || CanvasSize.X <= 0.f || CanvasSize.Y <= 0.f ||
				PreviewSize.X <= 0.f || PreviewSize.Y <= 0.f || DrawSize.X <= 0.f || DrawSize.Y <= 0.f)
			{
				return false;
			}

			// Fit within the canvas with a margin for Designer overlays, keeping the preview's aspect ratio.
			Zoom = static_cast<float>(0.9 * FMath::Min(CanvasSize.X / PreviewSize.X, CanvasSize.Y / PreviewSize.Y));
			const FVector2D PreviewTopLeft = (CanvasSize - PreviewSize * Zoom) * 0.5f;
			ViewOffset = -PreviewTopLeft / Zoom;
			GridOriginInPanel = PanelGeometry.AbsoluteToLocal(CanvasGeometry.LocalToAbsolute(PreviewTopLeft));
			PanelLayoutScale = static_cast<float>(DrawSize.X / PanelSize.X);
			return true;
		}

		virtual UTextureRenderTarget2D* DrawWidgetToRenderTarget() override
		{
			SDesignSurface& Designer = static_cast<SDesignSurface&>(*Widget);
			TUniquePtr<FZoomLevelsContainer>& ZoomLevels = Designer.*FDesignSurfaceAccess::ZoomLevelsMember;
			TUniquePtr<FZoomLevelsContainer> PreviousZoomLevels = MoveTemp(ZoomLevels);
			ZoomLevels = MakeUnique<FDesignerCaptureZoomLevels>(Zoom);
			ON_SCOPE_EXIT
			{
				ZoomLevels = MoveTemp(PreviousZoomLevels);
			};

			const float CaptureScale = PanelLayoutScale * PrintOptions->RenderingScale;
			const TGuardValue<int32> RestoreZoomLevel(Designer.*FDesignSurfaceAccess::ZoomLevelMember, 0);
			const TGuardValue<int32> RestorePreviousZoomLevel(Designer.*FDesignSurfaceAccess::PreviousZoomLevelMember, 0);
			const TGuardValue<FVector2D> RestoreViewOffset(Designer.*FDesignSurfaceAccess::ViewOffsetMember, ViewOffset);
			const TGuardValue<FVector2D> RestoreGridOrigin(Designer.*FDesignSurfaceAccess::GridOriginMember, GridOriginInPanel * CaptureScale);

			return DrawWidgetToRenderTargetInternal(
				Widget.ToSharedRef(),
				WidgetPrinterParams.DrawSize,
				PrintOptions->FilteringMode,
				PrintOptions->bUseGamma,
				CaptureScale
			);
		}

		virtual FString GetWidgetTitle() override
		{
			return DesignerTitle;
		}

	private:
		float Zoom = 1.f;
		float PanelLayoutScale = 1.f;
		FVector2D ViewOffset = FVector2D::ZeroVector;
		FVector2D GridOriginInPanel = FVector2D::ZeroVector;
	};
}

int32 UWidgetBlueprintDesignerPrinter::GetPriority() const
{
	return UViewportPrinter::ViewportPrinterPriority + 1;
}

TOptional<GraphPrinter::FSupportedWidget> UWidgetBlueprintDesignerPrinter::CheckIfSupported(const TSharedRef<SWidget>& TestWidget) const
{
	if (!GraphPrinter::IsDesignerView(*TestWidget))
	{
		return {};
	}
	return GraphPrinter::FSupportedWidget(TestWidget, GraphPrinter::DesignerTitle, GetPriority());
}

TSharedRef<GraphPrinter::IInnerWidgetPrinter> UWidgetBlueprintDesignerPrinter::CreatePrintModeInnerPrinter(const FSimpleDelegate& OnPrinterProcessingFinished) const
{
	return MakeShared<GraphPrinter::FWidgetBlueprintDesignerPrinter>(GetPrintOptions(), OnPrinterProcessingFinished);
}
