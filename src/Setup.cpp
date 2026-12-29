#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <objbase.h>
#include <setupapi.h>
#include <aclapi.h>
#include <cstring>

enum {
    RES_CAB_PACKAGE   = 201,

    IDC_CHK_STARTMENU = 301,
    IDC_CHK_CACHE     = 302,
    IDC_PROGRESS      = 305,
    IDC_LBL_STATUS    = 306,
    IDC_BTN_INSTALL   = 307,
    IDC_BTN_CANCEL    = 308
};

static const wchar_t* kInstallDir      = L"C:\\Program Files\\DxO DNG Codec";
static const wchar_t* kDllPath         = L"C:\\Program Files\\DxO DNG Codec\\DxODNGCodec.dll";
static const wchar_t* kUninstPath      = L"C:\\Program Files\\DxO DNG Codec\\Uninstall.exe";
static const wchar_t* kCabTempPath     = L"C:\\Program Files\\DxO DNG Codec\\DxODNGCodec.cab";
static const wchar_t* kLegacySys32Dll  = L"C:\\Windows\\System32\\DxODNGCodec.dll";

static const wchar_t* kDecoderCLSIDStr  = L"{B8E7A1F2-4D3C-4E9B-8A1F-6C2D9E4B7A01}";
static const wchar_t* kThumbCLSIDStr    = L"{B8E7A1F2-4D3C-4E9B-8A1F-6C2D9E4B7A03}";
static const wchar_t* kJpegContainerStr = L"{19E4A5AA-5662-4FC5-A0C0-1758028E1057}";
static const wchar_t* kPhotoThumbCLSID  = L"{C7657C4A-9F68-40fa-A4DF-96BC08EB3551}";

static HWND  g_hChkStartMenu = nullptr;
static HWND  g_hChkCache     = nullptr;
static HWND  g_hProgress     = nullptr;
static HWND  g_hStatus       = nullptr;
static HWND  g_hBtnInstall   = nullptr;
static HWND  g_hBtnCancel    = nullptr;

static HFONT g_hFontNormal   = nullptr;
static HFONT g_hFontBold     = nullptr;
static HFONT g_hFontHeader   = nullptr;
static HICON g_hBannerIcon   = nullptr;
static bool  g_installed     = false;

static LONG SetRegString(HKEY root, const wchar_t* subKey, const wchar_t* name, const wchar_t* value) {
    HKEY hKey = nullptr;
    LONG res = RegCreateKeyExW(root, subKey, 0, nullptr, REG_OPTION_NON_VOLATILE, KEY_WRITE, nullptr, &hKey, nullptr);
    if (res != ERROR_SUCCESS) return res;
    res = RegSetValueExW(hKey, name, 0, REG_SZ,
                         reinterpret_cast<const BYTE*>(value),
                         static_cast<DWORD>((wcslen(value) + 1) * sizeof(wchar_t)));
    RegCloseKey(hKey);
    return res;
}

static LONG SetRegDword(HKEY root, const wchar_t* subKey, const wchar_t* name, DWORD value) {
    HKEY hKey = nullptr;
    LONG res = RegCreateKeyExW(root, subKey, 0, nullptr, REG_OPTION_NON_VOLATILE, KEY_WRITE, nullptr, &hKey, nullptr);
    if (res != ERROR_SUCCESS) return res;
    res = RegSetValueExW(hKey, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value));
    RegCloseKey(hKey);
    return res;
}

static LONG SetRegBinary(HKEY root, const wchar_t* subKey, const wchar_t* name, const BYTE* data, DWORD size) {
    HKEY hKey = nullptr;
    LONG res = RegCreateKeyExW(root, subKey, 0, nullptr, REG_OPTION_NON_VOLATILE, KEY_WRITE, nullptr, &hKey, nullptr);
    if (res != ERROR_SUCCESS) return res;
    res = RegSetValueExW(hKey, name, 0, REG_BINARY, data, size);
    RegCloseKey(hKey);
    return res;
}

