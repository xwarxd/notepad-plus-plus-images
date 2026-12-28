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


#include "InlineImages.h"

#include <windowsx.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <string_view>

#include "Common.h"
#include "Parameters.h"
#include "ScintillaEditView.h"

#ifdef _MSC_VER
#pragma comment(lib, "windowscodecs.lib")
#endif

using Microsoft::WRL::ComPtr;

namespace
{
	constexpr std::string_view markerPrefix = "<<npp-image:";
	constexpr std::string_view markerSuffix = ">>";
	constexpr std::string_view notFoundNotePrefix = "  [npp-image] cannot display: ";
	constexpr size_t maxMarkerPathLen = 1024;
	constexpr intptr_t maxScannedLineLen = 1024 * 1024; // longer lines are ignored
	constexpr intptr_t maxBlankCheckLen = 4096;
	constexpr int imagePadding = 4; // pixels above and below an image
	constexpr int imageGap = 8;     // pixels between images of the same line
	constexpr int selectionFrameWidth = 2;
	constexpr int minMaxSizePercent = 10;
	constexpr int maxMaxSizePercent = 100;
	constexpr LONG minDisplaySize = 16;
	constexpr size_t maxCachedImages = 64;
	constexpr size_t maxBitmapsPerImage = 3;
	constexpr UINT64 maxPixelCount = 100'000'000;
	constexpr LONGLONG maxImageFileSize = 512LL * 1024 * 1024;
	constexpr wchar_t pastedImagesFolder[] = L"pastedImages"; // in the settings folder, for untitled documents
	constexpr wchar_t imagesFolderSuffix[] = L"_images";      // next to the document: "<document name>_images"

	UINT privateClipboardFormat()
	{
		static const UINT format = ::RegisterClipboardFormatW(L"Notepad++ Inline Image");
		return format;
	}

	UINT pngClipboardFormat()
	{
		static const UINT format = ::RegisterClipboardFormatW(L"PNG");
		return format;
	}

	bool isImageFormatAvailable()
	{
		return ::IsClipboardFormatAvailable(pngClipboardFormat()) || ::IsClipboardFormatAvailable(CF_DIB) || ::IsClipboardFormatAvailable(CF_HDROP);
	}

	// Documents (Scintilla document pointers) in which annotations were set, to clean them up when the feature is turned off
	std::set<LRESULT>& documentsWithAnnotations()
	{
		static std::set<LRESULT> documents;
		return documents;
	}

	std::wstring toWide(const std::string& text, UINT codepage)
	{
		return WcharMbcsConvertor::getInstance().char2wchar(text.c_str(), codepage);
	}

	std::string fromWide(const std::wstring& text, UINT codepage)
	{
		return WcharMbcsConvertor::getInstance().wchar2char(text.c_str(), codepage);
	}

	bool isOwnAnnotation(const std::string& text)
	{
		if (text.empty())
			return false;
		if (text.starts_with(notFoundNotePrefix))
			return true;
		return text.find_first_not_of(" \n") == std::string::npos;
	}

	bool isValidMarkerPath(const std::wstring& path)
	{
		if (path.empty() || path.size() > maxMarkerPathLen)
			return false;

		for (const wchar_t c : path)
		{
			if (c < 0x20 || c == L'<' || c == L'>' || c == L'|' || c == L'"' || c == L'*' || c == L'?')
				return false;
		}
		return true;
	}

	bool isUsableImageSize(UINT width, UINT height)
	{
		return width > 0 && height > 0 && static_cast<UINT64>(width) * height <= maxPixelCount;
	}

	SIZE fitSize(UINT width, UINT height, LONG maxWidth, LONG maxHeight)
	{
		maxWidth = std::max(maxWidth, 1L);
		maxHeight = std::max(maxHeight, 1L);
		const double scale = std::min({ 1.0, static_cast<double>(maxWidth) / width, static_cast<double>(maxHeight) / height });
		return SIZE{ std::max(1L, std::lround(width * scale)), std::max(1L, std::lround(height * scale)) };
	}

	bool ensureDirectory(const std::wstring& dir)
	{
		const DWORD attributes = ::GetFileAttributesW(dir.c_str());
		if (attributes != INVALID_FILE_ATTRIBUTES)
			return (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
		return ::CreateDirectoryW(dir.c_str(), nullptr) != FALSE;
	}

	std::wstring uniqueFilePath(const std::wstring& dir, const std::wstring& stem, const std::wstring& extension)
	{
		std::wstring path = dir + L"\\" + stem + extension;
		for (int i = 2; ::GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES; ++i)
			path = dir + L"\\" + stem + L"_" + std::to_wstring(i) + extension;
		return path;
	}

	std::wstring timestampedImageName()
	{
		SYSTEMTIME st{};
		::GetLocalTime(&st);
		wchar_t name[40]{};
		swprintf(name, std::size(name), L"image_%04u%02u%02u_%02u%02u%02u",
			static_cast<unsigned>(st.wYear), static_cast<unsigned>(st.wMonth), static_cast<unsigned>(st.wDay),
			static_cast<unsigned>(st.wHour), static_cast<unsigned>(st.wMinute), static_cast<unsigned>(st.wSecond));
		return name;
	}

	bool readFileBytes(const std::wstring& path, std::vector<BYTE>& data, DWORD maxBytes = 0)
	{
		HANDLE hFile = ::CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (hFile == INVALID_HANDLE_VALUE)
			return false;

		LARGE_INTEGER size{};
		bool isOK = ::GetFileSizeEx(hFile, &size) && size.QuadPart > 0 && size.QuadPart < maxImageFileSize;
		if (isOK)
		{
			DWORD toRead = static_cast<DWORD>(size.QuadPart);
			if (maxBytes > 0 && toRead > maxBytes)
				toRead = maxBytes;
			data.resize(toRead);
			DWORD nbRead = 0;
			isOK = ::ReadFile(hFile, data.data(), toRead, &nbRead, nullptr) && nbRead == toRead;
		}
		::CloseHandle(hFile);
		return isOK;
	}

	bool writeNewFile(const std::wstring& path, const std::vector<BYTE>& data)
	{
		HANDLE hFile = ::CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (hFile == INVALID_HANDLE_VALUE)
			return false;

		DWORD nbWritten = 0;
		const bool isOK = ::WriteFile(hFile, data.data(), static_cast<DWORD>(data.size()), &nbWritten, nullptr) && nbWritten == data.size();
		::CloseHandle(hFile);
		if (!isOK)
			::DeleteFileW(path.c_str());
		return isOK;
	}

	bool isPngData(const std::vector<BYTE>& data)
	{
		static constexpr BYTE signature[] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
		return data.size() >= sizeof(signature) && memcmp(data.data(), signature, sizeof(signature)) == 0;
	}

	// Clipboard must be open
	std::vector<BYTE> readClipboardBytes(UINT format)
	{
		std::vector<BYTE> data;
		HANDLE hData = ::GetClipboardData(format);
		if (!hData)
			return data;

		const SIZE_T size = ::GlobalSize(hData);
		const auto* p = static_cast<const BYTE*>(::GlobalLock(hData));
		if (p)
		{
			data.assign(p, p + size);
			::GlobalUnlock(hData);
		}
		return data;
	}

	// Clipboard must be open. Office programs put a blank text (or an object placeholder) along with a copied picture.
	bool isClipboardTextBlank()
	{
		HANDLE hData = ::GetClipboardData(CF_UNICODETEXT);
		if (!hData)
			return true;

		const auto* text = static_cast<const wchar_t*>(::GlobalLock(hData));
		if (!text)
			return true;

		bool isBlank = true;
		const size_t maxLen = ::GlobalSize(hData) / sizeof(wchar_t);
		for (size_t i = 0; i < maxLen && text[i] != L'\0'; ++i)
		{
			if (!wcschr(L" \t\r\n\u00A0\uFFFC", text[i]))
			{
				isBlank = false;
				break;
			}
		}
		::GlobalUnlock(hData);
		return isBlank;
	}

	// Clipboard must be open
	bool setClipboardBytes(UINT format, const void* data, size_t size)
	{
		HGLOBAL hData = ::GlobalAlloc(GMEM_MOVEABLE, size);
		if (!hData)
			return false;

		void* p = ::GlobalLock(hData);
		if (!p)
		{
			::GlobalFree(hData);
			return false;
		}
		memcpy(p, data, size);
		::GlobalUnlock(hData);

		if (!::SetClipboardData(format, hData))
		{
			::GlobalFree(hData);
			return false;
		}
		return true;
	}

	//
	// Windows Imaging Component helpers
	//

	ComPtr<IWICImagingFactory> createWicFactory()
	{
		ComPtr<IWICImagingFactory> factory;
		if (FAILED(::CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(factory.GetAddressOf()))))
			return nullptr;
		return factory;
	}

	ComPtr<IWICBitmapFrameDecode> firstFrame(IWICBitmapDecoder* decoder)
	{
		ComPtr<IWICBitmapFrameDecode> frame;
		if (!decoder || FAILED(decoder->GetFrame(0, frame.GetAddressOf())))
			return nullptr;
		return frame;
	}

