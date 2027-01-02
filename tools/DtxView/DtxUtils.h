#ifndef __DTXVIEW_DTXUTILS_H__
#define __DTXVIEW_DTXUTILS_H__

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <string>

namespace dtxu
{
	inline std::wstring Utf8ToWide(const std::string& utf8)
	{
		if (utf8.empty())
			return std::wstring();
		const int needed = ::MultiByteToWideChar(CP_UTF8, 0, utf8.data(), (int)utf8.size(), nullptr, 0);
		if (needed <= 0)
		{
			// Fallback to ACP if input came from legacy local codepage
			const int acpNeeded = ::MultiByteToWideChar(CP_ACP, 0, utf8.data(), (int)utf8.size(), nullptr, 0);
			if (acpNeeded <= 0)
				return std::wstring();
			std::wstring out((size_t)acpNeeded, L'\0');
			::MultiByteToWideChar(CP_ACP, 0, utf8.data(), (int)utf8.size(), &out[0], acpNeeded);
			return out;
		}
		std::wstring out((size_t)needed, L'\0');
		::MultiByteToWideChar(CP_UTF8, 0, utf8.data(), (int)utf8.size(), &out[0], needed);
		return out;
	}

	inline std::string WideToUtf8(const std::wstring& wide)
	{
		if (wide.empty())
			return std::string();
		const int needed = ::WideCharToMultiByte(CP_UTF8, 0, wide.data(), (int)wide.size(), nullptr, 0, nullptr, nullptr);
		if (needed <= 0)
			return std::string();
		std::string out((size_t)needed, '\0');
		::WideCharToMultiByte(CP_UTF8, 0, wide.data(), (int)wide.size(), &out[0], needed, nullptr, nullptr);
		return out;
	}

	inline std::string NormalizePathSlash(std::string path)
	{
		for (size_t i = 0; i < path.size(); ++i)
		{
			if (path[i] == '/')
				path[i] = '\\';
		}
		while (path.size() > 3 && path.back() == '\\')
			path.pop_back();
		return path;
	}

	inline std::string ExtractFileName(const std::string& path)
	{
		const size_t pos = path.find_last_of("\\/");
		return (pos == std::string::npos) ? path : path.substr(pos + 1);
	}

	inline std::string ExtractDirectory(const std::string& path)
	{
		const size_t pos = path.find_last_of("\\/");
		if (pos == std::string::npos)
			return std::string();
		if (pos == 2 && path.size() >= 3 && path[1] == ':')
			return path.substr(0, 3);
		return path.substr(0, pos);
	}

	inline std::string ExtractFileStem(const std::string& path)
	{
		std::string name = ExtractFileName(path);
		const size_t dot = name.find_last_of('.');
		return (dot == std::string::npos) ? name : name.substr(0, dot);
	}

	inline std::string GetFileExtensionLower(const std::string& path)
	{
		const std::string name = ExtractFileName(path);
		const size_t dot = name.find_last_of('.');
		if (dot == std::string::npos)
			return std::string();
		std::string ext = name.substr(dot);
		for (size_t i = 0; i < ext.size(); ++i)
			ext[i] = (char)std::tolower((unsigned char)ext[i]);
		return ext;
	}

	inline std::string FormatBytes(uint64_t bytes)
	{
		char buf[64];
		if (bytes < 1024ULL)
			std::snprintf(buf, sizeof(buf), "%llu B", (unsigned long long)bytes);
		else if (bytes < 1024ULL * 1024ULL)
			std::snprintf(buf, sizeof(buf), "%.1f KB", (double)bytes / 1024.0);
		else if (bytes < 1024ULL * 1024ULL * 1024ULL)
			std::snprintf(buf, sizeof(buf), "%.2f MB", (double)bytes / (1024.0 * 1024.0));
		else
			std::snprintf(buf, sizeof(buf), "%.2f GB", (double)bytes / (1024.0 * 1024.0 * 1024.0));
		return std::string(buf);
	}

	inline bool NaturalLessInsensitive(const std::string& a, const std::string& b)
	{
		size_t ia = 0;
		size_t ib = 0;
		while (ia < a.size() && ib < b.size())
		{
			const unsigned char ca = (unsigned char)a[ia];
			const unsigned char cb = (unsigned char)b[ib];
			if (std::isdigit(ca) && std::isdigit(cb))
			{
				size_t za = ia;
				while (za < a.size() && a[za] == '0') ++za;
				size_t zb = ib;
				while (zb < b.size() && b[zb] == '0') ++zb;

				size_t ea = za;
				while (ea < a.size() && std::isdigit((unsigned char)a[ea])) ++ea;
				size_t eb = zb;
				while (eb < b.size() && std::isdigit((unsigned char)b[eb])) ++eb;

				const size_t la = ea - za;
				const size_t lb = eb - zb;
				if (la != lb)
					return la < lb;

				for (size_t k = 0; k < la; ++k)
				{
					if (a[za + k] != b[zb + k])
						return a[za + k] < b[zb + k];
				}
				const size_t totalA = ea - ia;
				const size_t totalB = eb - ib;
				if (totalA != totalB)
					return totalA < totalB;

				ia = ea;
				ib = eb;
			}
			else
			{
				const int la = std::tolower(ca);
				const int lb = std::tolower(cb);
				if (la != lb)
					return la < lb;
				++ia;
				++ib;
			}
		}
		return a.size() < b.size();
	}

	inline bool IsDirectoryW(const std::wstring& path)
	{
		if (path.empty())
			return false;
		const DWORD attr = ::GetFileAttributesW(path.c_str());
		return (attr != INVALID_FILE_ATTRIBUTES) && ((attr & FILE_ATTRIBUTE_DIRECTORY) != 0);
	}

	inline bool FileExistsW(const std::wstring& path)
	{
		if (path.empty())
			return false;
		const DWORD attr = ::GetFileAttributesW(path.c_str());
		return (attr != INVALID_FILE_ATTRIBUTES) && ((attr & FILE_ATTRIBUTE_DIRECTORY) == 0);
	}

	inline bool EnsureDirectoryTreeW(const std::wstring& dir)
	{
		if (dir.empty())
			return false;
		if (IsDirectoryW(dir))
			return true;
		const size_t slash = dir.find_last_of(L"\\/");
		if (slash != std::wstring::npos && slash > 2)
			EnsureDirectoryTreeW(dir.substr(0, slash));
		if (::CreateDirectoryW(dir.c_str(), nullptr))
			return true;
		return IsDirectoryW(dir);
	}

	inline std::string GetSettingsDirUtf8()
	{
		wchar_t buf[MAX_PATH] = {};
		const DWORD len = ::GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH);
		std::wstring dir;
		if (len > 0 && len < MAX_PATH)
		{
			dir = std::wstring(buf) + L"\\LithTech\\DtxView";
		}
		else
		{
			::GetModuleFileNameW(nullptr, buf, MAX_PATH);
			std::wstring exePath(buf);
			const size_t pos = exePath.find_last_of(L"\\/");
			dir = (pos != std::wstring::npos) ? exePath.substr(0, pos) : L".";
		}
		EnsureDirectoryTreeW(dir);
		return WideToUtf8(dir);
	}
} // namespace dtxu

#endif // __DTXVIEW_DTXUTILS_H__