static void SafeRetireOrDeleteFile(const wchar_t* path) {
    if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES)
        return;
    SetFileAttributesW(path, FILE_ATTRIBUTE_NORMAL);
    if (!DeleteFileW(path)) {
        wchar_t retired[MAX_PATH] = {};
        wsprintfW(retired, L"%s.%u.old", path, static_cast<unsigned>(GetTickCount()));
        if (MoveFileExW(path, retired, MOVEFILE_REPLACE_EXISTING)) {
            MoveFileExW(retired, nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
        } else {
            MoveFileExW(path, nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
        }
    }
}

static void GrantAppContainerReadExecute(const wchar_t* targetPath) {
    // Native Win32 ACL update for ALL APPLICATION PACKAGES (S-1-15-2-1)
    SID_IDENTIFIER_AUTHORITY appPkgAuth = { { 0, 0, 0, 0, 0, 15 } };
    PSID pAppPkgSid = nullptr;
    if (!AllocateAndInitializeSid(&appPkgAuth, 2, 2, 1, 0, 0, 0, 0, 0, 0, &pAppPkgSid))
        return;

    PACL pOldDacl = nullptr;
    PSECURITY_DESCRIPTOR pSD = nullptr;
    wchar_t mutablePath[MAX_PATH] = {};
    wcsncpy_s(mutablePath, targetPath, _TRUNCATE);

    if (GetNamedSecurityInfoW(mutablePath, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
                              nullptr, nullptr, &pOldDacl, nullptr, &pSD) == ERROR_SUCCESS) {
        EXPLICIT_ACCESS_W ea = {};
        ea.grfAccessPermissions = GENERIC_READ | GENERIC_EXECUTE;
        ea.grfAccessMode = GRANT_ACCESS;
        ea.grfInheritance = SUB_CONTAINERS_AND_OBJECTS_INHERIT;
        ea.Trustee.TrusteeForm = TRUSTEE_IS_SID;
        ea.Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP;
        ea.Trustee.ptstrName = static_cast<LPWSTR>(pAppPkgSid);

        PACL pNewDacl = nullptr;
        if (SetEntriesInAclW(1, &ea, pOldDacl, &pNewDacl) == ERROR_SUCCESS && pNewDacl) {
            SetNamedSecurityInfoW(mutablePath, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
                                  nullptr, nullptr, pNewDacl, nullptr);
            LocalFree(pNewDacl);
        }
        if (pSD) LocalFree(pSD);
    }
    FreeSid(pAppPkgSid);
}

static void RegisterCodecInRegistry(const wchar_t* dllPath) {
    const wchar_t* clsidKey  = L"CLSID\\{B8E7A1F2-4D3C-4E9B-8A1F-6C2D9E4B7A01}";
    const wchar_t* inprocKey = L"CLSID\\{B8E7A1F2-4D3C-4E9B-8A1F-6C2D9E4B7A01}\\InprocServer32";

    SetRegString(HKEY_CLASSES_ROOT, clsidKey, nullptr, L"DxO DNG WIC Decoder");
    SetRegDword(HKEY_CLASSES_ROOT, clsidKey, L"ArbitrationPriority", 0);
    SetRegString(HKEY_CLASSES_ROOT, clsidKey, L"Author", L"DxO DNG Codec");
    SetRegString(HKEY_CLASSES_ROOT, clsidKey, L"ColorManagementVersion", L"1.0.0.0");
    SetRegString(HKEY_CLASSES_ROOT, clsidKey, L"Description", L"WIC Decoder for DxO DNG 1.7 embedded previews");
    SetRegString(HKEY_CLASSES_ROOT, clsidKey, L"FriendlyName", L"DxO DNG Decoder");
    SetRegString(HKEY_CLASSES_ROOT, clsidKey, L"Version", L"1.3.0.0");
    SetRegString(HKEY_CLASSES_ROOT, clsidKey, L"SpecVersion", L"1.0.0.0");
    SetRegString(HKEY_CLASSES_ROOT, clsidKey, L"Vendor", L"{B8E7A1F2-4D3C-4E9B-8A1F-6C2D9E4B7A00}");
    SetRegString(HKEY_CLASSES_ROOT, clsidKey, L"ContainerFormat", kJpegContainerStr);
    SetRegString(HKEY_CLASSES_ROOT, clsidKey, L"FileExtensions", L".dng,.DNG");
    SetRegString(HKEY_CLASSES_ROOT, clsidKey, L"MimeTypes", L"image/x-adobe-dng,image/dng,image/DNG");
    SetRegDword(HKEY_CLASSES_ROOT, clsidKey, L"SupportAnimation", 0);
    SetRegDword(HKEY_CLASSES_ROOT, clsidKey, L"SupportChromaKey", 0);
    SetRegDword(HKEY_CLASSES_ROOT, clsidKey, L"SupportLossless", 0);
    SetRegDword(HKEY_CLASSES_ROOT, clsidKey, L"SupportMultiframe", 0);

    SetRegString(HKEY_CLASSES_ROOT, inprocKey, nullptr, dllPath);
    SetRegString(HKEY_CLASSES_ROOT, inprocKey, L"ThreadingModel", L"Both");

    SetRegString(HKEY_CLASSES_ROOT, L"CLSID\\{B8E7A1F2-4D3C-4E9B-8A1F-6C2D9E4B7A01}\\Formats\\{6FDDC324-4E03-4BFE-B185-3D77768DC90D}", nullptr, L"");
    SetRegString(HKEY_CLASSES_ROOT, L"CLSID\\{B8E7A1F2-4D3C-4E9B-8A1F-6C2D9E4B7A01}\\Formats\\{6FDDC324-4E03-4BFE-B185-3D77768DC90F}", nullptr, L"");

    const wchar_t* pat0 = L"CLSID\\{B8E7A1F2-4D3C-4E9B-8A1F-6C2D9E4B7A01}\\Patterns\\0";
    const BYTE p0Pat[] = { 'I', 'I', 0x2A, 0x00 };
    const BYTE p0Mask[] = { 0xFF, 0xFF, 0xFF, 0xFF };
    SetRegDword(HKEY_CLASSES_ROOT, pat0, L"Position", 0);
    SetRegDword(HKEY_CLASSES_ROOT, pat0, L"Length", 4);
    SetRegBinary(HKEY_CLASSES_ROOT, pat0, L"Pattern", p0Pat, sizeof(p0Pat));
    SetRegBinary(HKEY_CLASSES_ROOT, pat0, L"Mask", p0Mask, sizeof(p0Mask));

    const wchar_t* pat1 = L"CLSID\\{B8E7A1F2-4D3C-4E9B-8A1F-6C2D9E4B7A01}\\Patterns\\1";
    const BYTE p1Pat[] = { 'M', 'M', 0x00, 0x2A };
    const BYTE p1Mask[] = { 0xFF, 0xFF, 0xFF, 0xFF };
    SetRegDword(HKEY_CLASSES_ROOT, pat1, L"Position", 0);
    SetRegDword(HKEY_CLASSES_ROOT, pat1, L"Length", 4);
    SetRegBinary(HKEY_CLASSES_ROOT, pat1, L"Pattern", p1Pat, sizeof(p1Pat));
    SetRegBinary(HKEY_CLASSES_ROOT, pat1, L"Mask", p1Mask, sizeof(p1Mask));

    const wchar_t* catKey = L"CLSID\\{7ED96837-96F0-4812-B211-F13C24117ED3}\\Instance\\{B8E7A1F2-4D3C-4E9B-8A1F-6C2D9E4B7A01}";
    SetRegString(HKEY_CLASSES_ROOT, catKey, L"CLSID", kDecoderCLSIDStr);
    SetRegString(HKEY_CLASSES_ROOT, catKey, L"FriendlyName", L"DxO DNG Decoder");

    SetRegString(HKEY_CLASSES_ROOT, L"CLSID\\{B8E7A1F2-4D3C-4E9B-8A1F-6C2D9E4B7A03}", nullptr, L"DxO DNG Thumbnail Provider");
    SetRegString(HKEY_CLASSES_ROOT, L"CLSID\\{B8E7A1F2-4D3C-4E9B-8A1F-6C2D9E4B7A03}\\InprocServer32", nullptr, dllPath);
    SetRegString(HKEY_CLASSES_ROOT, L"CLSID\\{B8E7A1F2-4D3C-4E9B-8A1F-6C2D9E4B7A03}\\InprocServer32", L"ThreadingModel", L"Both");

    SetRegString(HKEY_LOCAL_MACHINE,
                 L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Shell Extensions\\Approved",
                 kThumbCLSIDStr,
                 L"DxO DNG Thumbnail Provider");

    SetRegString(HKEY_CLASSES_ROOT, L".dng", L"PerceivedType", L"image");
    SetRegString(HKEY_CLASSES_ROOT, L".dng", L"Content Type", L"image/x-adobe-dng");
    SetRegString(HKEY_CLASSES_ROOT, L".dng\\ShellEx\\{E357FCCD-A995-4576-B01F-234630154E96}", nullptr, kThumbCLSIDStr);
    SetRegString(HKEY_CLASSES_ROOT, L"SystemFileAssociations\\.dng\\ShellEx\\{E357FCCD-A995-4576-B01F-234630154E96}", nullptr, kThumbCLSIDStr);
}

static void UnregisterCodecFromRegistry() {
    RegDeleteTreeW(HKEY_CLASSES_ROOT, L"CLSID\\{7ED96837-96F0-4812-B211-F13C24117ED3}\\Instance\\{B8E7A1F2-4D3C-4E9B-8A1F-6C2D9E4B7A01}");
    RegDeleteTreeW(HKEY_CLASSES_ROOT, L"CLSID\\{B8E7A1F2-4D3C-4E9B-8A1F-6C2D9E4B7A01}");
    RegDeleteTreeW(HKEY_CLASSES_ROOT, L"CLSID\\{B8E7A1F2-4D3C-4E9B-8A1F-6C2D9E4B7A03}");
    RegDeleteTreeW(HKEY_CLASSES_ROOT, L"DxODNGViewer.AssocFile.DNG");
    RegDeleteTreeW(HKEY_CLASSES_ROOT, L"Applications\\DxODNGViewer.exe");
    RegDeleteTreeW(HKEY_CLASSES_ROOT, L"SystemFileAssociations\\.dng\\ShellEx\\{E357FCCD-A995-4576-B01F-234630154E96}");

    SetRegString(HKEY_CLASSES_ROOT, L".dng\\ShellEx\\{E357FCCD-A995-4576-B01F-234630154E96}", nullptr, kPhotoThumbCLSID);

    HKEY hApproved = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Shell Extensions\\Approved",
                      0, KEY_SET_VALUE, &hApproved) == ERROR_SUCCESS) {
        RegDeleteValueW(hApproved, kThumbCLSIDStr);
        RegCloseKey(hApproved);
    }

    RegDeleteTreeW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\DxODNGCodec");
}

