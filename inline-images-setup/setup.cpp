// Setup for the Notepad++ build with inline images.
//
// It replaces notepad++.exe of an installed Notepad++ (x64) with the embedded build. Nothing else is touched:
// the settings (%APPDATA%\Notepad++ or the installation folder), plugins, themes and sessions are kept.
// The original notepad++.exe is saved as notepad++.exe.original; running the setup again offers to restore it.
//
// Options: /restore  restore the original notepad++.exe
//          /dir path  Notepad++ folder (default: the installed one)
//          /quiet     no messages (exit code 0 on success)

#include <windows.h>
#include <shellapi.h>

#include <string>
#include <vector>

namespace
{
	constexpr wchar_t title[] = L"Notepad++ with inline images - Setup";
	constexpr wchar_t exeName[] = L"notepad++.exe";
	constexpr wchar_t backupName[] = L"notepad++.exe.original";
	constexpr int payloadResourceId = 101;

	bool fileExists(const std::wstring& path)
	{
		const DWORD attributes = ::GetFileAttributesW(path.c_str());
		return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
	}

	std::wstring findInstallDir()
	{
		HKEY key = nullptr;
		if (::RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Notepad++", 0, KEY_READ | KEY_WOW64_64KEY, &key) == ERROR_SUCCESS)
		{
			wchar_t value[MAX_PATH * 2]{};
			DWORD size = sizeof(value) - sizeof(wchar_t);
			DWORD type = 0;
			const LSTATUS status = ::RegQueryValueExW(key, nullptr, nullptr, &type, reinterpret_cast<BYTE*>(value), &size);
			::RegCloseKey(key);
			if (status == ERROR_SUCCESS && type == REG_SZ)
			{
				std::wstring dir = value;
				while (!dir.empty() && (dir.back() == L'\\' || dir.back() == L'/'))
					dir.pop_back();
				if (fileExists(dir + L"\\" + exeName))
					return dir;
			}
		}

		wchar_t programFiles[MAX_PATH]{};
		if (::ExpandEnvironmentStringsW(L"%ProgramW6432%\\Notepad++", programFiles, MAX_PATH) && fileExists(std::wstring(programFiles) + L"\\" + exeName))
			return programFiles;
		return {};
	}

	bool isX64Executable(const std::wstring& path)
	{
		HANDLE hFile = ::CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
		if (hFile == INVALID_HANDLE_VALUE)
			return false;

		bool isX64 = false;
		IMAGE_DOS_HEADER dosHeader{};
		DWORD nbRead = 0;
		if (::ReadFile(hFile, &dosHeader, sizeof(dosHeader), &nbRead, nullptr) && nbRead == sizeof(dosHeader) && dosHeader.e_magic == IMAGE_DOS_SIGNATURE &&
			::SetFilePointer(hFile, dosHeader.e_lfanew, nullptr, FILE_BEGIN) != INVALID_SET_FILE_POINTER)
		{
			DWORD signature = 0;
			IMAGE_FILE_HEADER fileHeader{};
			if (::ReadFile(hFile, &signature, sizeof(signature), &nbRead, nullptr) && signature == IMAGE_NT_SIGNATURE &&
				::ReadFile(hFile, &fileHeader, sizeof(fileHeader), &nbRead, nullptr) && nbRead == sizeof(fileHeader))
			{
				isX64 = fileHeader.Machine == IMAGE_FILE_MACHINE_AMD64;
			}
		}
		::CloseHandle(hFile);
		return isX64;
	}

	bool isElevated()
	{
		HANDLE hToken = nullptr;
		if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &hToken))
			return false;