	ComPtr<IWICBitmapFrameDecode> openImageFile(IWICImagingFactory* factory, const std::wstring& path)
	{
		ComPtr<IWICBitmapDecoder> decoder;
		if (FAILED(factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, decoder.GetAddressOf())))
			return nullptr;
		return firstFrame(decoder.Get());
	}

	bool isDecodableImage(IWICImagingFactory* factory, const std::vector<BYTE>& data)
	{
		ComPtr<IStream> stream;
		stream.Attach(::SHCreateMemStream(data.data(), static_cast<UINT>(data.size())));
		if (!stream)
			return false;

		ComPtr<IWICBitmapDecoder> decoder;
		if (FAILED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, decoder.GetAddressOf())))
			return false;

		ComPtr<IWICBitmapFrameDecode> frame = firstFrame(decoder.Get());
		UINT width = 0;
		UINT height = 0;
		return frame && SUCCEEDED(frame->GetSize(&width, &height)) && isUsableImageSize(width, height);
	}

	bool readImageSize(const std::wstring& path, UINT& width, UINT& height)
	{
		ComPtr<IWICImagingFactory> factory = createWicFactory();
		if (!factory)
			return false;

		ComPtr<IWICBitmapFrameDecode> frame = openImageFile(factory.Get(), path);
		return frame && SUCCEEDED(frame->GetSize(&width, &height)) && isUsableImageSize(width, height);
	}

	// Writes the pixels of source, converted to the given 32-bit format and scaled to width x height, to dest (rows top-down)
	bool copyPixels(IWICImagingFactory* factory, IWICBitmapSource* source, REFWICPixelFormatGUID format, UINT width, UINT height, BYTE* dest)
	{
		ComPtr<IWICFormatConverter> converter;
		if (FAILED(factory->CreateFormatConverter(converter.GetAddressOf())) ||
			FAILED(converter->Initialize(source, format, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom)))
			return false;

		UINT sourceWidth = 0;
		UINT sourceHeight = 0;
		if (FAILED(converter->GetSize(&sourceWidth, &sourceHeight)))
			return false;

		IWICBitmapSource* result = converter.Get();
		ComPtr<IWICBitmapScaler> scaler;
		if (sourceWidth != width || sourceHeight != height)
		{
			if (FAILED(factory->CreateBitmapScaler(scaler.GetAddressOf())) ||
				FAILED(scaler->Initialize(converter.Get(), width, height, WICBitmapInterpolationModeFant)))
				return false;
			result = scaler.Get();
		}

		const UINT stride = width * 4;
		return SUCCEEDED(result->CopyPixels(nullptr, stride, stride * height, dest));
	}

	// 32-bit premultiplied BGRA bitmap of the given size, ready for AlphaBlend
	HBITMAP createDisplayBitmap(const std::wstring& path, LONG width, LONG height)
	{
		ComPtr<IWICImagingFactory> factory = createWicFactory();
		if (!factory)
			return nullptr;

		ComPtr<IWICBitmapFrameDecode> frame = openImageFile(factory.Get(), path);
		if (!frame)
			return nullptr;

		BITMAPINFO bmi{};
		bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
		bmi.bmiHeader.biWidth = width;
		bmi.bmiHeader.biHeight = -height; // top-down
		bmi.bmiHeader.biPlanes = 1;
		bmi.bmiHeader.biBitCount = 32;
		bmi.bmiHeader.biCompression = BI_RGB;

		void* pBits = nullptr;
		HBITMAP hBitmap = ::CreateDIBSection(nullptr, &bmi, DIB_RGB_COLORS, &pBits, nullptr, 0);
		if (!hBitmap)
			return nullptr;

		if (!pBits || !copyPixels(factory.Get(), frame.Get(), GUID_WICPixelFormat32bppPBGRA, static_cast<UINT>(width), static_cast<UINT>(height), static_cast<BYTE*>(pBits)))
		{
			::DeleteObject(hBitmap);
			return nullptr;
		}
		return hBitmap;
	}

	// Full size, 32-bit BGRA with straight alpha, rows top-down
	bool decodeFullSize(IWICImagingFactory* factory, const std::wstring& path, std::vector<BYTE>& pixels, UINT& width, UINT& height)
	{
		ComPtr<IWICBitmapFrameDecode> frame = openImageFile(factory, path);
		if (!frame || FAILED(frame->GetSize(&width, &height)) || !isUsableImageSize(width, height))
			return false;

		pixels.resize(static_cast<size_t>(width) * height * 4);
		return copyPixels(factory, frame.Get(), GUID_WICPixelFormat32bppBGRA, width, height, pixels.data());
	}

	// pixels: 32-bit BGRA with straight alpha, rows top-down
	bool encodePng(IWICImagingFactory* factory, const std::vector<BYTE>& pixels, UINT width, UINT height, std::vector<BYTE>& png)
	{
		ComPtr<IStream> stream;
		if (FAILED(::CreateStreamOnHGlobal(nullptr, TRUE, stream.GetAddressOf())))
			return false;

		ComPtr<IWICBitmapEncoder> encoder;
		if (FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.GetAddressOf())) ||
			FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)))
			return false;

		ComPtr<IWICBitmapFrameEncode> frame;
		ComPtr<IPropertyBag2> properties;
		if (FAILED(encoder->CreateNewFrame(frame.GetAddressOf(), properties.GetAddressOf())) ||
			FAILED(frame->Initialize(properties.Get())) ||
			FAILED(frame->SetSize(width, height)))
			return false;

		WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
		if (FAILED(frame->SetPixelFormat(&format)) || !IsEqualGUID(format, GUID_WICPixelFormat32bppBGRA))
			return false;

		const UINT stride = width * 4;
		if (FAILED(frame->WritePixels(height, stride, stride * height, const_cast<BYTE*>(pixels.data()))) ||
			FAILED(frame->Commit()) ||
			FAILED(encoder->Commit()))
			return false;

		STATSTG stat{};
		HGLOBAL hGlobal = nullptr;
		if (FAILED(stream->Stat(&stat, STATFLAG_NONAME)) || FAILED(::GetHGlobalFromStream(stream.Get(), &hGlobal)))
			return false;

		const auto* p = static_cast<const BYTE*>(::GlobalLock(hGlobal));
		if (!p)
			return false;
		png.assign(p, p + static_cast<size_t>(stat.cbSize.QuadPart));
		::GlobalUnlock(hGlobal);
		return true;
	}

	// Packed DIB (CF_DIB) blended over white: many programs ignore the alpha channel of CF_DIB
	std::vector<BYTE> makeOpaqueDib(const std::vector<BYTE>& pixels, UINT width, UINT height)
	{
		const size_t stride = static_cast<size_t>(width) * 4;

		BITMAPINFOHEADER header{};
		header.biSize = sizeof(BITMAPINFOHEADER);
		header.biWidth = static_cast<LONG>(width);
		header.biHeight = static_cast<LONG>(height); // bottom-up, the most widely supported layout
		header.biPlanes = 1;
		header.biBitCount = 32;
		header.biCompression = BI_RGB;
		header.biSizeImage = static_cast<DWORD>(stride * height);

		std::vector<BYTE> dib(sizeof(header) + stride * height);
		memcpy(dib.data(), &header, sizeof(header));
		BYTE* rows = dib.data() + sizeof(header);
		for (UINT y = 0; y < height; ++y)
		{
			const BYTE* src = pixels.data() + (height - 1 - y) * stride;
			BYTE* dst = rows + y * stride;
			for (UINT x = 0; x < width; ++x, src += 4, dst += 4)
			{
				const unsigned alpha = src[3];
				for (int c = 0; c < 3; ++c)
					dst[c] = static_cast<BYTE>((src[c] * alpha + 255 * (255 - alpha) + 127) / 255);
				dst[3] = 255;
			}
		}
		return dib;
	}

	// Converts a packed DIB (CF_DIB) to opaque 32-bit BGRA pixels, rows top-down. GDI does the format conversion.
	bool dibToPixels(const std::vector<BYTE>& dib, std::vector<BYTE>& pixels, UINT& width, UINT& height)
	{
		if (dib.size() < sizeof(BITMAPINFOHEADER))
			return false;

		BITMAPINFOHEADER header{};
		memcpy(&header, dib.data(), sizeof(header));
		if (header.biSize < sizeof(BITMAPINFOHEADER) || header.biSize >= dib.size() || header.biPlanes != 1 ||
			header.biWidth <= 0 || header.biHeight == 0 || header.biHeight == LONG_MIN)
			return false;

		width = static_cast<UINT>(header.biWidth);
		height = static_cast<UINT>(header.biHeight < 0 ? -header.biHeight : header.biHeight);
		if (!isUsableImageSize(width, height))
			return false;

		size_t nbColors = header.biClrUsed;
		if (nbColors == 0 && header.biBitCount <= 8)
			nbColors = static_cast<size_t>(1) << header.biBitCount;
		if (nbColors > 256)
			return false;
		const size_t masksSize = (header.biCompression == BI_BITFIELDS && header.biSize == sizeof(BITMAPINFOHEADER)) ? 3 * sizeof(DWORD) : 0;
		const size_t bitsOffset = header.biSize + masksSize + nbColors * sizeof(RGBQUAD);
		if (bitsOffset >= dib.size())
			return false;

		if (header.biCompression == BI_RGB || header.biCompression == BI_BITFIELDS)
		{
			const size_t sourceStride = ((static_cast<size_t>(width) * header.biBitCount + 31) / 32) * 4;
			if (header.biBitCount == 0 || bitsOffset + sourceStride * height > dib.size())
				return false;
		}
		else if (header.biCompression == BI_RLE8 || header.biCompression == BI_RLE4)
		{
			if (bitsOffset + header.biSizeImage > dib.size())
				return false;
		}
		else
		{
			return false; // JPEG or PNG in a DIB
		}

		BITMAPINFO bmi{};
		bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
		bmi.bmiHeader.biWidth = static_cast<LONG>(width);
		bmi.bmiHeader.biHeight = -static_cast<LONG>(height);
		bmi.bmiHeader.biPlanes = 1;
		bmi.bmiHeader.biBitCount = 32;
		bmi.bmiHeader.biCompression = BI_RGB;

		void* pBits = nullptr;
		HBITMAP hBitmap = ::CreateDIBSection(nullptr, &bmi, DIB_RGB_COLORS, &pBits, nullptr, 0);
		if (!hBitmap)
			return false;

		bool isOK = false;
		HDC hdc = ::CreateCompatibleDC(nullptr);
		if (hdc && pBits)
		{
			HGDIOBJ oldBitmap = ::SelectObject(hdc, hBitmap);
			const int nbLines = ::SetDIBitsToDevice(hdc, 0, 0, width, height, 0, 0, 0, height,
				dib.data() + bitsOffset, reinterpret_cast<const BITMAPINFO*>(dib.data()), DIB_RGB_COLORS);
			::GdiFlush();
			::SelectObject(hdc, oldBitmap);

			isOK = nbLines > 0;
			if (isOK)
			{
				const auto* p = static_cast<const BYTE*>(pBits);
				pixels.assign(p, p + static_cast<size_t>(width) * height * 4);
				for (size_t i = 3; i < pixels.size(); i += 4)
					pixels[i] = 255; // GDI doesn't keep alpha: the image is opaque
			}
		}
		if (hdc)
			::DeleteDC(hdc);
		::DeleteObject(hBitmap);
		return isOK;
	}

	//
	// Cache of the images to display
	//

	struct ScaledBitmap
	{
		LONG _width = 0;
		LONG _height = 0;
		HBITMAP _hBitmap = nullptr;
	};

	struct CachedImage
	{
		FILETIME _lastWrite{};
		ULONGLONG _fileSize = 0;
		ULONGLONG _lastUse = 0;
		bool _isLoadable = false;
		bool _isNew = true; // (re)loaded, not displayed yet
		UINT _width = 0;
		UINT _height = 0;
		std::vector<ScaledBitmap> _bitmaps;

		CachedImage() = default;
		CachedImage(const CachedImage&) = delete;
		CachedImage& operator=(const CachedImage&) = delete;
		~CachedImage() {
			for (const auto& bitmap : _bitmaps)
				::DeleteObject(bitmap._hBitmap);
		}
	};

	std::map<std::wstring, std::unique_ptr<CachedImage>>& imageCache()
	{
		static std::map<std::wstring, std::unique_ptr<CachedImage>> cache;
		return cache;
	}

	// Returns nullptr if the file doesn't exist. The returned pointer may be invalidated by the next call.
	CachedImage* getCachedImage(const std::wstring& path)
	{
		auto& cache = imageCache();

		std::wstring key = path;
		if (!key.empty())
			::CharLowerBuffW(key.data(), static_cast<DWORD>(key.size()));

		WIN32_FILE_ATTRIBUTE_DATA attributes{};
		if (!::GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &attributes) || (attributes.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
		{
			cache.erase(key);
			return nullptr;
		}
		const ULONGLONG fileSize = (static_cast<ULONGLONG>(attributes.nFileSizeHigh) << 32) | attributes.nFileSizeLow;

		auto it = cache.find(key);
		if (it != cache.end())
		{
			CachedImage& image = *it->second;
			if (::CompareFileTime(&image._lastWrite, &attributes.ftLastWriteTime) == 0 && image._fileSize == fileSize)
			{
				image._lastUse = ::GetTickCount64();
				return &image;
			}
			cache.erase(it); // the file has changed
		}

		if (cache.size() >= maxCachedImages)
		{
			auto leastRecentlyUsed = std::min_element(cache.begin(), cache.end(),
				[](const auto& a, const auto& b) { return a.second->_lastUse < b.second->_lastUse; });
			cache.erase(leastRecentlyUsed);
		}

		auto image = std::make_unique<CachedImage>();
		image->_lastWrite = attributes.ftLastWriteTime;
		image->_fileSize = fileSize;
		image->_lastUse = ::GetTickCount64();
		image->_isLoadable = readImageSize(path, image->_width, image->_height);

		CachedImage* pImage = image.get();
		cache[key] = std::move(image);
		return pImage;
	}

	HBITMAP getDisplayBitmap(CachedImage& image, const std::wstring& path, LONG width, LONG height)
	{
		for (const auto& bitmap : image._bitmaps)
		{
			if (bitmap._width == width && bitmap._height == height)
				return bitmap._hBitmap;
		}

		HBITMAP hBitmap = createDisplayBitmap(path, width, height);
		if (!hBitmap)
			return nullptr;

		if (image._bitmaps.size() >= maxBitmapsPerImage)
		{
			::DeleteObject(image._bitmaps.front()._hBitmap);
			image._bitmaps.erase(image._bitmaps.begin());
		}
		image._bitmaps.push_back({ width, height, hBitmap });
		return hBitmap;
	}

	void drawSelectionFrame(HDC hdc, RECT rect)
	{
		HBRUSH hBrush = ::GetSysColorBrush(COLOR_HIGHLIGHT);
		for (int i = 0; i < selectionFrameWidth; ++i)
		{
			::InflateRect(&rect, 1, 1);
			::FrameRect(hdc, &rect, hBrush);
		}
	}

	//
	// Overlay windows: the images of a line are shown by a child window of Scintilla. As Scintilla clips its children
	// (WS_CLIPCHILDREN), its repaints (at each typed character) don't touch the images, which therefore don't flicker.
	// The overlays are transparent to the mouse: Scintilla gets the clicks, wheel and drag & drop.
	//

	constexpr wchar_t overlayClassName[] = L"NppInlineImageOverlay";

	struct OverlayImage
	{
		std::wstring _path;
		LONG _left = 0; // in the overlay window
		LONG _top = 0;
		LONG _width = 0;
		LONG _height = 0;
		bool _isSelected = false;

		bool operator==(const OverlayImage&) const = default;
	};

	struct OverlayContent
	{
		std::vector<OverlayImage> _images;
		COLORREF _background = 0;
		LONG _width = 0;
		LONG _height = 0;

		bool operator==(const OverlayContent&) const = default;
	};

	void paintOverlay(HWND hwnd, HDC hdc, const OverlayContent& content)
	{
		RECT clientRect{};
		::GetClientRect(hwnd, &clientRect);
		if (clientRect.right <= 0 || clientRect.bottom <= 0)
			return;

		// double buffered
		HDC hdcBuffer = ::CreateCompatibleDC(hdc);
		HBITMAP hBuffer = ::CreateCompatibleBitmap(hdc, clientRect.right, clientRect.bottom);
		HGDIOBJ oldBuffer = ::SelectObject(hdcBuffer, hBuffer);
		if (::GetLayout(hdc) & LAYOUT_RTL)
		{
			::SetLayout(hdc, LAYOUT_RTL | LAYOUT_BITMAPORIENTATIONPRESERVED);
			::SetLayout(hdcBuffer, LAYOUT_RTL | LAYOUT_BITMAPORIENTATIONPRESERVED);
		}

		HBRUSH hBackground = ::CreateSolidBrush(content._background);
		::FillRect(hdcBuffer, &clientRect, hBackground);
		::DeleteObject(hBackground);

		HDC hdcImage = ::CreateCompatibleDC(hdc);
		for (const OverlayImage& image : content._images)
		{
			CachedImage* cachedImage = getCachedImage(image._path);
			HBITMAP hBitmap = (cachedImage && cachedImage->_isLoadable) ? getDisplayBitmap(*cachedImage, image._path, image._width, image._height) : nullptr;
			if (hBitmap)
			{
				HGDIOBJ oldBitmap = ::SelectObject(hdcImage, hBitmap);
				const BLENDFUNCTION blend{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
				::AlphaBlend(hdcBuffer, image._left, image._top, image._width, image._height, hdcImage, 0, 0, image._width, image._height, blend);
				::SelectObject(hdcImage, oldBitmap);
			}

			if (image._isSelected)
				drawSelectionFrame(hdcBuffer, RECT{ image._left, image._top, image._left + image._width, image._top + image._height });
		}
		::DeleteDC(hdcImage);

		::BitBlt(hdc, 0, 0, clientRect.right, clientRect.bottom, hdcBuffer, 0, 0, SRCCOPY);
		::SelectObject(hdcBuffer, oldBuffer);
		::DeleteObject(hBuffer);
		::DeleteDC(hdcBuffer);
	}

	LRESULT CALLBACK overlayWndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
	{
		switch (message)
		{
			case WM_NCHITTEST:
				return HTTRANSPARENT; // Scintilla handles the mouse, including the clicks on the images

			case WM_ERASEBKGND:
				return TRUE;

			case WM_PAINT:
			{
				PAINTSTRUCT ps{};
				HDC hdc = ::BeginPaint(hwnd, &ps);
				const auto* content = reinterpret_cast<const OverlayContent*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
				if (hdc && content)
					paintOverlay(hwnd, hdc, *content);
				::EndPaint(hwnd, &ps);
				return 0;
			}

			default:
				break;
		}
		return ::DefWindowProcW(hwnd, message, wParam, lParam);
	}

	HWND createOverlayWindow(HWND hParent)
	{
		static const bool isRegistered = []() {
			WNDCLASSEXW windowClass{};
			windowClass.cbSize = sizeof(windowClass);
			windowClass.lpfnWndProc = overlayWndProc;
			windowClass.hInstance = ::GetModuleHandleW(nullptr);
			windowClass.hCursor = ::LoadCursor(nullptr, IDC_ARROW);
			windowClass.lpszClassName = overlayClassName;
			return ::RegisterClassExW(&windowClass) != 0 || ::GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
		}();
		if (!isRegistered)
			return nullptr;

		return ::CreateWindowExW(0, overlayClassName, L"", WS_CHILD | WS_CLIPSIBLINGS, 0, 0, 0, 0, hParent, nullptr, ::GetModuleHandleW(nullptr), nullptr);
	}
}

// A child window showing the images of a line
struct InlineImages::Overlay
{
	HWND _hwnd = nullptr;
	OverlayContent _content; // read by the window when it paints
	RECT _rect{};            // in Scintilla client coordinates
	bool _isVisible = false;
	bool _isUsed = false;
	bool _needsPaint = false;
};

InlineImages::InlineImages() = default;

InlineImages::~InlineImages()
{
	for (const auto& overlay : _overlays)
	{
		if (overlay->_hwnd && ::IsWindow(overlay->_hwnd) &&
			::GetWindowLongPtrW(overlay->_hwnd, GWLP_USERDATA) == reinterpret_cast<LONG_PTR>(&overlay->_content))
		{
			::SetWindowLongPtrW(overlay->_hwnd, GWLP_USERDATA, 0);
			::DestroyWindow(overlay->_hwnd);
		}
	}
}

void InlineImages::hideOverlays()
{
	for (const auto& overlay : _overlays)
	{
		if (overlay->_isVisible)
		{
			::ShowWindow(overlay->_hwnd, SW_HIDE);
			overlay->_isVisible = false;
		}
	}
}


void InlineImages::attach(ScintillaEditView* pView)
{
	_pView = pView;
	if (!_pView)
		return;

	// Scintilla must not paint over the overlay windows showing the images
	const LONG_PTR style = ::GetWindowLongPtrW(hwnd(), GWL_STYLE);
	if (!(style & WS_CLIPCHILDREN))
		::SetWindowLongPtrW(hwnd(), GWL_STYLE, style | WS_CLIPCHILDREN);

	if (isFeatureEnabled())
		_pView->execute(SCI_ANNOTATIONSETVISIBLE, ANNOTATION_STANDARD);
}

bool InlineImages::isFeatureEnabled()
{
	return NppParameters::getInstance().getSVP()._inlineImages;
}

UINT InlineImages::updateMessage()
{
	static const UINT message = ::RegisterWindowMessageW(L"NotepadPlusPlus_InlineImages_Update");
	return message;
}

bool InlineImages::clipboardHasImage()
{
	if (::IsClipboardFormatAvailable(privateClipboardFormat()))
		return true;

	if (::IsClipboardFormatAvailable(CF_UNICODETEXT))
		return false; // pasting is possible anyway

	return isImageFormatAvailable();
}

bool InlineImages::isActive() const
{
	if (!_pView || !isFeatureEnabled())
		return false;

	const Buffer* buf = _pView->getCurrentBuffer();
	return buf && !buf->isLargeFile();
}

HWND InlineImages::hwnd() const
{
	return _pView->getHSelf();
}

InlineImages::LayoutKey InlineImages::computeLayoutKey() const
{
	LayoutKey key;
	key._buffer = _pView->getCurrentBuffer();
	key._documentDirectory = documentDirectory();
	key._lineHeight = static_cast<int>(_pView->execute(SCI_TEXTHEIGHT, 0));
	const SIZE maxSize = maxDisplaySize();
	key._maxWidth = static_cast<int>(maxSize.cx);
	key._maxHeight = static_cast<int>(maxSize.cy);
	return key;
}

SIZE InlineImages::maxDisplaySize() const
{
	HWND hNpp = ::GetAncestor(hwnd(), GA_ROOT);
	RECT rc{};
	if (::IsIconic(hNpp))
	{
		WINDOWPLACEMENT placement{};
		placement.length = sizeof(placement);
		if (::GetWindowPlacement(hNpp, &placement))
			rc = placement.rcNormalPosition;
	}
	else
	{
		::GetClientRect(hNpp, &rc);
	}

	const LONG percent = std::clamp(NppParameters::getInstance().getSVP()._inlineImageMaxSizePercent, minMaxSizePercent, maxMaxSizePercent);
	return SIZE{ std::max(minDisplaySize, (rc.right - rc.left) * percent / 100), std::max(minDisplaySize, (rc.bottom - rc.top) * percent / 100) };
}

std::wstring InlineImages::documentDirectory() const
{
	const Buffer* buf = _pView->getCurrentBuffer();
	if (!buf || buf->isUntitled())
		return {};

	const std::wstring path = buf->getFullPathName();
	const size_t pos = path.find_last_of(L"\\/");
	if (pos == std::wstring::npos)
		return {};
	return path.substr(0, pos);
}

std::wstring InlineImages::resolvePath(const std::wstring& rawPath) const
{
	const size_t first = rawPath.find_first_not_of(L" \t");
	if (first == std::wstring::npos)
		return {};
	const size_t last = rawPath.find_last_not_of(L" \t");
	std::wstring path = rawPath.substr(first, last - first + 1);
	std::replace(path.begin(), path.end(), L'/', L'\\');

	if (::PathIsRelativeW(path.c_str()))
	{
		std::wstring base = documentDirectory();
		if (base.empty())
			base = NppParameters::getInstance().getUserPath() + L"\\" + pastedImagesFolder;
		path = base + L"\\" + path;
	}

	DWORD len = ::GetFullPathNameW(path.c_str(), 0, nullptr, nullptr);
	if (len == 0)
		return path;

	std::wstring fullPath(len, L'\0');
	len = ::GetFullPathNameW(path.c_str(), len, fullPath.data(), nullptr);
	if (len == 0 || len >= fullPath.size())
		return path;
	fullPath.resize(len);
	return fullPath;
}

std::vector<InlineImages::Marker> InlineImages::findMarkersInLine(intptr_t line, bool* pIsMarkerOnlyLine) const
{
	std::vector<Marker> markers;
	if (pIsMarkerOnlyLine)
		*pIsMarkerOnlyLine = false;

	const intptr_t lineStart = _pView->execute(SCI_POSITIONFROMLINE, line);
	const intptr_t lineEnd = _pView->execute(SCI_GETLINEENDPOSITION, line);
	const intptr_t length = lineEnd - lineStart;
	if (lineStart < 0 || length < static_cast<intptr_t>(markerPrefix.size() + markerSuffix.size() + 1) || length > maxScannedLineLen)
		return markers;

	std::string text(static_cast<size_t>(length) + 1, '\0');
	Sci_TextRangeFull range{ { lineStart, lineEnd }, text.data() };
	_pView->execute(SCI_GETTEXTRANGEFULL, 0, reinterpret_cast<LPARAM>(&range));
	text.resize(static_cast<size_t>(length));

	size_t pos = text.find(markerPrefix);
	if (pos == std::string::npos)
		return markers;

	const UINT codepage = static_cast<UINT>(_pView->execute(SCI_GETCODEPAGE));
	while (pos != std::string::npos)
	{
		const size_t pathStart = pos + markerPrefix.size();
		const size_t pathEnd = text.find(markerSuffix, pathStart);
		if (pathEnd == std::string::npos)
			break;

		const std::wstring rawPath = toWide(text.substr(pathStart, pathEnd - pathStart), codepage);
		if (isValidMarkerPath(rawPath))
		{
			Marker marker;
			marker._start = lineStart + static_cast<intptr_t>(pos);
			marker._end = lineStart + static_cast<intptr_t>(pathEnd + markerSuffix.size());
			marker._path = resolvePath(rawPath);
			if (!marker._path.empty())
				markers.push_back(std::move(marker));
			pos = text.find(markerPrefix, pathEnd + markerSuffix.size());
		}
		else
		{
			pos = text.find(markerPrefix, pathStart);
		}
	}

	if (pIsMarkerOnlyLine && !markers.empty())
	{
		// nothing but blanks around the markers
		auto isBlank = [&text](size_t from, size_t to) {
			return from >= to || text.find_first_not_of(" \t", from) >= to;
		};

		bool isMarkerOnly = true;
		size_t previousEnd = 0;
		for (const Marker& marker : markers)
		{
			isMarkerOnly = isMarkerOnly && isBlank(previousEnd, static_cast<size_t>(marker._start - lineStart));
			previousEnd = static_cast<size_t>(marker._end - lineStart);
		}
		*pIsMarkerOnlyLine = isMarkerOnly && isBlank(previousEnd, text.size());
	}
	return markers;
}

bool InlineImages::isMarkerTextHidden(intptr_t line, bool isMarkerOnlyLine) const
{
	// A line with other text is always shown, so that nothing typed there is hidden
	return isMarkerOnlyLine && line != _revealedLine && NppParameters::getInstance().getSVP()._inlineImageHideMarker;
}

// Returns the start of the first marker of the caret line when nothing is selected and the marker text is hidden, -1 otherwise.
// pPath gets the image path only if the line has a single marker.
intptr_t InlineImages::caretLineMarker(std::wstring* pPath, intptr_t* pLine) const
{
	if (_pView->execute(SCI_GETSELECTIONS) != 1 || !_pView->execute(SCI_GETSELECTIONEMPTY))
		return -1;

	const intptr_t line = _pView->execute(SCI_LINEFROMPOSITION, _pView->execute(SCI_GETCURRENTPOS));
	bool isMarkerOnlyLine = false;
	const std::vector<Marker> markers = findMarkersInLine(line, &isMarkerOnlyLine);
	if (markers.empty() || !isMarkerTextHidden(line, isMarkerOnlyLine))
		return -1;

	if (pPath && markers.size() == 1)
		*pPath = markers.front()._path;
	if (pLine)
		*pLine = line;
	return markers.front()._start;
}

void InlineImages::hideRevealedLine()
{
	if (_revealedLine < 0)
		return;

	markLineDirty(_revealedLine, _revealedLine); // less room is needed when the image starts on the marker line
	_revealedLine = -1;
	postUpdate();
	::InvalidateRect(hwnd(), nullptr, FALSE);
}

// Returns the lines (sorted, unique) of [fromPos, toPos) holding a marker prefix.
// The text is read on both sides of the gap of Scintilla's buffer, so that the gap doesn't move.
std::vector<intptr_t> InlineImages::findMarkerLines(intptr_t fromPos, intptr_t toPos) const
{
	std::vector<intptr_t> lines;
	const auto prefixLen = static_cast<intptr_t>(markerPrefix.size());
	if (toPos - fromPos < prefixLen)
		return lines;

	std::vector<intptr_t> positions;
	auto searchContiguous = [&](intptr_t from, intptr_t to) {
		if (to - from < prefixLen)
			return;

		const auto* text = reinterpret_cast<const char*>(_pView->execute(SCI_GETRANGEPOINTER, from, to - from));
		if (!text)
			return;

		const std::string_view textView(text, static_cast<size_t>(to - from));
		for (size_t pos = textView.find(markerPrefix); pos != std::string_view::npos; pos = textView.find(markerPrefix, pos + 1))
			positions.push_back(from + static_cast<intptr_t>(pos));
	};

	const intptr_t gap = std::clamp(static_cast<intptr_t>(_pView->execute(SCI_GETGAPPOSITION)), fromPos, toPos);

	searchContiguous(fromPos, gap);

	// a prefix crossing the gap
	const intptr_t aroundStart = std::max(fromPos, gap - prefixLen + 1);
	const intptr_t aroundEnd = std::min(toPos, gap + prefixLen - 1);
	if (aroundEnd - aroundStart >= prefixLen)
	{
		std::string around(static_cast<size_t>(aroundEnd - aroundStart) + 1, '\0');
		Sci_TextRangeFull range{ { aroundStart, aroundEnd }, around.data() };
		_pView->execute(SCI_GETTEXTRANGEFULL, 0, reinterpret_cast<LPARAM>(&range));
		const std::string_view textView(around.data(), static_cast<size_t>(aroundEnd - aroundStart));
		for (size_t pos = textView.find(markerPrefix); pos != std::string_view::npos; pos = textView.find(markerPrefix, pos + 1))
			positions.push_back(aroundStart + static_cast<intptr_t>(pos));
	}

	searchContiguous(gap, toPos);

	for (const intptr_t pos : positions)
	{
		const intptr_t line = _pView->execute(SCI_LINEFROMPOSITION, pos);
		if (lines.empty() || lines.back() != line)
			lines.push_back(line);
	}
	return lines;
}

std::string InlineImages::annotationText(intptr_t line, const std::vector<Marker>& markers, bool isMarkerTextHidden) const
{
	const SIZE maxSize = maxDisplaySize();
	LONG imageHeight = 0;
	std::wstring unavailablePath;
	for (const Marker& marker : markers)
	{
		const CachedImage* image = getCachedImage(marker._path);
		if (image && image->_isLoadable)
			imageHeight = std::max(imageHeight, fitSize(image->_width, image->_height, maxSize.cx, maxSize.cy).cy);
		else if (unavailablePath.empty())
			unavailablePath = marker._path;
	}

	if (imageHeight == 0)
	{
		if (unavailablePath.empty())
			return {};

		// Scintilla shows this text under the marker
		const UINT codepage = static_cast<UINT>(_pView->execute(SCI_GETCODEPAGE));
		return std::string(notFoundNotePrefix) + fromWide(markerPathFor(unavailablePath), codepage);
	}

	// blank lines reserving the room for the images. With the marker text hidden, the images start on the marker line.
	const LONG lineHeight = std::max(1L, static_cast<LONG>(_pView->execute(SCI_TEXTHEIGHT, line)));
	LONG nbLines = (imageHeight + 2 * imagePadding + lineHeight - 1) / lineHeight;
	if (isMarkerTextHidden)
		nbLines = std::max(1L, nbLines - 1);
	std::string text = " ";
	for (LONG i = 1; i < nbLines; ++i)
		text += "\n ";
	return text;
}

std::string InlineImages::currentAnnotation(intptr_t line) const
{
	const intptr_t length = _pView->execute(SCI_ANNOTATIONGETTEXT, line, 0);
	if (length <= 0)
		return {};

	std::string text(static_cast<size_t>(length) + 1, '\0');
	_pView->execute(SCI_ANNOTATIONGETTEXT, line, reinterpret_cast<LPARAM>(text.data()));
	text.resize(static_cast<size_t>(length));
	return text;
}

void InlineImages::updateLine(intptr_t line)
{
	const std::string current = currentAnnotation(line);
	if (!current.empty() && !isOwnAnnotation(current))
		return; // annotation set by a plugin: leave it alone

	bool isMarkerOnlyLine = false;
	const std::vector<Marker> markers = findMarkersInLine(line, &isMarkerOnlyLine);
	const std::string wanted = markers.empty() ? std::string() : annotationText(line, markers, isMarkerTextHidden(line, isMarkerOnlyLine));
	if (wanted == current)
		return;

	if (wanted.empty())
	{
		_pView->execute(SCI_ANNOTATIONSETTEXT, line, 0);
	}
	else
	{
		_pView->execute(SCI_ANNOTATIONSETTEXT, line, reinterpret_cast<LPARAM>(wanted.c_str()));
		// the note looks like the line numbers, not like the text of the document
		const bool isNote = wanted.starts_with(notFoundNotePrefix);
		_pView->execute(SCI_ANNOTATIONSETSTYLE, line, isNote ? STYLE_LINENUMBER : 0);
		documentsWithAnnotations().insert(_pView->execute(SCI_GETDOCPOINTER));
	}
}

void InlineImages::rescan(intptr_t firstLine, intptr_t lastLine, bool clearStaleAnnotations)
{
	const intptr_t lineCount = _pView->execute(SCI_GETLINECOUNT);
	firstLine = std::max<intptr_t>(0, firstLine);
	lastLine = std::min(lastLine, lineCount - 1);
	if (firstLine > lastLine)
		return;

	const intptr_t fromPos = _pView->execute(SCI_POSITIONFROMLINE, firstLine);
	const intptr_t toPos = _pView->execute(SCI_GETLINEENDPOSITION, lastLine);
	const std::vector<intptr_t> markerLines = findMarkerLines(fromPos, toPos);

	if (!clearStaleAnnotations)
	{
		for (const intptr_t line : markerLines)
			updateLine(line);
		return;
	}

	size_t i = 0;
	for (intptr_t line = firstLine; line <= lastLine; ++line)
	{
		if (i < markerLines.size() && markerLines[i] == line)
		{
			updateLine(line);
			++i;
		}
		else if (_pView->execute(SCI_ANNOTATIONGETLINES, line) > 0)
		{
			updateLine(line); // removes an annotation left by a marker that is gone
		}
	}
}

void InlineImages::clearOwnAnnotations()
{
	const LRESULT document = _pView->execute(SCI_GETDOCPOINTER);
	if (!documentsWithAnnotations().contains(document))
		return;

	const intptr_t lineCount = _pView->execute(SCI_GETLINECOUNT);
	for (intptr_t line = 0; line < lineCount; ++line)
	{
		if (_pView->execute(SCI_ANNOTATIONGETLINES, line) > 0 && isOwnAnnotation(currentAnnotation(line)))
			_pView->execute(SCI_ANNOTATIONSETTEXT, line, 0);
	}
	documentsWithAnnotations().erase(document);
}

void InlineImages::markLineDirty(intptr_t firstLine, intptr_t lastLine)
{
	if (_dirtyFirstLine < 0)
	{
		_dirtyFirstLine = firstLine;
		_dirtyLastLine = lastLine;
	}
	else
	{
		_dirtyFirstLine = std::min(_dirtyFirstLine, firstLine);
		_dirtyLastLine = std::max(_dirtyLastLine, lastLine);
	}
}

void InlineImages::postUpdate()
{
	if (!_updatePosted)
		_updatePosted = ::PostMessage(hwnd(), updateMessage(), 0, 0) != FALSE;
}

void InlineImages::onBufferActivated()
{
	if (!_pView)
		return;

	_dirtyFirstLine = -1;
	_dirtyLastLine = -1;
	_fullRescanPending = false;
	_selectedMarkerStart = -1;
	_caretImageLine = -1;
	_revealedLine = -1;
	_lastClickMarker = -1;
	_drawnImages.clear();

	if (!isActive())
	{
		clearOwnAnnotations();
		return;
	}

	_pView->execute(SCI_ANNOTATIONSETVISIBLE, ANNOTATION_STANDARD);
	_layoutKey = computeLayoutKey();
	rescan(0, _pView->execute(SCI_GETLINECOUNT) - 1, false);
}

void InlineImages::onTextModified(intptr_t position, intptr_t length, intptr_t linesAdded, bool isInsertion)
{
	if (!isActive())
		return;

	const intptr_t line = _pView->execute(SCI_LINEFROMPOSITION, position);
	const intptr_t lastLine = isInsertion ? _pView->execute(SCI_LINEFROMPOSITION, position + length) : line;

	// keep a pending range on the same text
	if (_dirtyFirstLine >= 0 && linesAdded != 0)
	{
		if (_dirtyFirstLine > line)
			_dirtyFirstLine = std::max(line, _dirtyFirstLine + linesAdded);
		if (_dirtyLastLine > line)
			_dirtyLastLine = std::max(line, _dirtyLastLine + linesAdded);
	}
	if (_revealedLine > line && linesAdded != 0)
		_revealedLine = std::max(line, _revealedLine + linesAdded);
	_lastClickMarker = -1;

	// When a line is removed, Scintilla drops the annotation of the line before it, so that line is checked too
	markLineDirty(std::max<intptr_t>(0, line - 1), lastLine);
	postUpdate();
}

void InlineImages::onSelectionChanged()
{
	if (!isActive())
		return;

	const intptr_t caretLine = _pView->execute(SCI_LINEFROMPOSITION, _pView->execute(SCI_GETCURRENTPOS));

	// the marker text shown by a double-click is hidden again once the caret has left its line
	if (_revealedLine >= 0 && caretLine != _revealedLine)
		hideRevealedLine();

	const intptr_t selected = selectedMarker();

	// a selection inside a hidden marker text (found text, selected word...) shows it
	if (selected < 0 && _pView->execute(SCI_GETSELECTIONS) == 1 && !_pView->execute(SCI_GETSELECTIONEMPTY) &&
		_pView->execute(SCI_LINEFROMPOSITION, _pView->execute(SCI_GETANCHOR)) == caretLine)
	{
		bool isMarkerOnlyLine = false;
		const std::vector<Marker> markers = findMarkersInLine(caretLine, &isMarkerOnlyLine);
		if (!markers.empty() && isMarkerTextHidden(caretLine, isMarkerOnlyLine))
		{
			_revealedLine = caretLine;
			markLineDirty(caretLine, caretLine);
			postUpdate();
			::InvalidateRect(hwnd(), nullptr, FALSE);
		}
	}

	intptr_t caretImageLine = -1;
	caretLineMarker(nullptr, &caretImageLine);

	if (selected != _selectedMarkerStart || caretImageLine != _caretImageLine)
	{
		_selectedMarkerStart = selected;
		_caretImageLine = caretImageLine;
		::InvalidateRect(hwnd(), nullptr, FALSE); // the selection frame is drawn around the image
	}
}

void InlineImages::onDeferredUpdate()
{
	_updatePosted = false;
	if (!_pView)
		return;

	const bool isFullRescan = _fullRescanPending;
	const intptr_t firstLine = _dirtyFirstLine;
	const intptr_t lastLine = _dirtyLastLine;
	_fullRescanPending = false;
	_dirtyFirstLine = -1;
	_dirtyLastLine = -1;

	if (!isActive())
		return;

	if (isFullRescan)
		rescan(0, _pView->execute(SCI_GETLINECOUNT) - 1, false);

	if (firstLine >= 0)
		rescan(firstLine, lastLine, true);
}

void InlineImages::refreshAll()
{
	if (!_pView)
		return;

	_dirtyFirstLine = -1;
	_dirtyLastLine = -1;
	_fullRescanPending = false;

	if (isActive())
	{
		_pView->execute(SCI_ANNOTATIONSETVISIBLE, ANNOTATION_STANDARD);
		_layoutKey = computeLayoutKey();
		rescan(0, _pView->execute(SCI_GETLINECOUNT) - 1, true);
	}
	else
	{
		_drawnImages.clear();
		hideOverlays();
		clearOwnAnnotations();
	}
	::InvalidateRect(hwnd(), nullptr, FALSE);
}

void InlineImages::updateOverlays()
{
	_drawnImages.clear();
	if (!isActive())
	{
		hideOverlays();
		return;
	}

	const LayoutKey key = computeLayoutKey();
	if (!(key == _layoutKey))
	{
		// zoom, font, window size... changed: the room reserved for the images has to be computed again
		_layoutKey = key;
		_fullRescanPending = true;
		postUpdate();
	}

	HWND hSci = hwnd();
	RECT clientRect{};
	::GetClientRect(hSci, &clientRect);

	LONG textLeft = 0;
	const int nbMargins = static_cast<int>(_pView->execute(SCI_GETMARGINS));
	for (int i = 0; i < nbMargins; ++i)
		textLeft += static_cast<LONG>(_pView->execute(SCI_GETMARGINWIDTHN, i));
	if (textLeft >= clientRect.right)
	{
		hideOverlays();
		return;
	}

	const int lineHeight = std::max(1, key._lineHeight);
	const intptr_t firstVisible = _pView->execute(SCI_GETFIRSTVISIBLELINE);
	const intptr_t nbVisible = _pView->execute(SCI_LINESONSCREEN) + 1;
	const intptr_t firstLine = _pView->execute(SCI_DOCLINEFROMVISIBLE, firstVisible);
	const intptr_t lastLine = _pView->execute(SCI_DOCLINEFROMVISIBLE, firstVisible + nbVisible);
	const intptr_t selected = selectedMarker();
	intptr_t caretImageLine = -1;
	caretLineMarker(nullptr, &caretImageLine);
	const auto background = static_cast<COLORREF>(_pView->execute(SCI_STYLEGETBACK, STYLE_DEFAULT));

	// the images of each visible line, in a block covering the room reserved for them (and the marker text, if hidden)
	std::vector<std::pair<RECT, OverlayContent>> blocks;

	for (intptr_t line = firstLine; line <= lastLine; ++line)
	{
		if (!_pView->execute(SCI_GETLINEVISIBLE, line))
			continue;

		bool isMarkerOnlyLine = false;
		const std::vector<Marker> markers = findMarkersInLine(line, &isMarkerOnlyLine);
		const intptr_t nbAnnotationLines = _pView->execute(SCI_ANNOTATIONGETLINES, line);
		const std::string annotation = nbAnnotationLines > 0 ? currentAnnotation(line) : std::string();
		const bool hasOwnAnnotation = isOwnAnnotation(annotation);

		// repair what a missed notification left behind
		if ((markers.empty() && hasOwnAnnotation) || (!markers.empty() && annotation.empty()))
		{
			markLineDirty(line, line);
			continue;
		}

		if (markers.empty() || !hasOwnAnnotation)
			continue;

		if (annotation.starts_with(notFoundNotePrefix))
		{
			// Scintilla shows the note. Has an image file appeared since?
			const bool hasImage = std::any_of(markers.begin(), markers.end(), [](const Marker& marker) {
				const CachedImage* image = getCachedImage(marker._path);
				return image && image->_isLoadable;
			});
			if (hasImage)
				markLineDirty(line, line);
			continue;
		}

		// the annotation starts below the last display line of the text (several ones when wrapped)
		const intptr_t lineStartPos = _pView->execute(SCI_POSITIONFROMLINE, line);
		const int textTop = static_cast<int>(_pView->execute(SCI_POINTYFROMPOSITION, 0, lineStartPos));
		const int annotationTop = static_cast<int>(_pView->execute(SCI_POINTYFROMPOSITION, 0, _pView->execute(SCI_GETLINEENDPOSITION, line))) + lineHeight;
		const bool isHidden = isMarkerTextHidden(line, isMarkerOnlyLine);
		const int top = isHidden ? textTop : annotationTop;
		const int roomHeight = (annotationTop - top) + static_cast<int>(nbAnnotationLines) * lineHeight;
		if (top >= clientRect.bottom || top + roomHeight <= 0)
			continue;

		const RECT blockRect{ textLeft, top, clientRect.right, top + roomHeight };
		OverlayContent content;
		content._background = background;
		content._width = blockRect.right - blockRect.left;
		content._height = blockRect.bottom - blockRect.top;

		LONG x = static_cast<LONG>(_pView->execute(SCI_POINTXFROMPOSITION, 0, lineStartPos));
		for (const Marker& marker : markers)
		{
			CachedImage* image = getCachedImage(marker._path);
			if (!image || !image->_isLoadable)
				continue;

			if (image->_isNew)
			{
				// the file may have been changed in the meantime (other size): check the room reserved for it once
				image->_isNew = false;
				markLineDirty(line, line);
			}

			const SIZE size = fitSize(image->_width, image->_height, key._maxWidth, std::min(key._maxHeight, roomHeight - 2 * imagePadding));
			if (!getDisplayBitmap(*image, marker._path, size.cx, size.cy))
			{
				image->_isLoadable = false; // don't try to decode it at each paint
				markLineDirty(line, line);
				continue;
			}

			const RECT rect{ x, top + imagePadding, x + size.cx, top + imagePadding + size.cy };
			const bool isSelected = marker._start == selected || line == caretImageLine;
			content._images.push_back({ marker._path, rect.left - blockRect.left, rect.top - blockRect.top, size.cx, size.cy, isSelected });

			// for the mouse: the part of the image beside the margins
			const RECT clickableRect{ std::max(rect.left, textLeft), rect.top, rect.right, rect.bottom };
			if (clickableRect.left < clickableRect.right)
				_drawnImages.push_back({ clickableRect, marker._start, marker._end });

			x += size.cx + imageGap;
		}

		if (content._images.empty())
			markLineDirty(line, line); // the image files are gone: the note is shown instead
		else
			blocks.emplace_back(blockRect, std::move(content));
	}

	// 1. a visible overlay already showing the same images is only moved (scrolling, typing elsewhere)
	for (const auto& overlay : _overlays)
		overlay->_isUsed = false;

	std::vector<Overlay*> assigned(blocks.size(), nullptr);
	for (size_t i = 0; i < blocks.size(); ++i)
	{
		for (const auto& overlay : _overlays)
		{
			if (!overlay->_isUsed && overlay->_isVisible && overlay->_content == blocks[i].second)
			{
				overlay->_isUsed = true;
				assigned[i] = overlay.get();
				break;
			}
		}
	}

	// 2. the other blocks get a free (or new) overlay, painted again
	for (size_t i = 0; i < blocks.size(); ++i)
	{
		if (assigned[i])
			continue;

		Overlay* freeOverlay = nullptr;
		for (const auto& overlay : _overlays)
		{
			if (!overlay->_isUsed)
			{
				freeOverlay = overlay.get();
				break;
			}
		}

		if (!freeOverlay)
		{
			HWND hOverlay = createOverlayWindow(hSci);
			if (!hOverlay)
				continue;

			_overlays.push_back(std::make_unique<Overlay>());
			freeOverlay = _overlays.back().get();
			freeOverlay->_hwnd = hOverlay;
			::SetWindowLongPtrW(hOverlay, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&freeOverlay->_content));
		}

		freeOverlay->_isUsed = true;
		freeOverlay->_content = std::move(blocks[i].second);
		freeOverlay->_needsPaint = true;
		assigned[i] = freeOverlay;
	}

	// 3. place them
	for (size_t i = 0; i < blocks.size(); ++i)
	{
		Overlay* overlay = assigned[i];
		if (!overlay)
			continue;

		const RECT& rect = blocks[i].first;
		if (!overlay->_isVisible || !::EqualRect(&overlay->_rect, &rect))
		{
			UINT flags = SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW;
			if (overlay->_needsPaint)
				flags |= SWP_NOCOPYBITS;
			::SetWindowPos(overlay->_hwnd, nullptr, rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top, flags);
			overlay->_rect = rect;
			overlay->_isVisible = true;
		}

		if (overlay->_needsPaint)
		{
			::InvalidateRect(overlay->_hwnd, nullptr, FALSE);
			overlay->_needsPaint = false;
		}
	}

	for (const auto& overlay : _overlays)
	{
		if (!overlay->_isUsed && overlay->_isVisible)
		{
			::ShowWindow(overlay->_hwnd, SW_HIDE);
			overlay->_isVisible = false;
		}
	}

	if (_dirtyFirstLine >= 0)
		postUpdate();
}