static UINT WINAPI CabExtractCallback(PVOID Context, UINT Notification, UINT_PTR Param1, UINT_PTR) {
    if (Notification == SPFILENOTIFY_FILEINCABINET) {
        FILE_IN_CABINET_INFO_W* info = reinterpret_cast<FILE_IN_CABINET_INFO_W*>(Param1);
        const wchar_t* destDir = static_cast<const wchar_t*>(Context);
        wsprintfW(info->FullTargetName, L"%s\\%s", destDir, info->NameInCabinet);
        SafeRetireOrDeleteFile(info->FullTargetName);
        return FILEOP_DOIT;
    }
    if (Notification == SPFILENOTIFY_FILEEXTRACTED) {
        const FILEPATHS_W* fp = reinterpret_cast<const FILEPATHS_W*>(Param1);
        return fp->Win32Error;
    }
    return NO_ERROR;
}

static bool UnpackEmbeddedCabinet(const wchar_t* destDir, wchar_t* errMsg, size_t errCap) {
    HMODULE hMod = GetModuleHandleW(nullptr);
    HRSRC hRes = FindResourceW(hMod, MAKEINTRESOURCEW(RES_CAB_PACKAGE), RT_RCDATA);
    if (!hRes) {
        wcsncpy_s(errMsg, errCap, L"Setup package resource not found.", _TRUNCATE);
        return false;
    }
    HGLOBAL hData = LoadResource(hMod, hRes);
    DWORD size = SizeofResource(hMod, hRes);
    const void* ptr = LockResource(hData);
    if (!ptr || size == 0) {
        wcsncpy_s(errMsg, errCap, L"Setup package resource is empty.", _TRUNCATE);
        return false;
    }

    HANDLE hFile = CreateFileW(kCabTempPath, GENERIC_WRITE, 0, nullptr,
                               CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        wsprintfW(errMsg, L"Unable to write package file (error %lu).", GetLastError());
        return false;
    }
    DWORD written = 0;
    BOOL ok = WriteFile(hFile, ptr, size, &written, nullptr);
    CloseHandle(hFile);
    if (!ok || written != size) {
        DeleteFileW(kCabTempPath);
        wcsncpy_s(errMsg, errCap, L"Error writing temporary cabinet file.", _TRUNCATE);
        return false;
    }

    BOOL cabOk = SetupIterateCabinetW(kCabTempPath, 0, CabExtractCallback, const_cast<wchar_t*>(destDir));
    DWORD cabErr = GetLastError();
    DeleteFileW(kCabTempPath);

    if (!cabOk) {
        wsprintfW(errMsg, L"Failed to extract codec cabinet (error %lu).", cabErr);
        return false;
    }
    return true;
}

