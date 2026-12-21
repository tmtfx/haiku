/*
 * Copyright 2026, Haiku.
 * Distributed under the terms of the MIT License.
 */


#include "WorkspaceGridView.h"

#include <algorithm>

#include <ControlLook.h>
#include <Font.h>
#include <String.h>
#include <Window.h>


const float WorkspaceGridView::kCellWidth = 32.0f;
const float WorkspaceGridView::kCellHeight = 24.0f;
const float WorkspaceGridView::kCellGap = 4.0f;
const float WorkspaceGridView::kSectionGap = 12.0f;


WorkspaceGridView::WorkspaceGridView(const char* name)
	:
	BView(name, B_WILL_DRAW),
	fColumns(1),
	fRows(1)
{
}


WorkspaceGridView::~WorkspaceGridView()
{
}


void
WorkspaceGridView::SetGridLayout(int32 columns, int32 rows,
	const BStringList& gpuNames)
{
	fColumns = columns > 0 ? columns : 1;
	fRows = rows > 0 ? rows : 1;
	fGpuNames = gpuNames;

	// InvalidateLayout(), not just Invalidate(): GetPreferredSize() just
	// changed, and BView's default MinSize()/MaxSize()/PreferredSize()
	// bridge straight to it uncached -- but every ancestor layout in the
	// chain (the wrapping BScrollView, the BTabView's BCardLayout, this
	// window's own top-level BGroupLayout) caches *its* computed
	// Min/Max/PreferredSize and only recomputes once told one of its
	// descendants changed. Without this, the BScrollView's scrollbar
	// range/thumb would keep reflecting the old row/column count instead
	// of the new one.
	InvalidateLayout();
	Invalidate();
	if (Window() != NULL)
		Window()->PostMessage(B_LAYOUT_WINDOW);
}


int32
WorkspaceGridView::_RowsForGpu(int32 gpu) const
{
	int32 gpuCount = fGpuNames.CountStrings();
	if (gpuCount <= 1)
		return fRows;

	int32 count = 0;
	for (int32 row = 0; row < fRows; row++) {
		if (row % gpuCount == gpu)
			count++;
	}
	return count;
}


float
WorkspaceGridView::_LabelColumnWidth() const
{
	int32 gpuCount = fGpuNames.CountStrings();
	if (gpuCount == 0)
		return 0.0f;

	float maxWidth = 0.0f;
	for (int32 i = 0; i < gpuCount; i++) {
		float width = StringWidth(fGpuNames.StringAt(i));
		if (width > maxWidth)
			maxWidth = width;
	}
	return maxWidth + be_control_look->DefaultLabelSpacing() * 2;
}


void
WorkspaceGridView::GetPreferredSize(float* _width, float* _height)
{
	int32 gpuCount = std::max((int32)1, fGpuNames.CountStrings());

	float width = _LabelColumnWidth()
		+ fColumns * kCellWidth + (fColumns - 1) * kCellGap;
	float height = fRows * kCellHeight + (fRows - 1) * kCellGap
		+ (gpuCount - 1) * kSectionGap;

	if (_width != NULL)
		*_width = width;
	if (_height != NULL)
		*_height = height;
}


void
WorkspaceGridView::AttachedToWindow()
{
	SetViewColor(ui_color(B_PANEL_BACKGROUND_COLOR));
	SetLowColor(ViewColor());
	SetHighColor(ui_color(B_PANEL_TEXT_COLOR));
}


void
WorkspaceGridView::Draw(BRect updateRect)
{
	int32 gpuCount = std::max((int32)1, fGpuNames.CountStrings());
	float labelWidth = _LabelColumnWidth();

	font_height fontHeight;
	GetFontHeight(&fontHeight);

	float y = 0.0f;
	int32 row = 0;

	for (int32 gpu = 0; gpu < gpuCount; gpu++) {
		int32 rowsHere = _RowsForGpu(gpu);
		if (rowsHere == 0)
			continue;

		float blockHeight = rowsHere * kCellHeight + (rowsHere - 1) * kCellGap;

		if (labelWidth > 0.0f) {
			BString label = fGpuNames.StringAt(gpu);
			SetHighColor(ui_color(B_PANEL_TEXT_COLOR));
			DrawString(label.String(),
				BPoint(0.0f, y + (blockHeight + fontHeight.ascent) / 2.0f));
		}

		for (int32 r = 0; r < rowsHere; r++) {
			float rowY = y + r * (kCellHeight + kCellGap);

			for (int32 c = 0; c < fColumns; c++) {
				BRect cell(labelWidth + c * (kCellWidth + kCellGap), rowY,
					labelWidth + c * (kCellWidth + kCellGap) + kCellWidth,
					rowY + kCellHeight);

				rgb_color fill = ui_color(B_PANEL_BACKGROUND_COLOR);
				fill.red = (uint8)(fill.red * (0.85f - 0.1f * (gpu % 3)));
				fill.green = (uint8)(fill.green * (0.85f - 0.1f * (gpu % 3)));
				fill.blue = (uint8)(fill.blue * (0.85f - 0.1f * (gpu % 3)));

				SetHighColor(fill);
				FillRect(cell);
				SetHighColor(ui_color(B_PANEL_TEXT_COLOR));
				StrokeRect(cell);
			}

			row++;
		}

		y += blockHeight + kSectionGap;
	}
}