bool InlineImages::onMouseButtonDown(LPARAM lParam, bool isLeftButton)
{
	if (_drawnImages.empty() || !isActive())
		return false;

	if ((::GetKeyState(VK_SHIFT) & 0x8000) || (::GetKeyState(VK_CONTROL) & 0x8000) || (::GetKeyState(VK_MENU) & 0x8000))
		return false;

	const POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
	for (const DrawnImage& image : _drawnImages)
	{
		if (!::PtInRect(&image._rect, pt))
			continue;

		const intptr_t markerStart = image._markerStart;
		const intptr_t markerEnd = image._markerEnd;

		const LONG clickTime = ::GetMessageTime();
		const bool isDoubleClick = isLeftButton && markerStart == _lastClickMarker &&
			static_cast<DWORD>(clickTime - _lastClickTime) <= ::GetDoubleClickTime() &&
			std::abs(pt.x - _lastClickPoint.x) <= ::GetSystemMetrics(SM_CXDOUBLECLK) / 2 &&
			std::abs(pt.y - _lastClickPoint.y) <= ::GetSystemMetrics(SM_CYDOUBLECLK) / 2;
		_lastClickMarker = (isLeftButton && !isDoubleClick) ? markerStart : -1;
		_lastClickTime = clickTime;
		_lastClickPoint = pt;

		if (::GetFocus() != hwnd())
			::SetFocus(hwnd());

		if (isDoubleClick)
		{
			// show the marker text, with the caret at its end, until the caret leaves the line
			const intptr_t line = _pView->execute(SCI_LINEFROMPOSITION, markerStart);
			_revealedLine = line;
			_pView->execute(SCI_SETEMPTYSELECTION, markerEnd);
			updateLine(line);
			onSelectionChanged();
			::InvalidateRect(hwnd(), nullptr, FALSE);
			return true;
		}

		// select the marker, without scrolling to it
		_pView->execute(SCI_SETEMPTYSELECTION, markerStart);
		_pView->execute(SCI_SETCURRENTPOS, markerEnd);
		onSelectionChanged();
		return true;
	}
	return false;
}