static bool CreateShortcutFile(const wchar_t* lnkPath,
                               const wchar_t* targetExe,
                               const wchar_t* workDir,
                               const wchar_t* description,
                               const wchar_t* iconPath) {
    IShellLinkW* psl = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_IShellLinkW, reinterpret_cast<void**>(&psl));
    if (FAILED(hr) || !psl) return false;

    psl->SetPath(targetExe);
    psl->SetArguments(L"--uninstall");
    psl->SetWorkingDirectory(workDir);
    psl->SetDescription(description);
    psl->SetIconLocation(iconPath, 0);

    IPersistFile* ppf = nullptr;
    hr = psl->QueryInterface(IID_IPersistFile, reinterpret_cast<void**>(&ppf));
    if (SUCCEEDED(hr) && ppf) {
        hr = ppf->Save(lnkPath, TRUE);
        ppf->Release();
    }
    psl->Release();
    return SUCCEEDED(hr);
}

static void RemoveDirectoryFiles(const wchar_t* dirPath) {
    if (GetFileAttributesW(dirPath) == INVALID_FILE_ATTRIBUTES)
        return;
    wchar_t pat[MAX_PATH] = {};
    wsprintfW(pat, L"%s\\*", dirPath);
    WIN32_FIND_DATAW fd = {};
    HANDLE h = FindFirstFileW(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(fd.cFileName, L".") != 0 && wcscmp(fd.cFileName, L"..") != 0) {
                wchar_t child[MAX_PATH] = {};
                wsprintfW(child, L"%s\\%s", dirPath, fd.cFileName);
                DeleteFileW(child);
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(dirPath);
}

static int RunUninstallerMode(bool silent) {
    if (!silent) {
        int ans = MessageBoxW(
            nullptr,
            L"Do you want to uninstall DxO DNG Codec and remove all of its components from your computer?",
            L"Uninstall DxO DNG Codec",
            MB_YESNO | MB_ICONQUESTION
        );
        if (ans != IDYES)
            return 0;
    }

    UnregisterCodecFromRegistry();

    wchar_t path[MAX_PATH] = {};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_COMMON_PROGRAMS, nullptr, 0, path))) {
        wchar_t folder[MAX_PATH] = {};
        wsprintfW(folder, L"%s\\DxO DNG Codec", path);
        RemoveDirectoryFiles(folder);
    }
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, path))) {
        wchar_t cacheDir[MAX_PATH] = {};
        wsprintfW(cacheDir, L"%s\\DxO_DNG_Codec\\cache", path);
        RemoveDirectoryFiles(cacheDir);
        wchar_t rootCacheDir[MAX_PATH] = {};
        wsprintfW(rootCacheDir, L"%s\\DxO_DNG_Codec", path);
        RemoveDirectoryW(rootCacheDir);
    }

    SafeRetireOrDeleteFile(kDllPath);
    SafeRetireOrDeleteFile(kLegacySys32Dll);

    wchar_t selfPath[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, selfPath, MAX_PATH);
    MoveFileExW(selfPath, nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
    MoveFileExW(kInstallDir, nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);

    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);

    if (!silent) {
        MessageBoxW(
            nullptr,
            L"DxO DNG Codec has been uninstalled successfully.",
            L"Uninstall DxO DNG Codec",
            MB_OK | MB_ICONINFORMATION
        );
    }
    return 0;
}

