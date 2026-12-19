#pragma once

#include <cstddef>
#include <cstdint>

// Portable ABI definitions for Total Commander / Double Commander plugins:
// WLX (lister/viewer), WDX (content), WCX (packer) and WFX (filesystem).
//
// This header deliberately avoids <windows.h> so it can be included from
// public headers: Win32 types are mirrored with plain stdint / void* types
// and the Win32 calling convention is exposed through FC_PLUGIN_CALL.
// All structures have natural (non-packed) alignment and contain no virtual
// methods, matching the layouts of the official TC SDK headers on Windows.

// Win32 __stdcall for plugin entry points and callbacks. On non-Windows
// builds the macro expands to nothing (portable fallback).
#if defined(_WIN32) || defined(_WIN64)
#define FC_PLUGIN_CALL __stdcall
#else
#define FC_PLUGIN_CALL
#endif

namespace fc::win {

// TC SDK MAX_PATH (ANSI structures keep 260-byte buffers).
inline constexpr int kTcMaxPath = 260;

// --- Common Win32-like primitive types -----------------------------------

using TcHwnd = void*;
using TcHandle = void*;
using TcHbitmap = void*;
using TcBool = int;
using TcDword = std::uint32_t;
using TcWParam = std::uintptr_t;
using TcLParam = std::intptr_t;

struct TcFileTime
{
    std::uint32_t dwLowDateTime;
    std::uint32_t dwHighDateTime;
};

struct TcRect
{
    std::int32_t left;
    std::int32_t top;
    std::int32_t right;
    std::int32_t bottom;
};

// Exact WIN32_FIND_DATAA layout (natural alignment, sizeof == 320 on Windows).
struct TcWin32FindDataA
{
    TcDword dwFileAttributes;
    TcFileTime ftCreationTime;
    TcFileTime ftLastAccessTime;
    TcFileTime ftLastWriteTime;
    TcDword nFileSizeHigh;
    TcDword nFileSizeLow;
    TcDword dwReserved0;
    TcDword dwReserved1;
    char cFileName[kTcMaxPath];
    char cAlternateFileName[14];
};

// Exact WIN32_FIND_DATAW layout (natural alignment, sizeof == 592 on Windows).
struct TcWin32FindDataW
{
    TcDword dwFileAttributes;
    TcFileTime ftCreationTime;
    TcFileTime ftLastAccessTime;
    TcFileTime ftLastWriteTime;
    TcDword nFileSizeHigh;
    TcDword nFileSizeLow;
    TcDword dwReserved0;
    TcDword dwReserved1;
    wchar_t cFileName[kTcMaxPath];
    wchar_t cAlternateFileName[14];
};

// RemoteInfoStruct passed to WFX transfer/copy entry points.
struct TcRemoteInfo
{
    TcDword SizeLow;
    TcDword SizeHigh;
    TcFileTime LastWriteTime;
    int Attr;
};

// Plugin interface version reported through the *SetDefaultParams calls:
// interface 2.0 (major << 16 | minor). The two hosts pass Low = 0, Hi = 2.
inline constexpr TcDword kTcPluginInterfaceVersionLow = 0;
inline constexpr TcDword kTcPluginInterfaceVersionHi = 2;
inline constexpr TcDword kTcPluginInterfaceVersion = 0x00020000u;

// =========================================================================
// WLX - Lister / viewer plugins (listplug.h)
// =========================================================================

inline constexpr int lc_copy = 1;
inline constexpr int lc_newparams = 2;
inline constexpr int lc_selectall = 3;
inline constexpr int lc_setpercent = 4;

inline constexpr int lcp_wraptext = 1;
inline constexpr int lcp_fittowindow = 2;
inline constexpr int lcp_ansi = 4;
inline constexpr int lcp_ascii = 8;
inline constexpr int lcp_variable = 12;
inline constexpr int lcp_forceshow = 16;
inline constexpr int lcp_fitlargeronly = 32;
inline constexpr int lcp_center = 64;
inline constexpr int lcp_darkmode = 128;
inline constexpr int lcp_darkmodenative = 256;

inline constexpr int lcs_findfirst = 1;
inline constexpr int lcs_matchcase = 2;
inline constexpr int lcs_wholewords = 4;
inline constexpr int lcs_backwards = 8;

inline constexpr int itm_percent = 0xFFFE;
inline constexpr int itm_fontstyle = 0xFFFD;
inline constexpr int itm_wrap = 0xFFFC;
inline constexpr int itm_fit = 0xFFFB;
inline constexpr int itm_next = 0xFFFA;
inline constexpr int itm_center = 0xFFF9;

inline constexpr int LISTPLUGIN_OK = 0;
inline constexpr int LISTPLUGIN_ERROR = 1;

struct TcListDefaultParamStruct
{
    int size;
    TcDword PluginInterfaceVersionLow;
    TcDword PluginInterfaceVersionHi;
    char DefaultIniName[kTcMaxPath];
};
static_assert(sizeof(TcListDefaultParamStruct) == 272, "TC ListDefaultParamStruct size mismatch");

extern "C" {

typedef TcHwnd(FC_PLUGIN_CALL* TcListLoadFn)(TcHwnd parentWin, char* fileToLoad, int showFlags);
typedef TcHwnd(FC_PLUGIN_CALL* TcListLoadWFn)(TcHwnd parentWin, wchar_t* fileToLoad, int showFlags);
typedef int(FC_PLUGIN_CALL* TcListLoadNextFn)(TcHwnd parentWin, TcHwnd pluginWin, char* fileToLoad,
                                              int showFlags);
typedef int(FC_PLUGIN_CALL* TcListLoadNextWFn)(TcHwnd parentWin, TcHwnd pluginWin, wchar_t* fileToLoad,
                                               int showFlags);
typedef void(FC_PLUGIN_CALL* TcListCloseWindowFn)(TcHwnd listWin);
typedef void(FC_PLUGIN_CALL* TcListGetDetectStringFn)(char* detectString, int maxLen);
typedef int(FC_PLUGIN_CALL* TcListSearchTextFn)(TcHwnd listWin, char* searchString, int searchParameter);
typedef int(FC_PLUGIN_CALL* TcListSearchTextWFn)(TcHwnd listWin, wchar_t* searchString, int searchParameter);
typedef int(FC_PLUGIN_CALL* TcListSearchDialogFn)(TcHwnd listWin, int findNext);
typedef int(FC_PLUGIN_CALL* TcListSendCommandFn)(TcHwnd listWin, int command, int parameter);
typedef int(FC_PLUGIN_CALL* TcListPrintFn)(TcHwnd listWin, char* fileToPrint, char* defPrinter,
                                           int printFlags, TcRect* margins);
typedef int(FC_PLUGIN_CALL* TcListPrintWFn)(TcHwnd listWin, wchar_t* fileToPrint, wchar_t* defPrinter,
                                            int printFlags, TcRect* margins);
typedef int(FC_PLUGIN_CALL* TcListNotificationReceivedFn)(TcHwnd listWin, int message, TcWParam wParam,
                                                          TcLParam lParam);
typedef void(FC_PLUGIN_CALL* TcListSetDefaultParamsFn)(TcListDefaultParamStruct* dps);
typedef TcHbitmap(FC_PLUGIN_CALL* TcListGetPreviewBitmapFn)(char* fileToLoad, int width, int height,
                                                            char* contentBuf, int contentBufLen);
typedef TcHbitmap(FC_PLUGIN_CALL* TcListGetPreviewBitmapWFn)(wchar_t* fileToLoad, int width, int height,
                                                             char* contentBuf, int contentBufLen);

} // extern "C"

// =========================================================================
// WDX - Content plugins (contplug.h)
// =========================================================================

// Field types returned by ContentGetSupportedField and ContentGetValue.
inline constexpr int ft_nomorefields = 0;
inline constexpr int ft_numeric_32 = 1;
inline constexpr int ft_numeric_64 = 2;
inline constexpr int ft_numeric_floating = 3;
inline constexpr int ft_date = 4;
inline constexpr int ft_time = 5;
inline constexpr int ft_boolean = 6;
inline constexpr int ft_multiplechoice = 7;
inline constexpr int ft_string = 8;
inline constexpr int ft_fulltext = 9;
inline constexpr int ft_datetime = 10;
inline constexpr int ft_stringw = 11;
inline constexpr int ft_fulltextw = 12;

// Error / status codes returned by ContentGetValue(W).
inline constexpr int ft_nosuchfield = -1;
inline constexpr int ft_fileerror = -2;
inline constexpr int ft_fieldempty = -3;
inline constexpr int ft_ondemand = -4;
inline constexpr int ft_notsupported = -5;
inline constexpr int ft_setcancel = -6;
inline constexpr int ft_delayed = 0;

// Return code of ContentSetValue(W) on success.
inline constexpr int ft_setsuccess = 0;

// Flags returned by ContentGetSupportedFieldFlags.
inline constexpr int contflags_edit = 1;
inline constexpr int contflags_substsize = 2;
inline constexpr int contflags_substdatetime = 4;
inline constexpr int contflags_substdate = 6;
inline constexpr int contflags_substtime = 8;
inline constexpr int contflags_substattributes = 10;
inline constexpr int contflags_substattributestr = 12;
inline constexpr int contflags_passthrough_size_float = 14;
inline constexpr int contflags_substmask = 14;
inline constexpr int contflags_fieldedit = 16;

// State values passed to ContentSendStateInformation.
inline constexpr int contst_readnewdir = 1;
inline constexpr int contst_refreshpressed = 2;
inline constexpr int contst_showhint = 4;

// Flags for ContentSetValue(W).
inline constexpr int setflags_first_attribute = 1;
inline constexpr int setflags_last_attribute = 2;
inline constexpr int setflags_only_date = 4;

// Flags for ContentEditValue.
inline constexpr int editflags_initialize = 1;

// Flags for ContentGetValue(W).
inline constexpr int CONTENT_DELAYIFSLOW = 1;
inline constexpr int CONTENT_PASSTHROUGH = 2;

struct TcContentDefaultParamStruct
{
    int size;
    TcDword PluginInterfaceVersionLow;
    TcDword PluginInterfaceVersionHi;
    char DefaultIniName[kTcMaxPath];
};
static_assert(sizeof(TcContentDefaultParamStruct) == 272, "TC ContentDefaultParamStruct size mismatch");

struct TcDateFormat
{
    std::uint16_t wYear;
    std::uint16_t wMonth;
    std::uint16_t wDay;
};
static_assert(sizeof(TcDateFormat) == 6, "TC tdateformat size mismatch");

struct TcTimeFormat
{
    std::uint16_t wHour;
    std::uint16_t wMinute;
    std::uint16_t wSecond;
};
static_assert(sizeof(TcTimeFormat) == 6, "TC ttimeformat size mismatch");

extern "C" {

typedef int(FC_PLUGIN_CALL* TcContentGetDetectStringFn)(char* detectString, int maxLen);
typedef int(FC_PLUGIN_CALL* TcContentGetSupportedFieldFn)(int fieldIndex, char* fieldName, char* units,
                                                          int maxLen);
typedef int(FC_PLUGIN_CALL* TcContentGetSupportedFieldWFn)(int fieldIndex, wchar_t* fieldName, wchar_t* units,
                                                           int maxLen);
typedef int(FC_PLUGIN_CALL* TcContentGetValueFn)(char* fileName, int fieldIndex, int unitIndex,
                                                 void* fieldValue, int maxLen, int flags);
typedef int(FC_PLUGIN_CALL* TcContentGetValueWFn)(wchar_t* fileName, int fieldIndex, int unitIndex,
                                                  void* fieldValue, int maxLen, int flags);
typedef void(FC_PLUGIN_CALL* TcContentSetDefaultParamsFn)(TcContentDefaultParamStruct* dps);
typedef void(FC_PLUGIN_CALL* TcContentPluginUnloadingFn)();
typedef void(FC_PLUGIN_CALL* TcContentStopGetValueFn)(char* fileName);
typedef void(FC_PLUGIN_CALL* TcContentStopGetValueWFn)(wchar_t* fileName);
typedef int(FC_PLUGIN_CALL* TcContentGetDefaultSortOrderFn)(int fieldIndex);
typedef int(FC_PLUGIN_CALL* TcContentGetSupportedFieldFlagsFn)(int fieldIndex);
typedef int(FC_PLUGIN_CALL* TcContentSetValueFn)(char* fileName, int fieldIndex, int unitIndex, int fieldType,
                                                 void* fieldValue, int flags);
typedef int(FC_PLUGIN_CALL* TcContentSetValueWFn)(wchar_t* fileName, int fieldIndex, int unitIndex,
                                                  int fieldType, void* fieldValue, int flags);
typedef int(FC_PLUGIN_CALL* TcContentEditValueFn)(TcHwnd parentWin, int fieldIndex, int unitIndex,
                                                  int fieldType, void* fieldValue, int maxLen, int flags,
                                                  char* langIdentifier);
typedef void(FC_PLUGIN_CALL* TcContentSendStateInformationFn)(int state, char* path);
typedef void(FC_PLUGIN_CALL* TcContentSendStateInformationWFn)(int state, wchar_t* path);

} // extern "C"

// =========================================================================
// WCX - Packer plugins (wcxhead.h)
// =========================================================================

inline constexpr int E_SUCCESS = 0;
inline constexpr int E_END_ARCHIVE = 10;
inline constexpr int E_NO_MEMORY = 11;
inline constexpr int E_BAD_DATA = 12;
inline constexpr int E_BAD_ARCHIVE = 13;
inline constexpr int E_UNKNOWN_FORMAT = 14;
inline constexpr int E_EOPEN = 15;
inline constexpr int E_ECREATE = 16;
inline constexpr int E_ECLOSE = 17;
inline constexpr int E_EREAD = 18;
inline constexpr int E_EWRITE = 19;
inline constexpr int E_SMALL_BUF = 20;
inline constexpr int E_EABORTED = 21;
inline constexpr int E_NO_FILES = 22;
inline constexpr int E_TOO_MANY_FILES = 23;
inline constexpr int E_NOT_SUPPORTED = 24;

// Flags for OpenArchive.
inline constexpr int PK_OM_LIST = 0;
inline constexpr int PK_OM_EXTRACT = 1;

// Flags for ProcessFile.
inline constexpr int PK_SKIP = 0;
inline constexpr int PK_TEST = 1;
inline constexpr int PK_EXTRACT = 2;

// Flags passed through ChangeVolProc.
inline constexpr int PK_VOL_ASK = 0;
inline constexpr int PK_VOL_NOTIFY = 1;

// Flags for PackFiles.
inline constexpr int PK_PACK_MOVE_FILES = 1;
inline constexpr int PK_PACK_SAVE_PATHS = 2;
inline constexpr int PK_PACK_ENCRYPT = 4;

// Caps returned by GetPackerCaps.
inline constexpr int PK_CAPS_NEW = 1;
inline constexpr int PK_CAPS_MODIFY = 2;
inline constexpr int PK_CAPS_MULTIPLE = 4;
inline constexpr int PK_CAPS_DELETE = 8;
inline constexpr int PK_CAPS_OPTIONS = 16;
inline constexpr int PK_CAPS_MEMPACK = 32;
inline constexpr int PK_CAPS_BY_CONTENT = 64;
inline constexpr int PK_CAPS_SEARCHTEXT = 128;
inline constexpr int PK_CAPS_HIDE = 256;
inline constexpr int PK_CAPS_ENCRYPT = 512;

// Flags for packing in memory.
inline constexpr int MEM_OPTIONS_WANTHEADERS = 1;
inline constexpr int MEMPACK_OK = 0;
inline constexpr int MEMPACK_DONE = 1;

// Password manager modes for tPkCryptProc.
inline constexpr int PK_CRYPT_SAVE_PASSWORD = 1;
inline constexpr int PK_CRYPT_LOAD_PASSWORD = 2;
inline constexpr int PK_CRYPT_LOAD_PASSWORD_NO_UI = 3;
inline constexpr int PK_CRYPT_COPY_PASSWORD = 4;
inline constexpr int PK_CRYPT_MOVE_PASSWORD = 5;
inline constexpr int PK_CRYPT_DELETE_PASSWORD = 6;
inline constexpr int PK_CRYPTOPT_MASTERPASS_SET = 1;

// Flags for tHeaderData.
inline constexpr int RHDF_ENCRYPTED = 0x04;

struct tHeaderData
{
    char ArcName[260];
    char FileName[260];
    int Flags;
    int PackSize;
    int UnpSize;
    int HostOS;
    int FileCRC;
    int FileTime;
    int UnpVer;
    int Method;
    int FileAttr;
    char* CmtBuf;
    int CmtBufSize;
    int CmtSize;
    int CmtState;
};

struct tHeaderDataEx
{
    char ArcName[1024];
    char FileName[1024];
    int Flags;
    unsigned int PackSize;
    unsigned int PackSizeHigh;
    unsigned int UnpSize;
    unsigned int UnpSizeHigh;
    int HostOS;
    int FileCRC;
    int FileTime;
    int UnpVer;
    int Method;
    int FileAttr;
    char* CmtBuf;
    int CmtBufSize;
    int CmtSize;
    int CmtState;
    char Reserved[1024];
};

struct tHeaderDataExW
{
    wchar_t ArcName[1024];
    wchar_t FileName[1024];
    int Flags;
    unsigned int PackSize;
    unsigned int PackSizeHigh;
    unsigned int UnpSize;
    unsigned int UnpSizeHigh;
    int HostOS;
    int FileCRC;
    int FileTime;
    int UnpVer;
    int Method;
    int FileAttr;
    char* CmtBuf;
    int CmtBufSize;
    int CmtSize;
    int CmtState;
    char Reserved[1024];
    std::uint64_t MfileTime;
};

struct tOpenArchiveData
{
    char* ArcName;
    int OpenMode;
    int OpenResult;
    char* CmtBuf;
    int CmtBufSize;
    int CmtSize;
    int CmtState;
};

struct tOpenArchiveDataW
{
    wchar_t* ArcName;
    int OpenMode;
    int OpenResult;
    wchar_t* CmtBuf;
    int CmtBufSize;
    int CmtSize;
    int CmtState;
};

struct PackDefaultParamStruct
{
    int size;
    TcDword PluginInterfaceVersionLow;
    TcDword PluginInterfaceVersionHi;
    char DefaultIniName[kTcMaxPath];
};
static_assert(sizeof(PackDefaultParamStruct) == 272, "TC PackDefaultParamStruct size mismatch");

extern "C" {

// Callbacks implemented by the host and passed to packer plugins.
typedef int(FC_PLUGIN_CALL* TcChangeVolProc)(char* arcName, int mode);
typedef int(FC_PLUGIN_CALL* TcChangeVolProcW)(wchar_t* arcName, int mode);
typedef int(FC_PLUGIN_CALL* TcProcessDataProc)(char* fileName, int size);
typedef int(FC_PLUGIN_CALL* TcProcessDataProcW)(wchar_t* fileName, int size);
typedef int(FC_PLUGIN_CALL* TcPkCryptProc)(int cryptoNr, int mode, char* archiveName, char* password,
                                           int maxLen);
typedef int(FC_PLUGIN_CALL* TcPkCryptProcW)(int cryptoNr, int mode, wchar_t* archiveName, wchar_t* password,
                                            int maxLen);

// WCX entry points.
typedef int(FC_PLUGIN_CALL* TcOpenArchiveFn)(tOpenArchiveData* archiveData);
typedef int(FC_PLUGIN_CALL* TcOpenArchiveWFn)(tOpenArchiveDataW* archiveData);
typedef int(FC_PLUGIN_CALL* TcReadHeaderFn)(TcHandle archive, tHeaderData* headerData);
typedef int(FC_PLUGIN_CALL* TcReadHeaderExFn)(TcHandle archive, tHeaderDataEx* headerData);
typedef int(FC_PLUGIN_CALL* TcReadHeaderExWFn)(TcHandle archive, tHeaderDataExW* headerData);
typedef int(FC_PLUGIN_CALL* TcProcessFileFn)(TcHandle archive, int operation, char* destName, int destNameLen);
typedef int(FC_PLUGIN_CALL* TcProcessFileWFn)(TcHandle archive, int operation, wchar_t* destName,
                                              int destNameLen);
typedef int(FC_PLUGIN_CALL* TcCloseArchiveFn)(TcHandle archive);
typedef int(FC_PLUGIN_CALL* TcGetPackerCapsFn)();
typedef void(FC_PLUGIN_CALL* TcSetChangeVolProcFn)(TcHandle archive, TcChangeVolProc changeVolProc);
typedef void(FC_PLUGIN_CALL* TcSetChangeVolProcWFn)(TcHandle archive, TcChangeVolProcW changeVolProc);
typedef void(FC_PLUGIN_CALL* TcSetProcessDataProcFn)(TcHandle archive, TcProcessDataProc processDataProc);
typedef void(FC_PLUGIN_CALL* TcSetProcessDataProcWFn)(TcHandle archive, TcProcessDataProcW processDataProc);
typedef void(FC_PLUGIN_CALL* TcSetCryptCallbackFn)(TcHandle archive, TcPkCryptProc cryptProc, int cryptoNr,
                                                   int flags);
typedef void(FC_PLUGIN_CALL* TcSetCryptCallbackWFn)(TcHandle archive, TcPkCryptProcW cryptProc, int cryptoNr,
                                                    int flags);
typedef int(FC_PLUGIN_CALL* TcPackFilesFn)(char* packedFile, char* subPath, char* srcPath, char* addList,
                                           int flags);
typedef int(FC_PLUGIN_CALL* TcPackFilesWFn)(wchar_t* packedFile, wchar_t* subPath, wchar_t* srcPath,
                                            wchar_t* addList, int flags);
typedef int(FC_PLUGIN_CALL* TcDeleteFilesFn)(char* packedFile, char* deleteList, int flags);
typedef int(FC_PLUGIN_CALL* TcDeleteFilesWFn)(wchar_t* packedFile, wchar_t* deleteList, int flags);
typedef int(FC_PLUGIN_CALL* TcGetBackgroundFlagsFn)();
typedef void(FC_PLUGIN_CALL* TcPackSetDefaultParamsFn)(PackDefaultParamStruct* dps);

} // extern "C"

// =========================================================================
// WFX - Filesystem plugins (fsplugin.h), including its content extension
// =========================================================================

// Result codes for FsGetFile / FsPutFile.
inline constexpr int FS_FILE_OK = 0;
inline constexpr int FS_FILE_EXISTS = 1;
inline constexpr int FS_FILE_NOTFOUND = 2;
inline constexpr int FS_FILE_READERROR = 3;
inline constexpr int FS_FILE_WRITEERROR = 4;
inline constexpr int FS_FILE_USERABORT = 5;
inline constexpr int FS_FILE_NOTSUPPORTED = 6;
inline constexpr int FS_FILE_EXISTSRESUMEALLOWED = 7;

// Result codes for FsExecuteFile.
inline constexpr int FS_EXEC_OK = 0;
inline constexpr int FS_EXEC_ERROR = 1;
inline constexpr int FS_EXEC_YOURSELF = -1;
inline constexpr int FS_EXEC_SYMLINK = -2;

// Copy flags for FsGetFile / FsPutFile / FsRenMovFile.
inline constexpr int FS_COPYFLAGS_OVERWRITE = 1;
inline constexpr int FS_COPYFLAGS_RESUME = 2;
inline constexpr int FS_COPYFLAGS_MOVE = 4;
inline constexpr int FS_COPYFLAGS_EXISTS_SAMECASE = 8;
inline constexpr int FS_COPYFLAGS_EXISTS_DIFFERENTCASE = 16;

// Request types for tRequestProc.
inline constexpr int RT_Other = 0;
inline constexpr int RT_UserName = 1;
inline constexpr int RT_Password = 2;
inline constexpr int RT_Account = 3;
inline constexpr int RT_UserNameFirewall = 4;
inline constexpr int RT_PasswordFirewall = 5;
inline constexpr int RT_TargetDir = 6;
inline constexpr int RT_URL = 7;
inline constexpr int RT_MsgOK = 8;
inline constexpr int RT_MsgYesNo = 9;
inline constexpr int RT_MsgOKCancel = 10;

// Log message types for tLogProc.
inline constexpr int MSGTYPE_CONNECT = 1;
inline constexpr int MSGTYPE_DISCONNECT = 2;
inline constexpr int MSGTYPE_DETAILS = 3;
inline constexpr int MSGTYPE_TRANSFERCOMPLETE = 4;
inline constexpr int MSGTYPE_CONNECTCOMPLETE = 5;
inline constexpr int MSGTYPE_IMPORTANTERROR = 6;
inline constexpr int MSGTYPE_OPERATIONCOMPLETE = 7;

// InfoStartEnd for FsStatusInfo.
inline constexpr int FS_STATUS_START = 0;
inline constexpr int FS_STATUS_END = 1;

// InfoOperation for FsStatusInfo.
inline constexpr int FS_STATUS_OP_LIST = 1;
inline constexpr int FS_STATUS_OP_GET_SINGLE = 2;
inline constexpr int FS_STATUS_OP_GET_MULTI = 3;
inline constexpr int FS_STATUS_OP_PUT_SINGLE = 4;
inline constexpr int FS_STATUS_OP_PUT_MULTI = 5;
inline constexpr int FS_STATUS_OP_RENMOV_SINGLE = 6;
inline constexpr int FS_STATUS_OP_RENMOV_MULTI = 7;
inline constexpr int FS_STATUS_OP_DELETE = 8;
inline constexpr int FS_STATUS_OP_ATTRIB = 9;
inline constexpr int FS_STATUS_OP_MKDIR = 10;
inline constexpr int FS_STATUS_OP_EXEC = 11;
inline constexpr int FS_STATUS_OP_CALCSIZE = 12;
inline constexpr int FS_STATUS_OP_SEARCH = 13;
inline constexpr int FS_STATUS_OP_SEARCH_TEXT = 14;
inline constexpr int FS_STATUS_OP_SYNC_SEARCH = 15;
inline constexpr int FS_STATUS_OP_SYNC_GET = 16;
inline constexpr int FS_STATUS_OP_SYNC_PUT = 17;
inline constexpr int FS_STATUS_OP_SYNC_DELETE = 18;
inline constexpr int FS_STATUS_OP_GET_MULTI_THREAD = 19;
inline constexpr int FS_STATUS_OP_PUT_MULTI_THREAD = 20;

// Flags for FsExtractCustomIcon.
inline constexpr int FS_ICONFLAG_SMALL = 1;
inline constexpr int FS_ICONFLAG_BACKGROUND = 2;

// Return values for FsExtractCustomIcon.
inline constexpr int FS_ICON_USEDEFAULT = 0;
inline constexpr int FS_ICON_EXTRACTED = 1;
inline constexpr int FS_ICON_EXTRACTED_DESTROY = 2;
inline constexpr int FS_ICON_DELAYED = 3;

// Return values for FsGetPreviewBitmap.
inline constexpr int FS_BITMAP_NONE = 0;
inline constexpr int FS_BITMAP_EXTRACTED = 1;
inline constexpr int FS_BITMAP_EXTRACT_YOURSELF = 2;
inline constexpr int FS_BITMAP_EXTRACT_YOURSELF_ANDDELETE = 3;
inline constexpr int FS_BITMAP_CACHE = 256;

// Password manager modes for tCryptProc.
inline constexpr int FS_CRYPT_SAVE_PASSWORD = 1;
inline constexpr int FS_CRYPT_LOAD_PASSWORD = 2;
inline constexpr int FS_CRYPT_LOAD_PASSWORD_NO_UI = 3;
inline constexpr int FS_CRYPT_COPY_PASSWORD = 4;
inline constexpr int FS_CRYPT_MOVE_PASSWORD = 5;
inline constexpr int FS_CRYPT_DELETE_PASSWORD = 6;
inline constexpr int FS_CRYPTOPT_MASTERPASS_SET = 1;

// Background transfer flags returned by FsGetBackgroundFlags.
inline constexpr int BG_DOWNLOAD = 1;
inline constexpr int BG_UPLOAD = 2;
inline constexpr int BG_ASK_USER = 4;

// File attributes used by FsFindFirst/FsFindNext. The TC SDK uses the
// Win32 FILE_ATTRIBUTE_* names; FS_* aliases avoid clashing with <windows.h>.
inline constexpr TcDword FS_FILE_ATTRIBUTE_DIRECTORY = 0x00000010u;
inline constexpr TcDword FS_FILE_ATTRIBUTE_REPARSE_POINT = 0x00000400u;
inline constexpr TcDword FS_FILE_ATTRIBUTE_UNIX_MODE = 0x80000000u;

// Custom icon formats (WfxIcon.Format).
inline constexpr int FS_ICON_FORMAT_HICON = 0;
inline constexpr int FS_ICON_FORMAT_FILE = 1;
inline constexpr int FS_ICON_FORMAT_BINARY = 2;

struct WfxIcon
{
    void* Pointer;
    std::uintptr_t Size;
    std::uintptr_t Format;
    void(FC_PLUGIN_CALL* Free)(void* pointer);
};
using TcWfxIcon = WfxIcon;

struct FsDefaultParamStruct
{
    int size;
    TcDword PluginInterfaceVersionLow;
    TcDword PluginInterfaceVersionHi;
    char DefaultIniName[kTcMaxPath];
};
static_assert(sizeof(FsDefaultParamStruct) == 272, "TC FsDefaultParamStruct size mismatch");

extern "C" {

// Callbacks implemented by the host and passed to filesystem plugins.
typedef void(FC_PLUGIN_CALL* TcFreeProc)(void* pointer);
typedef int(FC_PLUGIN_CALL* TcProgressProc)(int pluginNr, char* sourceName, char* targetName, int percentDone);
typedef int(FC_PLUGIN_CALL* TcProgressProcW)(int pluginNr, wchar_t* sourceName, wchar_t* targetName,
                                             int percentDone);
typedef void(FC_PLUGIN_CALL* TcLogProc)(int pluginNr, int msgType, char* logString);
typedef void(FC_PLUGIN_CALL* TcLogProcW)(int pluginNr, int msgType, wchar_t* logString);
typedef TcBool(FC_PLUGIN_CALL* TcRequestProc)(int pluginNr, int requestType, char* customTitle,
                                              char* customText, char* returnedText, int maxLen);
typedef TcBool(FC_PLUGIN_CALL* TcRequestProcW)(int pluginNr, int requestType, wchar_t* customTitle,
                                               wchar_t* customText, wchar_t* returnedText, int maxLen);
typedef int(FC_PLUGIN_CALL* TcCryptProc)(int pluginNr, int cryptoNr, int mode, char* connectionName,
                                         char* password, int maxLen);
typedef int(FC_PLUGIN_CALL* TcCryptProcW)(int pluginNr, int cryptoNr, int mode, wchar_t* connectionName,
                                          wchar_t* password, int maxLen);

// WFX filesystem entry points.
typedef int(FC_PLUGIN_CALL* TcFsInitFn)(int pluginNr, TcProgressProc progressProc, TcLogProc logProc,
                                        TcRequestProc requestProc);
typedef int(FC_PLUGIN_CALL* TcFsInitWFn)(int pluginNr, TcProgressProcW progressProc,
                                         TcLogProcW logProc, TcRequestProcW requestProc);
typedef void(FC_PLUGIN_CALL* TcFsSetCryptCallbackFn)(TcCryptProc cryptProc, int cryptoNr, int flags);
typedef void(FC_PLUGIN_CALL* TcFsSetCryptCallbackWFn)(TcCryptProcW cryptProc, int cryptoNr, int flags);
typedef TcHandle(FC_PLUGIN_CALL* TcFsFindFirstFn)(char* path, TcWin32FindDataA* findData);
typedef TcHandle(FC_PLUGIN_CALL* TcFsFindFirstWFn)(wchar_t* path, TcWin32FindDataW* findData);
typedef TcBool(FC_PLUGIN_CALL* TcFsFindNextFn)(TcHandle handle, TcWin32FindDataA* findData);
typedef TcBool(FC_PLUGIN_CALL* TcFsFindNextWFn)(TcHandle handle, TcWin32FindDataW* findData);
typedef int(FC_PLUGIN_CALL* TcFsFindCloseFn)(TcHandle handle);
typedef TcBool(FC_PLUGIN_CALL* TcFsMkDirFn)(char* path);
typedef TcBool(FC_PLUGIN_CALL* TcFsMkDirWFn)(wchar_t* path);
typedef int(FC_PLUGIN_CALL* TcFsExecuteFileFn)(TcHwnd mainWin, char* remoteName, char* verb);
typedef int(FC_PLUGIN_CALL* TcFsExecuteFileWFn)(TcHwnd mainWin, wchar_t* remoteName, wchar_t* verb);
typedef int(FC_PLUGIN_CALL* TcFsRenMovFileFn)(char* oldName, char* newName, TcBool move, TcBool overwrite,
                                               TcRemoteInfo* remoteInfo);
typedef int(FC_PLUGIN_CALL* TcFsRenMovFileWFn)(wchar_t* oldName, wchar_t* newName, TcBool move,
                                                TcBool overwrite, TcRemoteInfo* remoteInfo);
typedef int(FC_PLUGIN_CALL* TcFsGetFileFn)(char* remoteName, char* localName, int copyFlags,
                                           TcRemoteInfo* remoteInfo);
typedef int(FC_PLUGIN_CALL* TcFsGetFileWFn)(wchar_t* remoteName, wchar_t* localName, int copyFlags,
                                            TcRemoteInfo* remoteInfo);
typedef int(FC_PLUGIN_CALL* TcFsPutFileFn)(char* localName, char* remoteName, int copyFlags);
typedef int(FC_PLUGIN_CALL* TcFsPutFileWFn)(wchar_t* localName, wchar_t* remoteName, int copyFlags);
typedef TcBool(FC_PLUGIN_CALL* TcFsDeleteFileFn)(char* remoteName);
typedef TcBool(FC_PLUGIN_CALL* TcFsDeleteFileWFn)(wchar_t* remoteName);
typedef TcBool(FC_PLUGIN_CALL* TcFsRemoveDirFn)(char* remoteName);
typedef TcBool(FC_PLUGIN_CALL* TcFsRemoveDirWFn)(wchar_t* remoteName);
typedef TcBool(FC_PLUGIN_CALL* TcFsDisconnectFn)(char* disconnectRoot);
typedef TcBool(FC_PLUGIN_CALL* TcFsDisconnectWFn)(wchar_t* disconnectRoot);
typedef TcBool(FC_PLUGIN_CALL* TcFsSetAttrFn)(char* remoteName, int newAttr);
typedef TcBool(FC_PLUGIN_CALL* TcFsSetAttrWFn)(wchar_t* remoteName, int newAttr);
typedef TcBool(FC_PLUGIN_CALL* TcFsSetTimeFn)(char* remoteName, TcFileTime* creationTime,
                                              TcFileTime* lastAccessTime, TcFileTime* lastWriteTime);
typedef TcBool(FC_PLUGIN_CALL* TcFsSetTimeWFn)(wchar_t* remoteName, TcFileTime* creationTime,
                                               TcFileTime* lastAccessTime, TcFileTime* lastWriteTime);
typedef void(FC_PLUGIN_CALL* TcFsStatusInfoFn)(char* remoteDir, int infoStartEnd, int infoOperation);
typedef void(FC_PLUGIN_CALL* TcFsStatusInfoWFn)(wchar_t* remoteDir, int infoStartEnd, int infoOperation);
typedef void(FC_PLUGIN_CALL* TcFsGetDefRootNameFn)(char* defRootName, int maxLen);
typedef int(FC_PLUGIN_CALL* TcFsExtractCustomIconFn)(char* remoteName, int extractFlags, WfxIcon* theIcon);
typedef int(FC_PLUGIN_CALL* TcFsExtractCustomIconWFn)(wchar_t* remoteName, int extractFlags, WfxIcon* theIcon);
typedef void(FC_PLUGIN_CALL* TcFsSetDefaultParamsFn)(FsDefaultParamStruct* dps);
typedef int(FC_PLUGIN_CALL* TcFsGetPreviewBitmapFn)(char* remoteName, int width, int height,
                                                     TcHbitmap* returnedBitmap);
typedef int(FC_PLUGIN_CALL* TcFsGetPreviewBitmapWFn)(wchar_t* remoteName, int width, int height,
                                                      TcHbitmap* returnedBitmap);
typedef TcBool(FC_PLUGIN_CALL* TcFsLinksToLocalFilesFn)();
typedef TcBool(FC_PLUGIN_CALL* TcFsGetLocalNameFn)(char* remoteName, int maxLen);
typedef TcBool(FC_PLUGIN_CALL* TcFsGetLocalNameWFn)(wchar_t* remoteName, int maxLen);
typedef int(FC_PLUGIN_CALL* TcFsGetBackgroundFlagsFn)();

// WFX content extension entry points. The field type (ft_*), flag
// (contflags_*) and error (ft_*) constants are shared with the WDX section.
typedef void(FC_PLUGIN_CALL* TcFsContentGetDetectStringFn)(char* detectString, int maxLen);
typedef int(FC_PLUGIN_CALL* TcFsContentGetSupportedFieldFn)(int fieldIndex, char* fieldName, char* units,
                                                             int maxLen);
typedef int(FC_PLUGIN_CALL* TcFsContentGetValueFn)(char* fileName, int fieldIndex, int unitIndex,
                                                   void* fieldValue, int maxLen, int flags);
typedef int(FC_PLUGIN_CALL* TcFsContentGetValueWFn)(wchar_t* fileName, int fieldIndex, int unitIndex,
                                                    void* fieldValue, int maxLen, int flags);
typedef void(FC_PLUGIN_CALL* TcFsContentStopGetValueFn)(char* fileName);
typedef void(FC_PLUGIN_CALL* TcFsContentStopGetValueWFn)(wchar_t* fileName);
typedef int(FC_PLUGIN_CALL* TcFsContentGetDefaultSortOrderFn)(int fieldIndex);
typedef void(FC_PLUGIN_CALL* TcFsContentPluginUnloadingFn)();
typedef int(FC_PLUGIN_CALL* TcFsContentGetSupportedFieldFlagsFn)(int fieldIndex);
typedef int(FC_PLUGIN_CALL* TcFsContentSetValueFn)(char* fileName, int fieldIndex, int unitIndex,
                                                    int fieldType, void* fieldValue, int flags);
typedef int(FC_PLUGIN_CALL* TcFsContentSetValueWFn)(wchar_t* fileName, int fieldIndex, int unitIndex,
                                                     int fieldType, void* fieldValue, int flags);
typedef TcBool(FC_PLUGIN_CALL* TcFsContentGetDefaultViewFn)(char* viewContents, char* viewHeaders,
                                                             char* viewWidths, char* viewOptions, int maxLen);
typedef TcBool(FC_PLUGIN_CALL* TcFsContentGetDefaultViewWFn)(wchar_t* viewContents, wchar_t* viewHeaders,
                                                              wchar_t* viewWidths, wchar_t* viewOptions,
                                                              int maxLen);

} // extern "C"

static_assert(sizeof(TcFileTime) == 8, "TC FILETIME size mismatch");
static_assert(sizeof(TcRect) == 16, "TC RECT size mismatch");
static_assert(sizeof(TcRemoteInfo) == 20, "TC RemoteInfoStruct size mismatch");
static_assert(sizeof(TcWin32FindDataA) == 320, "TC WIN32_FIND_DATAA size mismatch");
#if defined(_WIN32) || defined(_WIN64)
static_assert(sizeof(TcWin32FindDataW) == 592, "TC WIN32_FIND_DATAW size mismatch");
#endif

} // namespace fc::win