bool InlineImages::isCursorOnImage() const
{
	if (_drawnImages.empty())
		return false;

	POINT pt{};
	if (!::GetCursorPos(&pt) || !::ScreenToClient(hwnd(), &pt))
		return false;

	return std::any_of(_drawnImages.begin(), _drawnImages.end(), [&pt](const DrawnImage& image) { return ::PtInRect(&image._rect, pt) != FALSE; });
}

// Returns the start of the marker if the selection is exactly one marker (surrounding blanks allowed), -1 otherwise
intptr_t InlineImages::selectedMarker(std::wstring* pPath) const
{
	if (_pView->execute(SCI_GETSELECTIONS) != 1 || _pView->execute(SCI_SELECTIONISRECTANGLE))
		return -1;

	const intptr_t selStart = _pView->execute(SCI_GETSELECTIONSTART);
	const intptr_t selEnd = _pView->execute(SCI_GETSELECTIONEND);
	if (selStart >= selEnd)
		return -1;

	const intptr_t line = _pView->execute(SCI_LINEFROMPOSITION, selStart);
	if (_pView->execute(SCI_LINEFROMPOSITION, selEnd) > line + 1)
		return -1;

	auto isBlank = [this](intptr_t from, intptr_t to) {
		if (from >= to)
			return true;
		if (to - from > maxBlankCheckLen)
			return false;

		std::string text(static_cast<size_t>(to - from) + 1, '\0');
		Sci_TextRangeFull range{ { from, to }, text.data() };
		_pView->execute(SCI_GETTEXTRANGEFULL, 0, reinterpret_cast<LPARAM>(&range));
		text.resize(static_cast<size_t>(to - from));
		return text.find_first_not_of(" \t\r\n") == std::string::npos;
	};

	for (const Marker& marker : findMarkersInLine(line))
	{
		if (marker._start < selStart || marker._end > selEnd)
			continue;

		if (!isBlank(selStart, marker._start) || !isBlank(marker._end, selEnd))
			return -1;

		if (pPath)
			*pPath = marker._path;
		return marker._start;
	}
	return -1;
}