static void SetStatus(HWND hwnd, int pct, const wchar_t* text) {
    if (g_hProgress) SendMessageW(g_hProgress, PBM_SETPOS, pct, 0);
    if (g_hStatus) SetWindowTextW(g_hStatus, text);
    if (hwnd) UpdateWindow(hwnd);
}

static bool PerformInstallation(HWND hwnd, bool optStartMenu, bool optClearCache, wchar_t* errMsg, size_t errCap) {
    SetStatus(hwnd, 15, L"Preparing destination directory...");
    SafeRetireOrDeleteFile(kLegacySys32Dll);

    CreateDirectoryW(kInstallDir, nullptr);
    if (GetFileAttributesW(kInstallDir) == INVALID_FILE_ATTRIBUTES) {
        wcsncpy_s(errMsg, errCap, L"Unable to create directory in C:\\Program Files. Please run as Administrator.", _TRUNCATE);
        return false;
    }

    SetStatus(hwnd, 45, L"Unpacking codec files...");
    if (!UnpackEmbeddedCabinet(kInstallDir, errMsg, errCap))
        return false;

    wchar_t selfPath[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, selfPath, MAX_PATH);
    if (lstrcmpiW(selfPath, kUninstPath) != 0) {
        SafeRetireOrDeleteFile(kUninstPath);
        CopyFileW(selfPath, kUninstPath, FALSE);
    }

    SetStatus(hwnd, 70, L"Registering WIC Decoder & Explorer Thumbnail Provider...");
    GrantAppContainerReadExecute(kInstallDir);
    GrantAppContainerReadExecute(kDllPath);
    RegisterCodecInRegistry(kDllPath);

    SetStatus(hwnd, 85, L"Registering application in Windows...");
    const wchar_t* uninstRegKey = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\DxODNGCodec";
    wchar_t uninstallCmd[MAX_PATH] = {};
    wchar_t quietCmd[MAX_PATH]     = {};
    wchar_t dispIcon[MAX_PATH]     = {};
    wsprintfW(uninstallCmd, L"\"%s\" --uninstall", kUninstPath);
    wsprintfW(quietCmd,     L"\"%s\" --uninstall /S", kUninstPath);
    wsprintfW(dispIcon,     L"%s,0", kUninstPath);

    SetRegString(HKEY_LOCAL_MACHINE, uninstRegKey, L"DisplayName", L"DxO DNG Codec");
    SetRegString(HKEY_LOCAL_MACHINE, uninstRegKey, L"DisplayVersion", L"1.3.0");
    SetRegString(HKEY_LOCAL_MACHINE, uninstRegKey, L"Publisher", L"DxO DNG Codec");
    SetRegString(HKEY_LOCAL_MACHINE, uninstRegKey, L"InstallLocation", kInstallDir);
    SetRegString(HKEY_LOCAL_MACHINE, uninstRegKey, L"DisplayIcon", dispIcon);
    SetRegString(HKEY_LOCAL_MACHINE, uninstRegKey, L"UninstallString", uninstallCmd);
    SetRegString(HKEY_LOCAL_MACHINE, uninstRegKey, L"QuietUninstallString", quietCmd);
    SetRegDword(HKEY_LOCAL_MACHINE, uninstRegKey, L"NoModify", 1);
    SetRegDword(HKEY_LOCAL_MACHINE, uninstRegKey, L"NoRepair", 1);
    SetRegDword(HKEY_LOCAL_MACHINE, uninstRegKey, L"EstimatedSize", 120);

    if (optStartMenu) {
        SetStatus(hwnd, 92, L"Creating Start Menu shortcut...");
        wchar_t commonProgs[MAX_PATH] = {};
        if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_COMMON_PROGRAMS, nullptr, 0, commonProgs))) {
            wchar_t folder[MAX_PATH] = {};
            wchar_t lnk[MAX_PATH]    = {};
            wsprintfW(folder, L"%s\\DxO DNG Codec", commonProgs);
            CreateDirectoryW(folder, nullptr);
            wsprintfW(lnk, L"%s\\Uninstall DxO DNG Codec.lnk", folder);
            CreateShortcutFile(lnk, kUninstPath, kInstallDir, L"Uninstall DxO DNG Codec", kUninstPath);
        }
    }

    SetStatus(hwnd, 96, L"Refreshing Windows Explorer thumbnails...");
    if (optClearCache) {
        wchar_t localApp[MAX_PATH] = {};
        if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, localApp))) {
            wchar_t pattern[MAX_PATH] = {};
            wchar_t dir[MAX_PATH]     = {};
            wsprintfW(dir, L"%s\\Microsoft\\Windows\\Explorer", localApp);
            wsprintfW(pattern, L"%s\\thumbcache_*.db", dir);
            WIN32_FIND_DATAW fd = {};
            HANDLE hFind = FindFirstFileW(pattern, &fd);
            if (hFind != INVALID_HANDLE_VALUE) {
                do {
                    wchar_t f[MAX_PATH] = {};
                    wsprintfW(f, L"%s\\%s", dir, fd.cFileName);
                    DeleteFileW(f);
                } while (FindNextFileW(hFind, &fd));
                FindClose(hFind);
            }
        }
    }

    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    SetStatus(hwnd, 100, L"Installation completed successfully!");
    return true;
}

