// This file is part of Notepad++ project
// Copyright (c) 2026 Notepad++ team

// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// at your option any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <https://www.gnu.org/licenses/>.


#pragma once

#include <windows.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

class ScintillaEditView;

// Inline images
//
// An image pasted into a document is saved as an image file and referenced from the text by a marker:
//
//     <<npp-image:notes_images/image_20261201_153000.png>>
//
// The path is relative to the folder of the document (or absolute). The marker is plain text, so it survives
// in any file type. Notepad++ draws the image below the line holding the marker, in the room reserved by an
// annotation made of blank lines. The images are shown by child windows of Scintilla (overlays), so that
// Scintilla's repaints don't touch them.
//
// - Paste: if the clipboard holds an image (and no text), the image is saved and its marker is inserted.
// - Copy/Cut: if the selection is exactly one marker (clicking an image selects its marker), the image is
//   put on the clipboard in full size.
// - The displayed size is limited to a percentage of the Notepad++ window (Preferences > Editing 2).
// - Hidden marker (option, on by default): a line holding nothing but markers is covered by its images, which
//   start on that line. Double-clicking an image shows the marker text again, until the caret leaves the line.
class InlineImages final
{
public:
	InlineImages();
	~InlineImages();
	InlineImages(const InlineImages&) = delete;
	InlineImages& operator=(const InlineImages&) = delete;

	void attach(ScintillaEditView* pView);
	bool isAttached() const { return _pView != nullptr; }

	static bool isFeatureEnabled();
	static UINT updateMessage(); // message posted to the Scintilla window for deferred updates
	static bool clipboardHasImage();

	void onBufferActivated();
	void onTextModified(intptr_t position, intptr_t length, intptr_t linesAdded, bool isInsertion);
	void onSelectionChanged();
	void onDeferredUpdate();
	void refreshAll(); // after the settings changed

	void updateOverlays(); // places the windows showing the images: to be called when Scintilla gets WM_PAINT
	bool onMouseButtonDown(LPARAM lParam, bool isLeftButton); // true if an image was hit (its marker gets selected)
	bool isCursorOnImage() const;

	bool canPaste() const;
	bool pasteFromClipboard(); // true if image marker(s) were inserted
	bool copySelectedImage(bool isCut); // true if the selected image (or the one of the caret line, marker hidden) was put on the clipboard

private:
	struct Marker
	{
		intptr_t _start = 0; // position of "<<"
		intptr_t _end = 0;   // position after ">>"
		std::wstring _path;  // resolved absolute path
	};

	struct DrawnImage
	{
		RECT _rect{};
		intptr_t _markerStart = 0;
		intptr_t _markerEnd = 0;
	};

	struct LayoutKey
	{
		const void* _buffer = nullptr;
		std::wstring _documentDirectory; // relative paths are resolved from it
		int _lineHeight = 0;
		int _maxWidth = 0;
		int _maxHeight = 0;

		bool operator==(const LayoutKey&) const = default;
	};

	struct Overlay; // child window showing the images of a line

	ScintillaEditView* _pView = nullptr;
	std::vector<std::unique_ptr<Overlay>> _overlays;
	std::vector<DrawnImage> _drawnImages;
	LayoutKey _layoutKey;
	intptr_t _dirtyFirstLine = -1;
	intptr_t _dirtyLastLine = -1;
	bool _fullRescanPending = false;
	bool _updatePosted = false;
	intptr_t _selectedMarkerStart = -1;
	intptr_t _caretImageLine = -1; // line of the caret, if its marker text is hidden (its images get a frame)
	intptr_t _revealedLine = -1;   // line whose hidden marker text is shown (double-click), until the caret leaves it

	// double-click detection: Scintilla doesn't get the clicks on the images
	intptr_t _lastClickMarker = -1;
	LONG _lastClickTime = 0;
	POINT _lastClickPoint{};

	bool isActive() const;
	HWND hwnd() const;
	void hideOverlays();
	LayoutKey computeLayoutKey() const;
	SIZE maxDisplaySize() const;
	std::wstring documentDirectory() const;
	std::wstring resolvePath(const std::wstring& rawPath) const;
	std::vector<Marker> findMarkersInLine(intptr_t line, bool* pIsMarkerOnlyLine = nullptr) const;
	bool isMarkerTextHidden(intptr_t line, bool isMarkerOnlyLine) const;
	intptr_t caretLineMarker(std::wstring* pPath = nullptr, intptr_t* pLine = nullptr) const;
	void hideRevealedLine();
	std::vector<intptr_t> findMarkerLines(intptr_t fromPos, intptr_t toPos) const;
	std::string annotationText(intptr_t line, const std::vector<Marker>& markers, bool isMarkerTextHidden) const;
	std::string currentAnnotation(intptr_t line) const;
	void updateLine(intptr_t line);
	void rescan(intptr_t firstLine, intptr_t lastLine, bool clearStaleAnnotations);
	void clearOwnAnnotations();
	void markLineDirty(intptr_t firstLine, intptr_t lastLine);
	void postUpdate();
	intptr_t selectedMarker(std::wstring* pPath = nullptr) const;
	std::wstring imageStoreDirectory() const;
	std::wstring markerPathFor(const std::wstring& imagePath) const;
	void insertMarkers(const std::vector<std::wstring>& imagePaths);
};