bool InlineImages::canPaste() const
{
	return isActive() && !_pView->execute(SCI_GETREADONLY) && clipboardHasImage();
}

std::wstring InlineImages::imageStoreDirectory() const
{
	const std::wstring docDir = documentDirectory();
	if (!docDir.empty())
	{
		std::wstring name = _pView->getCurrentBuffer()->getFileName();
		const size_t dot = name.find_last_of(L'.');
		if (dot != std::wstring::npos && dot > 0)
			name.resize(dot);

		const std::wstring dir = docDir + L"\\" + name + imagesFolderSuffix;
		if (ensureDirectory(dir))
			return dir;
	}

	// untitled document, or the folder of the document is not writable
	const std::wstring dir = NppParameters::getInstance().getUserPath() + L"\\" + pastedImagesFolder;
	if (ensureDirectory(dir))
		return dir;
	return {};
}

// Path written in the marker: relative (with '/') if the image is in the folder of the document or below, absolute otherwise
std::wstring InlineImages::markerPathFor(const std::wstring& imagePath) const
{
	const std::wstring docDir = documentDirectory();
	if (!docDir.empty() && imagePath.size() > docDir.size() + 1 && imagePath[docDir.size()] == L'\\' &&
		_wcsnicmp(imagePath.c_str(), docDir.c_str(), docDir.size()) == 0)
	{
		std::wstring relativePath = imagePath.substr(docDir.size() + 1);
		std::replace(relativePath.begin(), relativePath.end(), L'\\', L'/');
		return relativePath;
	}
	return imagePath;
}