static LRESULT CALLBACK SetupWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_CREATE: {
        auto mkCtrl = [&](const wchar_t* cls, const wchar_t* txt, DWORD style, int x, int y, int w, int h, int id, HFONT font) {
            HWND hc = CreateWindowExW(0, cls, txt, WS_CHILD | WS_VISIBLE | style,
                                      x, y, w, h, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                      GetModuleHandleW(nullptr), nullptr);
            SendMessageW(hc, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
            return hc;
        };

        mkCtrl(L"STATIC", L"Destination:  C:\\Program Files\\DxO DNG Codec",
               SS_LEFT, 24, 94, 450, 20, 0, g_hFontBold);

        g_hChkStartMenu = mkCtrl(L"BUTTON", L"Create Start Menu shortcut",
                                 BS_AUTOCHECKBOX | WS_TABSTOP, 24, 128, 440, 22, IDC_CHK_STARTMENU, g_hFontNormal);
        g_hChkCache     = mkCtrl(L"BUTTON", L"Refresh Windows Explorer thumbnail cache",
                                 BS_AUTOCHECKBOX | WS_TABSTOP, 24, 158, 440, 22, IDC_CHK_CACHE, g_hFontNormal);

        SendMessageW(g_hChkStartMenu, BM_SETCHECK, BST_CHECKED, 0);
        SendMessageW(g_hChkCache,     BM_SETCHECK, BST_CHECKED, 0);

        g_hStatus = mkCtrl(L"STATIC", L"Ready to install.",
                           SS_LEFT, 24, 202, 450, 20, IDC_LBL_STATUS, g_hFontNormal);

        g_hProgress = CreateWindowExW(0, PROGRESS_CLASSW, nullptr,
                                      WS_CHILD | WS_VISIBLE | PBS_SMOOTH,
                                      24, 226, 454, 20, hwnd,
                                      reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_PROGRESS)),
                                      GetModuleHandleW(nullptr), nullptr);
        SendMessageW(g_hProgress, PBM_SETRANGE, 0, MAKELPARAM(0, 100));

        g_hBtnInstall = mkCtrl(L"BUTTON", L"Install",
                               BS_DEFPUSHBUTTON | WS_TABSTOP, 280, 272, 96, 30, IDC_BTN_INSTALL, g_hFontBold);
        g_hBtnCancel  = mkCtrl(L"BUTTON", L"Cancel",
                               BS_PUSHBUTTON | WS_TABSTOP, 384, 272, 94, 30, IDC_BTN_CANCEL, g_hFontNormal);
        return 0;
    }

    case WM_CTLCOLORSTATIC: {
        HDC hdc = reinterpret_cast<HDC>(wParam);
        SetBkColor(hdc, RGB(255, 255, 255));
        SetTextColor(hdc, RGB(30, 41, 59));
        return reinterpret_cast<LRESULT>(GetStockObject(WHITE_BRUSH));
    }

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);

        HBRUSH brBody = CreateSolidBrush(RGB(255, 255, 255));
        FillRect(hdc, &rc, brBody);
        DeleteObject(brBody);

        RECT rcBanner = { 0, 0, rc.right, 76 };
        HBRUSH brBanner = CreateSolidBrush(RGB(18, 42, 76));
        FillRect(hdc, &rcBanner, brBanner);
        DeleteObject(brBanner);

        RECT rcFooter = { 0, 260, rc.right, rc.bottom };
        HBRUSH brFooter = CreateSolidBrush(RGB(243, 244, 246));
        FillRect(hdc, &rcFooter, brFooter);
        DeleteObject(brFooter);

        HPEN penLine = CreatePen(PS_SOLID, 1, RGB(220, 224, 230));
        HGDIOBJ oldPen = SelectObject(hdc, penLine);
        MoveToEx(hdc, 0, 260, nullptr);
        LineTo(hdc, rc.right, 260);
        SelectObject(hdc, oldPen);
        DeleteObject(penLine);

        if (g_hBannerIcon) {
            DrawIconEx(hdc, 20, 14, g_hBannerIcon, 48, 48, 0, nullptr, DI_NORMAL);
        }

        SetBkMode(hdc, TRANSPARENT);
        SelectObject(hdc, g_hFontHeader);
        SetTextColor(hdc, RGB(255, 255, 255));
        RECT rcTitle = { 82, 13, rc.right - 16, 42 };
        DrawTextW(hdc, L"DxO DNG Codec Setup", -1, &rcTitle, DT_LEFT | DT_SINGLELINE | DT_VCENTER);

        SelectObject(hdc, g_hFontNormal);
        SetTextColor(hdc, RGB(186, 230, 253));
        RECT rcSub = { 82, 41, rc.right - 16, 65 };
        DrawTextW(hdc, L"WIC Decoder & Windows Explorer Thumbnail Provider", -1, &rcSub, DT_LEFT | DT_SINGLELINE | DT_VCENTER);

        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_COMMAND:
        if (LOWORD(wParam) == IDC_BTN_CANCEL) {
            DestroyWindow(hwnd);
            return 0;
        }
        if (LOWORD(wParam) == IDC_BTN_INSTALL) {
            if (g_installed) {
                DestroyWindow(hwnd);
                return 0;
            }
            EnableWindow(g_hBtnInstall, FALSE);
            EnableWindow(g_hChkStartMenu, FALSE);
            EnableWindow(g_hChkCache, FALSE);

            bool optStart = (SendMessageW(g_hChkStartMenu, BM_GETCHECK, 0, 0) == BST_CHECKED);
            bool optCache = (SendMessageW(g_hChkCache,     BM_GETCHECK, 0, 0) == BST_CHECKED);

            wchar_t errMsg[512] = {};
            if (PerformInstallation(hwnd, optStart, optCache, errMsg, 512)) {
                g_installed = true;
                SetWindowTextW(g_hBtnCancel, L"Close");
                MessageBoxW(hwnd,
                            L"DxO DNG Codec installed. Thumbnails are now enabled.",
                            L"DxO DNG Codec",
                            MB_OK | MB_ICONINFORMATION);
                DestroyWindow(hwnd);
            } else {
                SetStatus(hwnd, 0, L"Installation failed.");
                MessageBoxW(hwnd, errMsg, L"Error - DxO DNG Codec", MB_OK | MB_ICONERROR);
                EnableWindow(g_hBtnInstall, TRUE);
                EnableWindow(g_hChkStartMenu, TRUE);
                EnableWindow(g_hChkCache, TRUE);
            }
            return 0;
        }
        break;

    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR lpCmdLine, int nCmdShow) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    wchar_t selfPath[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, selfPath, MAX_PATH);
    const wchar_t* fileName = PathFindFileNameW(selfPath);
    const wchar_t* args = lpCmdLine ? lpCmdLine : L"";

    bool silent = (StrStrIW(args, L"/S") != nullptr || StrStrIW(args, L"/silent") != nullptr);
    bool isUninstall = (lstrcmpiW(fileName, L"Uninstall.exe") == 0 ||
                        StrStrIW(args, L"--uninstall") != nullptr ||
                        StrStrIW(args, L"/uninstall") != nullptr);

    if (isUninstall) {
        int rc = RunUninstallerMode(silent);
        CoUninitialize();
        return rc;
    }

    if (silent) {
        wchar_t err[512] = {};
        bool ok = PerformInstallation(nullptr, true, true, err, 512);
        CoUninitialize();
        return ok ? 0 : 1;
    }

    INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_STANDARD_CLASSES | ICC_PROGRESS_CLASS };
    InitCommonControlsEx(&icc);

    g_hFontNormal = CreateFontW(-13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    g_hFontBold   = CreateFontW(-13, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    g_hFontHeader = CreateFontW(-18, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    g_hBannerIcon = static_cast<HICON>(LoadImageW(hInst, MAKEINTRESOURCEW(1), IMAGE_ICON, 48, 48, LR_DEFAULTCOLOR));

    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = SetupWndProc;
    wc.hInstance = hInst;
    wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(1));
    wc.hIconSm = LoadIconW(hInst, MAKEINTRESOURCEW(1));
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"DxODNGCodecSetupWnd";
    RegisterClassExW(&wc);

    int winW = 514;
    int winH = 352;
    int scrW = GetSystemMetrics(SM_CXSCREEN);
    int scrH = GetSystemMetrics(SM_CYSCREEN);
    int posX = (scrW - winW) / 2;
    int posY = (scrH - winH) / 2;

    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"DxO DNG Codec Setup",
                                style, posX, posY, winW, winH,
                                nullptr, nullptr, hInst, nullptr);

    ShowWindow(hwnd, nCmdShow);
    UpdateWindow(hwnd);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        if (!IsDialogMessageW(hwnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    if (g_hBannerIcon) DestroyIcon(g_hBannerIcon);
    if (g_hFontNormal) DeleteObject(g_hFontNormal);
    if (g_hFontBold)   DeleteObject(g_hFontBold);
    if (g_hFontHeader) DeleteObject(g_hFontHeader);
    CoUninitialize();
    return 0;
}