		TOKEN_ELEVATION elevation{};
		DWORD size = 0;
		const bool result = ::GetTokenInformation(hToken, TokenElevation, &elevation, sizeof(elevation), &size) && elevation.TokenIsElevated;
		::CloseHandle(hToken);
		return result;
	}

	bool isWritableDir(const std::wstring& dir)
	{
		const std::wstring testFile = dir + L"\\npp-setup-write-test.tmp";
		HANDLE hFile = ::CreateFileW(testFile.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
		if (hFile == INVALID_HANDLE_VALUE)
			return false;
		::CloseHandle(hFile);
		return true;
	}

	// A running executable can't be opened for writing
	bool isInUse(const std::wstring& path)
	{
		HANDLE hFile = ::CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
		if (hFile == INVALID_HANDLE_VALUE)
			return ::GetLastError() == ERROR_SHARING_VIOLATION;
		::CloseHandle(hFile);
		return false;
	}

	bool writePayload(const std::wstring& path)
	{
		HRSRC hResource = ::FindResourceW(nullptr, MAKEINTRESOURCEW(payloadResourceId), MAKEINTRESOURCEW(10)); // RT_RCDATA
		HGLOBAL hData = hResource ? ::LoadResource(nullptr, hResource) : nullptr;
		const void* data = hData ? ::LockResource(hData) : nullptr;
		const DWORD size = hResource ? ::SizeofResource(nullptr, hResource) : 0;
		if (!data || size == 0)
			return false;

		HANDLE hFile = ::CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (hFile == INVALID_HANDLE_VALUE)
			return false;

		DWORD nbWritten = 0;
		const bool isOK = ::WriteFile(hFile, data, size, &nbWritten, nullptr) && nbWritten == size && ::FlushFileBuffers(hFile);
		::CloseHandle(hFile);
		if (!isOK)
			::DeleteFileW(path.c_str());
		return isOK;
	}

	std::wstring lastErrorText()
	{
		const DWORD error = ::GetLastError();
		wchar_t* text = nullptr;
		::FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, error, 0, reinterpret_cast<wchar_t*>(&text), 0, nullptr);
		std::wstring result = text ? text : L"";
		if (text)
			::LocalFree(text);
		return result + L"(error " + std::to_wstring(error) + L")";
	}

	bool install(const std::wstring& dir, std::wstring& error)
	{
		const std::wstring exePath = dir + L"\\" + exeName;
		const std::wstring backupPath = dir + L"\\" + backupName;
		const std::wstring newPath = dir + L"\\notepad++.exe.new";

		// keep the very first original (installing again doesn't overwrite it)
		if (!fileExists(backupPath) && !::CopyFileW(exePath.c_str(), backupPath.c_str(), TRUE))
		{
			error = L"Cannot save the original notepad++.exe:\n" + lastErrorText();
			return false;
		}

		if (!writePayload(newPath))
		{
			error = L"Cannot write the new notepad++.exe:\n" + lastErrorText();
			return false;
		}

		if (!::MoveFileExW(newPath.c_str(), exePath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
		{
			error = L"Cannot replace notepad++.exe:\n" + lastErrorText();
			::DeleteFileW(newPath.c_str());
			return false;
		}
		return true;
	}

	bool restore(const std::wstring& dir, std::wstring& error)
	{
		const std::wstring exePath = dir + L"\\" + exeName;
		const std::wstring backupPath = dir + L"\\" + backupName;
		if (!fileExists(backupPath))
		{
			error = L"There is no original notepad++.exe to restore in\n" + dir;
			return false;
		}

		if (!::MoveFileExW(backupPath.c_str(), exePath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
		{
			error = L"Cannot restore notepad++.exe:\n" + lastErrorText();
			return false;
		}
		return true;
	}

	std::wstring quoted(const std::wstring& text)
	{
		return L"\"" + text + L"\"";
	}
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
	int argc = 0;
	wchar_t** argv = ::CommandLineToArgvW(::GetCommandLineW(), &argc);
	bool isQuiet = false;
	bool isRestore = false;
	bool isConfirmed = false; // already asked, before the elevation
	std::wstring dir;
	for (int i = 1; argv && i < argc; ++i)
	{
		const std::wstring arg = argv[i];
		if (_wcsicmp(arg.c_str(), L"/quiet") == 0)
			isQuiet = true;
		else if (_wcsicmp(arg.c_str(), L"/restore") == 0)
			isRestore = true;
		else if (_wcsicmp(arg.c_str(), L"/confirmed") == 0)
			isConfirmed = true;
		else if (_wcsicmp(arg.c_str(), L"/dir") == 0 && i + 1 < argc)
			dir = argv[++i];
	}
	if (argv)
		::LocalFree(argv);

	auto message = [isQuiet](const std::wstring& text, UINT type) {
		return isQuiet ? IDOK : ::MessageBoxW(nullptr, text.c_str(), title, type | MB_SETFOREGROUND);
	};

	if (dir.empty())
		dir = findInstallDir();
	if (dir.empty() || !fileExists(dir + L"\\" + exeName))
	{
		message(L"No installed Notepad++ was found.\n\nInstall Notepad++ (64-bit) first, then run this setup again.", MB_ICONERROR);
		return 2;
	}

	const std::wstring exePath = dir + L"\\" + exeName;
	if (!isX64Executable(exePath))
	{
		message(L"The installed Notepad++ is not the 64-bit version:\n" + exePath + L"\n\nThis setup only contains the 64-bit build.", MB_ICONERROR);
		return 3;
	}

	if (!isConfirmed && !isQuiet)
	{
		const bool isInstalled = fileExists(dir + L"\\" + backupName);
		if (isInstalled)
		{
			const int answer = message(L"Notepad++ in\n" + dir + L"\nalready has the build with inline images.\n\n"
				L"Yes: install this build again (update)\n"
				L"No: restore your original Notepad++\n"
				L"Cancel: do nothing", MB_YESNOCANCEL | MB_ICONQUESTION);
			if (answer == IDCANCEL)
				return 1;
			isRestore = (answer == IDNO);
		}
		else if (isRestore)
		{
			message(L"There is no original notepad++.exe to restore in\n" + dir, MB_ICONINFORMATION);
			return 1;
		}
		else
		{
			const int answer = message(L"This replaces notepad++.exe in\n" + dir + L"\nwith the build with inline images (paste, copy and show images).\n\n"
				L"Your settings, plugins, themes and session are kept.\n"
				L"The current notepad++.exe is saved as notepad++.exe.original: run this setup again to restore it.\n\n"
				L"Continue?", MB_OKCANCEL | MB_ICONQUESTION);
			if (answer != IDOK)
				return 1;
		}
	}

	// Program Files needs administrator rights
	if (!isWritableDir(dir) && !isElevated())
	{
		wchar_t self[MAX_PATH]{};
		::GetModuleFileNameW(nullptr, self, MAX_PATH);
		std::wstring parameters = L"/confirmed /dir " + quoted(dir);
		if (isRestore)
			parameters += L" /restore";
		if (isQuiet)
			parameters += L" /quiet";

		SHELLEXECUTEINFOW info{};
		info.cbSize = sizeof(info);
		info.fMask = SEE_MASK_NOCLOSEPROCESS;
		info.lpVerb = L"runas";
		info.lpFile = self;
		info.lpParameters = parameters.c_str();
		info.nShow = SW_SHOWNORMAL;
		if (!::ShellExecuteExW(&info))
			return 4; // elevation refused

		DWORD exitCode = 4;
		if (info.hProcess)
		{
			::WaitForSingleObject(info.hProcess, INFINITE);
			::GetExitCodeProcess(info.hProcess, &exitCode);
			::CloseHandle(info.hProcess);
		}
		return static_cast<int>(exitCode);
	}

	while (isInUse(exePath))
	{
		if (message(L"Notepad++ is running.\n\nClose all its windows, then click Retry.", MB_RETRYCANCEL | MB_ICONWARNING) != IDRETRY || isQuiet)
			return 5;
	}

	std::wstring error;
	if (isRestore)
	{
		if (!restore(dir, error))
		{
			message(error, MB_ICONERROR);
			return 6;
		}
		message(L"Your original Notepad++ is restored.", MB_ICONINFORMATION);
		return 0;
	}

	if (!install(dir, error))
	{
		message(error, MB_ICONERROR);
		return 6;
	}
	message(L"Done. Start Notepad++ as usual: the inline images are in Settings > Preferences > Editing 2.\n\n"
		L"Note: if the Notepad++ auto-updater installs an official version later, it replaces this build.", MB_ICONINFORMATION);
	return 0;
}