void InlineImages::insertMarkers(const std::vector<std::wstring>& imagePaths)
{
	const std::wstring eol = _pView->getEOLString();
	const intptr_t selStart = _pView->execute(SCI_GETSELECTIONSTART);
	const intptr_t firstLine = _pView->execute(SCI_LINEFROMPOSITION, selStart);
	const intptr_t lineStart = _pView->execute(SCI_POSITIONFROMLINE, firstLine);

	std::wstring text;
	if (selStart != lineStart)
		text = eol; // a marker starts its own line

	const std::wstring prefix(markerPrefix.begin(), markerPrefix.end());
	const std::wstring suffix(markerSuffix.begin(), markerSuffix.end());
	for (const auto& path : imagePaths)
		text += prefix + markerPathFor(path) + suffix + eol;

	const std::string textA = fromWide(text, static_cast<UINT>(_pView->execute(SCI_GETCODEPAGE)));
	_pView->execute(SCI_BEGINUNDOACTION);
	_pView->execute(SCI_REPLACESEL, 0, reinterpret_cast<LPARAM>(textA.c_str()));
	_pView->execute(SCI_ENDUNDOACTION);

	// reserve the room for the images now, so that the caret (after them) can be scrolled into view
	const intptr_t lastLine = _pView->execute(SCI_LINEFROMPOSITION, _pView->execute(SCI_GETCURRENTPOS));
	rescan(firstLine, lastLine, true);
	_pView->execute(SCI_SCROLLCARET);
}

bool InlineImages::pasteFromClipboard()
{
	if (!isActive() || _pView->execute(SCI_GETREADONLY))
		return false;

	const bool hasPrivateFormat = ::IsClipboardFormatAvailable(privateClipboardFormat()) != FALSE;
	if (!hasPrivateFormat && !isImageFormatAvailable())
		return false;

	std::vector<BYTE> privateData;
	std::vector<BYTE> pngData;
	std::vector<BYTE> dibData;
	std::vector<std::wstring> files;

	if (!::OpenClipboard(hwnd()))
		return false;

	if (!hasPrivateFormat && ::IsClipboardFormatAvailable(CF_UNICODETEXT) && !isClipboardTextBlank())
	{
		::CloseClipboard();
		return false; // text is pasted as usual
	}

	if (hasPrivateFormat)
	{
		privateData = readClipboardBytes(privateClipboardFormat());
	}
	else
	{
		if (::IsClipboardFormatAvailable(pngClipboardFormat()))
			pngData = readClipboardBytes(pngClipboardFormat());
		if (::IsClipboardFormatAvailable(CF_DIB))
			dibData = readClipboardBytes(CF_DIB);

		HDROP hDrop = static_cast<HDROP>(::GetClipboardData(CF_HDROP));
		if (pngData.empty() && dibData.empty() && hDrop)
		{
			const UINT nbFiles = ::DragQueryFileW(hDrop, 0xFFFFFFFF, nullptr, 0);
			for (UINT i = 0; i < nbFiles; ++i)
			{
				const UINT len = ::DragQueryFileW(hDrop, i, nullptr, 0);
				std::wstring file(len + 1, L'\0');
				if (::DragQueryFileW(hDrop, i, file.data(), len + 1) == len)
				{
					file.resize(len);
					files.push_back(std::move(file));
				}
			}
		}
	}
	::CloseClipboard();

	std::vector<std::wstring> imagePaths;

	if (!privateData.empty())
	{
		// an image copied from Notepad++: reference the same file
		const auto* p = reinterpret_cast<const wchar_t*>(privateData.data());
		const std::wstring path(p, wcsnlen(p, privateData.size() / sizeof(wchar_t)));
		if (getCachedImage(path))
			imagePaths.push_back(path);
	}
	else if (!pngData.empty() || !dibData.empty())
	{
		ComPtr<IWICImagingFactory> factory = createWicFactory();
		if (!factory)
			return false;

		std::vector<BYTE> png;
		if (!pngData.empty() && isDecodableImage(factory.Get(), pngData))
		{
			png = std::move(pngData);
		}
		else if (!dibData.empty())
		{
			std::vector<BYTE> pixels;
			UINT width = 0;
			UINT height = 0;
			if (dibToPixels(dibData, pixels, width, height))
				encodePng(factory.Get(), pixels, width, height, png);
		}

		if (png.empty())
			return false;

		const std::wstring dir = imageStoreDirectory();
		if (dir.empty())
			return false;

		const std::wstring path = uniqueFilePath(dir, timestampedImageName(), L".png");
		if (!writeNewFile(path, png))
			return false;
		imagePaths.push_back(path);
	}
	else
	{
		// image files copied in the Explorer
		std::wstring dir;
		for (const auto& file : files)
		{
			UINT width = 0;
			UINT height = 0;
			if (!readImageSize(file, width, height))
				continue;

			if (markerPathFor(file) != file)
			{
				imagePaths.push_back(file); // already next to the document
				continue;
			}

			if (dir.empty())
				dir = imageStoreDirectory();
			if (dir.empty())
				break;

			std::wstring stem = ::PathFindFileNameW(file.c_str());
			const std::wstring extension = ::PathFindExtensionW(file.c_str());
			stem.resize(stem.size() - extension.size());
			const std::wstring copy = uniqueFilePath(dir, stem, extension);
			if (::CopyFileW(file.c_str(), copy.c_str(), TRUE))
				imagePaths.push_back(copy);
		}
	}

	if (imagePaths.empty())
		return false;

	insertMarkers(imagePaths);
	return true;
}

bool InlineImages::copySelectedImage(bool isCut)
{
	if (!isActive() || (isCut && _pView->execute(SCI_GETREADONLY)))
		return false;

	// the selected marker, or the image of the caret line when its marker text is hidden
	std::wstring path;
	const bool isCaretLineImage = selectedMarker(&path) < 0;
	if (isCaretLineImage && (caretLineMarker(&path) < 0 || path.empty()))
		return false;

	ComPtr<IWICImagingFactory> factory = createWicFactory();
	if (!factory)
		return false;

	std::vector<BYTE> pixels;
	UINT width = 0;
	UINT height = 0;
	if (!decodeFullSize(factory.Get(), path, pixels, width, height))
		return false; // not an image (any more): the marker is copied as text

	// PNG keeps the transparency, CF_DIB is for the programs not knowing PNG
	std::vector<BYTE> png;
	std::vector<BYTE> header;
	if (!readFileBytes(path, header, 8) || !isPngData(header) || !readFileBytes(path, png))
	{
		png.clear();
		encodePng(factory.Get(), pixels, width, height, png);
	}
	const std::vector<BYTE> dib = makeOpaqueDib(pixels, width, height);

	if (!::OpenClipboard(hwnd()))
		return false;

	// in order of preference for the programs enumerating the formats
	::EmptyClipboard();
	if (!png.empty())
		setClipboardBytes(pngClipboardFormat(), png.data(), png.size());
	setClipboardBytes(CF_DIB, dib.data(), dib.size());
	setClipboardBytes(privateClipboardFormat(), path.c_str(), (path.size() + 1) * sizeof(wchar_t));
	::CloseClipboard();

	if (isCut)
	{
		if (isCaretLineImage)
			_pView->execute(SCI_LINEDELETE); // like cutting a line without selection
		else
			_pView->execute(SCI_REPLACESEL, 0, reinterpret_cast<LPARAM>(""));
	}
	return true;
}
