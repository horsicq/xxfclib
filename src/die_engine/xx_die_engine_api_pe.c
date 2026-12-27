/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_die_engine_api_pe.c - PE script API dispatch and inspection helpers. */

#include "xx_die_engine_api_internal.h"
#include "xxfclib/formats/executable/pe/xx_pe_unwind_validate.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/global/xx_global.h"
#include "../regex/xx_regex_die.h"
#include "xxfclib/regex/xx_regex.h"
#include "../formats/xx_executable_inspect_internal.h"
#include "xxfclib/formats/executable/dotnet/xx_dotnet_reader.h"

static const char *section_name(DieEngine *pEngine, int nNumber, char *pBuffer)
{
    int i;
    size_t nLength = 0;
    pBuffer[0] = 0;
    if ((!pEngine->bHasPE) || (nNumber < 0) || (nNumber >= pEngine->pe.nSectionCount)) {
        return pBuffer;
    }

    /* Check for COFF long section name: starts with '/' followed by decimal offset */
    if (pEngine->pe.pSections[nNumber].sName[0] == '/' && pEngine->pe.pSections[nNumber].sName[1] >= '0' && pEngine->pe.pSections[nNumber].sName[1] <= '9') {
        int64_t nOffset = (int64_t)pEngine->pe.nPointerToSymbolTable + (int64_t)pEngine->pe.nNumberOfSymbols * 18;
        if (nOffset > 0) {
            uint32_t nStrTableSize = xx_exec_u32(pEngine->pe.pInput, nOffset, false);
            if (nStrTableSize >= 4) {
                int64_t nStrOffset = 0;
                for (i = 1; i < 8 && pEngine->pe.pSections[nNumber].sName[i] >= '0' && pEngine->pe.pSections[nNumber].sName[i] <= '9'; i++) {
                    nStrOffset = nStrOffset * 10 + (pEngine->pe.pSections[nNumber].sName[i] - '0');
                }
                if (nStrOffset >= 4 && nStrOffset < (int64_t)nStrTableSize) {
                    char temp[256];
                    size_t to_read = (size_t)(nStrTableSize - nStrOffset);
                    if (to_read > sizeof(temp) - 1) to_read = sizeof(temp) - 1;
                    if (xx_exec_read(pEngine->pe.pInput, nOffset + nStrOffset, temp, to_read)) {
                        temp[to_read] = '\0';
                        size_t str_len = xx_rt_strlen(temp);
                        if (str_len > 0) {
                            xx_rt_memcpy(pBuffer, temp, str_len + 1);
                            return pBuffer;
                        }
                    }
                }
            }
        }
    }

    /* xx_pe_inspection reads the eight-byte field as Latin-1, while JS strings and the
     * console output use UTF-8. A raw high byte is not a UTF-8 character. */
    for (i = 0; (i < 8) && pEngine->pe.pSections[nNumber].sName[i]; i++) {
        unsigned char nChar = (unsigned char)pEngine->pe.pSections[nNumber].sName[i];
        if (nChar >= 0x80) {
            pBuffer[nLength++] = (char)(0xC0 | (nChar >> 6));
            pBuffer[nLength++] = (char)(0x80 | (nChar & 0x3F));
        } else {
            pBuffer[nLength++] = (char)nChar;
        }
    }
    pBuffer[nLength] = 0;
    return pBuffer;
}

/* XBinary::_processMemoryMap numbers a memory record by the position of its
 * file part after std::sort by virtual address (header first, then the
 * sections), not by the section-table index. The two differ when the table is
 * not in ascending address order or holds a section at RVA 0, and the
 * *Section() functions of PE_Script return that position less one.
 * (Equal addresses keep table order: the sort is stable for the usual small
 * part counts.) */
static int pe_section_number(const xx_pe_inspection *pPE, const xx_memory_record *pRecord)
{
    int nIndex;
    int nRank = 0;
    int i;
    if (!pRecord || pRecord->file_part_number <= 0) return 0;
    nIndex = pRecord->file_part_number - 1;
    if (pRecord->file_part != XX_FILE_PART_SECTION || nIndex >= pPE->nSectionCount) return nIndex;
    for (i = 0; i < pPE->nSectionCount; i++) {
        if (pPE->pSections[i].nVirtualAddress < pPE->pSections[nIndex].nVirtualAddress ||
            (pPE->pSections[i].nVirtualAddress == pPE->pSections[nIndex].nVirtualAddress && i < nIndex)) {
            nRank++;
        }
    }
    return nRank;
}

static int pe_directory_section(DieEngine *pEngine, int nDirectory)
{
    const xx_memory_record *pRecord;
    if (!pEngine->bHasPE) {
        return -1;
    }

    if (pEngine->pe.pDirRVA[nDirectory] == 0) {
        return -1;
    }

    pRecord = xx_memory_map_record_by_address(&pEngine->pe.map, pEngine->pe.nImageBase + pEngine->pe.pDirRVA[nDirectory]);
    return pe_section_number(&pEngine->pe, pRecord);
}

/* PE image types, mirroring xx_pe_inspection::getType() / xx_pe_inspection::typeIdToString(). */
typedef enum {
    PETYPE_APPLICATION = 0,
    PETYPE_XBOX_APPLICATION,
    PETYPE_EFI_APPLICATION,
    PETYPE_GUI,
    PETYPE_CE_GUI,
    PETYPE_CONSOLE,
    PETYPE_DLL,
    PETYPE_DRIVER,
    PETYPE_NATIVE,
    PETYPE_EFI_RUNTIMEDRIVER,
    PETYPE_EFI_BOOTSERVICEDRIVER
} PEType;

static int pe_imports_ntdll(xx_pe_inspection *pPE)
{
    int i = 0;

    for (i = 0; i < pPE->nImportCount; i++) {
        if (cd_stricmp_ascii(pPE->pImports[i].pName, "ntdll.dll") == 0) {
            return 1;
        }
    }

    return 0;
}

static PEType pe_type(xx_pe_inspection *pPE)
{
    PEType result = PETYPE_APPLICATION;

    switch (pPE->nSubsystem) {
        case 1:
        case 8: result = pe_imports_ntdll(pPE) ? PETYPE_NATIVE : PETYPE_DRIVER; break;
        case 3:
        case 5:
        case 7: result = PETYPE_CONSOLE; break;
        case 2: result = PETYPE_GUI; break;
        case 9: result = PETYPE_CE_GUI; break;
        case 14: result = PETYPE_XBOX_APPLICATION; break;
        case 10: result = PETYPE_EFI_APPLICATION; break;
        case 11: result = PETYPE_EFI_BOOTSERVICEDRIVER; break;
        case 12: result = PETYPE_EFI_RUNTIMEDRIVER; break;
        default: break;
    }

    if ((result != PETYPE_DRIVER) && (pPE->nCharacteristics & 0x2000)) {
        result = PETYPE_DLL;
    }

    return result;
}

static const char *pe_type_name(PEType type)
{
    switch (type) {
        case PETYPE_APPLICATION: return "Application";
        case PETYPE_XBOX_APPLICATION: return "XBOX Application";
        case PETYPE_EFI_APPLICATION: return "EFI Application";
        case PETYPE_GUI: return "GUI";
        case PETYPE_CE_GUI: return "CE GUI";
        case PETYPE_CONSOLE: return "Console";
        case PETYPE_DLL: return "DLL";
        case PETYPE_DRIVER: return "Driver";
        case PETYPE_NATIVE: return "Native";
        case PETYPE_EFI_RUNTIMEDRIVER: return "EFI Runtime driver";
        case PETYPE_EFI_BOOTSERVICEDRIVER: return "EFI Boot service driver";
        default: break;
    }

    return "Unknown";
}

static const char *version_value(DieEngine *pEngine, const char *pKey)
{
    int i = 0;

    if (!pEngine->bHasPE) {
        return "";
    }

    for (i = 0; i < pEngine->pe.nVersionCount; i++) {
        if (x_strcmp(pEngine->pe.pVersionRecords[i].pKey, pKey) == 0) {
            return pEngine->pe.pVersionRecords[i].pValue;
        }
    }

    return "";
}

static cd_u64 image_file_header_value(xx_pe_inspection *pPE, const char *pKey)
{
    if (x_strcmp(pKey, "Machine") == 0) return pPE->nMachine;
    if (x_strcmp(pKey, "NumberOfSections") == 0) return pPE->nNumberOfSections;
    if (x_strcmp(pKey, "TimeDateStamp") == 0) return pPE->nTimeDateStamp;
    if (x_strcmp(pKey, "PointerToSymbolTable") == 0) return pPE->nPointerToSymbolTable;
    if (x_strcmp(pKey, "NumberOfSymbols") == 0) return pPE->nNumberOfSymbols;
    if (x_strcmp(pKey, "SizeOfOptionalHeader") == 0) return pPE->nSizeOfOptionalHeader;
    if (x_strcmp(pKey, "Characteristics") == 0) return pPE->nCharacteristics;

    return 0;
}

/* XPE keeps zero alignments as one for scripts. The inspection uses loader defaults. */
static cd_u32 script_alignment(xx_pe_inspection *pe, bool file)
{
    cd_u32 value = xx_exec_u32(pe->pInput, pe->nLfanew + 24 + (file ? 36 : 32), false);
    return value ? value : 1;
}

static cd_u64 image_optional_header_value(xx_pe_inspection *pPE, const char *pKey)
{
    if (x_strcmp(pKey, "Magic") == 0) return pPE->nMagic;
    if (x_strcmp(pKey, "MajorLinkerVersion") == 0) return pPE->nMajorLinkerVersion;
    if (x_strcmp(pKey, "MinorLinkerVersion") == 0) return pPE->nMinorLinkerVersion;
    if (x_strcmp(pKey, "SizeOfCode") == 0) return pPE->nSizeOfCode;
    if (x_strcmp(pKey, "SizeOfInitializedData") == 0) return pPE->nSizeOfInitializedData;
    if (x_strcmp(pKey, "SizeOfUninitializedData") == 0) return pPE->nSizeOfUninitializedData;
    if (x_strcmp(pKey, "AddressOfEntryPoint") == 0) return pPE->nAddressOfEntryPoint;
    if (x_strcmp(pKey, "BaseOfCode") == 0) return pPE->nBaseOfCode;
    if (x_strcmp(pKey, "BaseOfData") == 0) return pPE->nBaseOfData;
    if (x_strcmp(pKey, "ImageBase") == 0) return pPE->nImageBase;
    if (x_strcmp(pKey, "SectionAlignment") == 0) return script_alignment(pPE, false);
    if (x_strcmp(pKey, "FileAlignment") == 0) return script_alignment(pPE, true);
    if (x_strcmp(pKey, "MajorOperatingSystemVersion") == 0) return pPE->nMajorOperatingSystemVersion;
    if (x_strcmp(pKey, "MinorOperatingSystemVersion") == 0) return pPE->nMinorOperatingSystemVersion;
    if (x_strcmp(pKey, "MajorImageVersion") == 0) return pPE->nMajorImageVersion;
    if (x_strcmp(pKey, "MinorImageVersion") == 0) return pPE->nMinorImageVersion;
    if (x_strcmp(pKey, "MajorSubsystemVersion") == 0) return pPE->nMajorSubsystemVersion;
    if (x_strcmp(pKey, "MinorSubsystemVersion") == 0) return pPE->nMinorSubsystemVersion;
    if (x_strcmp(pKey, "Win32VersionValue") == 0) return pPE->nWin32VersionValue;
    if (x_strcmp(pKey, "SizeOfImage") == 0) return pPE->nSizeOfImage;
    if (x_strcmp(pKey, "SizeOfHeaders") == 0) return pPE->nSizeOfHeaders;
    if (x_strcmp(pKey, "CheckSum") == 0) return pPE->nCheckSum;
    if (x_strcmp(pKey, "Subsystem") == 0) return pPE->nSubsystem;
    if (x_strcmp(pKey, "DllCharacteristics") == 0) return pPE->nDllCharacteristics;
    if (x_strcmp(pKey, "SizeOfStackReserve") == 0) return pPE->nSizeOfStackReserve;
    if (x_strcmp(pKey, "SizeOfStackCommit") == 0) return pPE->nSizeOfStackCommit;
    if (x_strcmp(pKey, "SizeOfHeapReserve") == 0) return pPE->nSizeOfHeapReserve;
    if (x_strcmp(pKey, "SizeOfHeapCommit") == 0) return pPE->nSizeOfHeapCommit;
    if (x_strcmp(pKey, "LoaderFlags") == 0) return pPE->nLoaderFlags;
    if (x_strcmp(pKey, "NumberOfRvaAndSizes") == 0) return pPE->nNumberOfRvaAndSizes;

    return 0;
}

static const ApiEntry g_pe_api_table[] = {{"getNumberOfSections", A_getNumberOfSections, 0},
                                          {"getSectionName", A_getSectionName, 1},
                                          {"getSectionVirtualSize", A_getSectionVirtualSize, 1},
                                          {"getSectionVirtualAddress", A_getSectionVirtualAddress, 1},
                                          {"getSectionFileSize", A_getSectionFileSize, 1},
                                          {"getSectionFileOffset", A_getSectionFileOffset, 1},
                                          {"getSectionCharacteristics", A_getSectionCharacteristics, 1},
                                          {"getNumberOfResources", A_getNumberOfResources, 0},
                                          {"isSectionNamePresent", A_isSectionNamePresent, 1},
                                          {"isNET", A_isNET, 0},
                                          {"isNet", A_isNET, 0},
                                          {"isPE32", A_isPE32, 0},
                                          {"isPEPlus", A_isPEPlus, 0},
                                          {"getGeneralOptions", A_getGeneralOptions, 0},
                                          {"getResourceIdByNumber", A_getResourceIdByNumber, 1},
                                          {"getResourceNameByNumber", A_getResourceNameByNumber, 1},
                                          {"getResourceOffsetByNumber", A_getResourceOffsetByNumber, 1},
                                          {"getResourceSizeByNumber", A_getResourceSizeByNumber, 1},
                                          {"getResourceTypeByNumber", A_getResourceTypeByNumber, 1},
                                          {"isNETStringPresent", A_isNetObjectPresent, 1},
                                          {"isNetObjectPresent", A_isNetObjectPresent, 1},
                                          {"isNetStringPresent", A_isNetObjectPresent, 1},
                                          {"isNETUnicodeStringPresent", A_isNetUStringPresent, 1},
                                          {"isCompressedBat2Exe", A_isCompressedBat2Exe, 0}, {"isNetUStringPresent", A_isNetUStringPresent, 1},
                                          {"isNetUnicodeStringPresent", A_isNetUStringPresent, 1},
                                          {"isNetGlobalCctorPresent", A_isNetGlobalCctorPresent, 0},
                                          {"isNetTypePresent", A_isNetTypePresent, 2},
                                          {"isNetMethodPresent", A_isNetMethodPresent, 3},
                                          {"getNumberOfNetMethods", A_getNumberOfNetMethods, 0},
                                          {"getNetMethodInfo", A_getNetMethodInfo, 1},
                                          {"getNetUserString", A_getNetUserString, 1},
                                          {"isNetMethodCalledBy", A_isNetMethodCalledBy, 2},
                                          {"isNetFieldPresent", A_isNetFieldPresent, 3},
                                          {"findSignatureInBlob_NET", A_findSignatureInBlob_NET, 1},
                                          {"isSignatureInBlobPresent_NET", A_isSignatureInBlobPresent_NET, 1},
                                          {"getNetModuleName", A_getNetModuleName, 0},
                                          {"getNetAssemblyName", A_getNetAssemblyName, 0},
                                          {"getNetVersion", A_getNETVersion, 0},
                                          {"getNumberOfImports", A_getNumberOfImports, 0},
                                          {"getImportLibraryName", A_getImportLibraryName, 1},
                                          {"isLibraryPresent", A_isLibraryPresent, 2},
                                          {"isLibraryFunctionPresent", A_isLibraryFunctionPresent, 2},
                                          {"isFunctionPresent", A_isFunctionPresent, 1},
                                          {"getImportFunctionName", A_getImportFunctionName, 2},
                                          {"getImportSection", A_getImportSection, 0},
                                          {"getExportSection", A_getExportSection, 0},
                                          {"getResourceSection", A_getResourceSection, 0},
                                          {"getEntryPointSection", A_getEntryPointSection, 0},
                                          {"getRelocsSection", A_getRelocsSection, 0},
                                          {"getTLSSection", A_getTLSSection, 0},
                                          {"getMajorLinkerVersion", A_getMajorLinkerVersion, 0},
                                          {"getMinorLinkerVersion", A_getMinorLinkerVersion, 0},
                                          {"getManifest", A_getManifest, 0},
                                          {"getVersionStringInfo", A_getVersionStringInfo, 1},
                                          {"getNumberOfImportThunks", A_getNumberOfImportThunks, 1},
                                          {"getResourceNameOffset", A_getResourceNameOffset, 1},
                                          {"isResourceNamePresent", A_isResourceNamePresent, 1},
                                          {"isResourceGroupNamePresent", A_isResourceGroupNamePresent, 1},
                                          {"isResourceGroupIdPresent", A_isResourceGroupIdPresent, 1},
                                          {"getCompilerVersion", A_getCompilerVersion, 0},
                                          {"isConsole", A_isConsole, 0},
                                          {"isSignedFile", A_isSignedFile, 0},
                                          {"getSectionNameCollision", A_getSectionNameCollision, 2},
                                          {"isAmd64UnwindMetadataValid", A_isAmd64UnwindMetadataValid, 0},
                                          {"getAmd64UnwindError", A_getAmd64UnwindError, 0},
                                          {"getSectionNumberExp", A_getSectionNumberExp, 1},
                                          {"_isSectionNamePresentExp", A__isSectionNamePresentExp, 1},
                                          {"getSectionNumber", A_getSectionNumber, 1},
                                          {"isDll", A_isDll, 0},
                                          {"isDriver", A_isDriver, 0},
                                          {"getNETVersion", A_getNETVersion, 0},
                                          {"compareEP_NET", A_compareEP_NET, 2},
                                          {"getSizeOfCode", A_getSizeOfCode, 0},
                                          {"getSizeOfUninitializedData", A_getSizeOfUninitializedData, 0},
                                          {"getPEFileVersion", A_getPEFileVersion, 1},
                                          {"getFileVersion", A_getFileVersion, 0},
                                          {"getFileVersionMS", A_getFileVersionMS, 0},
                                          {"calculateSizeOfHeaders", A_calculateSizeOfHeaders, 0},
                                          {"isExportFunctionPresent", A_isExportFunctionPresent, 1},
                                          {"getNumberOfExportFunctions", A_getNumberOfExportFunctions, 0},
                                          {"getNumberOfExports", A_getNumberOfExportFunctions, 0},
                                          {"getExportFunctionName", A_getExportFunctionName, 1},
                                          {"getExportNameByNumber", A_getExportFunctionName, 1},
                                          {"getNextNamedExportFunctionIndex", A_getNextNamedExportFunctionIndex, 1},
                                          {"isExportPresent", A_isExportPresent, 0},
                                          {"isTLSPresent", A_isTLSPresent, 0},
                                          {"isImportPresent", A_isImportPresent, 0},
                                          {"isResourcesPresent", A_isResourcesPresent, 0},
                                          {"getImportHash32", A_getImportHash32, 0},
                                          {"getImportHash64", A_getImportHash64, 0},
                                          {"isImportPositionHashPresent", A_isImportPositionHashPresent, 2},
                                          {"getImageFileHeader", A_getImageFileHeader, 1},
                                          {"getImageOptionalHeader", A_getImageOptionalHeader, 1},
                                          {"getNumberOfDebugDataRecords", A_getNumberOfDebugDataRecords, 0},
                                          {"getDebugDataType", A_getDebugDataType, 1},
                                          {"getDebugDataOffset", A_getDebugDataOffset, 1},
                                          {"getDebugDataSize", A_getDebugDataSize, 1},
                                          {NULL, A_NONE, 0}};

/* ------------------------------------------ entry point flow of the heuristics
 *
 * Native versions of small helpers that __GenericHeuristicAnalysis_By_DosX
 * defines for itself and calls for every instruction it walks over. The script
 * keeps its own versions for engines without these; both must agree. A helper
 * whose name starts with "quick" settles the common cases and returns undefined
 * for the rest, which the script then works out. */

static bool ep_is(JSVal value, const char *pText)
{
    size_t nSize = xx_rt_strlen(pText);
    return value.tag == JT_STR && value.u.s->nSize == nSize && xx_rt_memcmp(value.u.s->pData, pText, nSize) == 0;
}

static bool ep_is_any(JSVal value, const char *const *ppTexts)
{
    for (; *ppTexts; ppTexts++) {
        if (ep_is(value, *ppTexts)) return true;
    }
    return false;
}

static char ep_upper(char c)
{
    return (c >= 'a' && c <= 'z') ? (char)(c - 32) : c;
}

static bool ep_is_alnum(char c)
{
    c = ep_upper(c);
    return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

/* /^pText/i; the length matched, or 0 */
static size_t ep_starts(const char *p, size_t n, const char *pText)
{
    size_t i;
    for (i = 0; pText[i]; i++) {
        if (i >= n || ep_upper(p[i]) != pText[i]) return 0;
    }
    return i;
}

/* /^(?:XOR|SUB|CMP) ([A-Z][A-Z0-9]*), \1$/i */
static bool ep_is_self_operation(JSVal instruction)
{
    const char *p;
    size_t n, i, nRegister;

    if (instruction.tag != JT_STR) return false;
    p = instruction.u.s->pData;
    n = instruction.u.s->nSize;
    if (!ep_starts(p, n, "XOR ") && !ep_starts(p, n, "SUB ") && !ep_starts(p, n, "CMP ")) return false;
    p += 4;
    n -= 4;
    if (n < 4 || (n & 1)) return false;
    nRegister = (n - 2) / 2;
    if (p[nRegister] != ',' || p[nRegister + 1] != ' ' || ep_upper(p[0]) < 'A' || ep_upper(p[0]) > 'Z') return false;
    for (i = 0; i < nRegister; i++) {
        if (!ep_is_alnum(p[i]) || ep_upper(p[i]) != ep_upper(p[nRegister + 2 + i])) return false;
    }
    return true;
}

/* /^J[A-Z]+$/ */
static bool ep_is_jump(JSVal opCode)
{
    size_t i;
    if (opCode.tag != JT_STR || opCode.u.s->nSize < 2 || opCode.u.s->pData[0] != 'J') return false;
    for (i = 1; i < opCode.u.s->nSize; i++) {
        if (opCode.u.s->pData[i] < 'A' || opCode.u.s->pData[i] > 'Z') return false;
    }
    return true;
}

static const char *const g_ep_flags_kept[] = {"MOV",   "MOVABS",    "MOVSX",     "MOVSXD", "MOVZX", "LEA",    "PUSH",   "POP",   "NOP",
                                              "FNOP",  "PAUSE",     "XCHG",      "NOT",    "BSWAP", "LOOP",   "LOOPE",  "LOOPNE", "LOOPNZ",
                                              "LOOPZ", "ENDBR32",   "ENDBR64",   NULL};
static const char *const g_ep_zero_kept[] = {"ROL", "ROR", "RCL", "RCR", "CLC", "STC", "CMC", NULL};
static const char *const g_ep_carry_kept[] = {"INC", "DEC", NULL};
static const char *const g_ep_stack_moves[] = {"CALL",  "CALLF", "PUSH",  "PUSHA", "PUSHAL", "PUSHAD", "PUSHF", "PUSHFD", "PUSHFQ", "POP",   "POPA", "POPAL",
                                               "POPAD", "POPF",  "POPFD", "POPFQ", "RET",    "RETF",   "RETN",  "ENTER",  "LEAVE",  NULL};

static JSVal ep_arg(int nArgc, JSVal *pArgv, int nIndex)
{
    return nIndex < nArgc ? pArgv[nIndex] : js_undefined();
}

/* 1 - flag, or -1 when it is unknown */
static JSVal ep_inverted(JSVal flag)
{
    double n = flag.tag == JT_NUM ? flag.u.n : 0;
    if (flag.tag != JT_NUM) return js_undefined();
    return js_num(n == -1 ? -1 : 1 - n);
}

static JSVal ep_advance_zero_flag(JSCtx *pCtx, JSVal thisVal, int nArgc, JSVal *pArgv, void *pUser)
{
    JSVal opCode = ep_arg(nArgc, pArgv, 1);
    (void)pCtx;
    (void)thisVal;
    (void)pUser;
    if (ep_is_self_operation(ep_arg(nArgc, pArgv, 0))) return js_num(1);
    if (ep_is_jump(opCode) || ep_is_any(opCode, g_ep_flags_kept) || ep_is_any(opCode, g_ep_zero_kept)) return js_dup(ep_arg(nArgc, pArgv, 2));
    return js_num(-1);
}

static JSVal ep_advance_carry_flag(JSCtx *pCtx, JSVal thisVal, int nArgc, JSVal *pArgv, void *pUser)
{
    JSVal opCode = ep_arg(nArgc, pArgv, 1), flag = ep_arg(nArgc, pArgv, 2);
    (void)pCtx;
    (void)thisVal;
    (void)pUser;
    if (ep_is(opCode, "CLC")) return js_num(0);
    if (ep_is(opCode, "STC")) return js_num(1);
    if (ep_is(opCode, "CMC")) return ep_inverted(flag);
    if (ep_is_self_operation(ep_arg(nArgc, pArgv, 0))) return js_num(0);
    if (ep_is_jump(opCode) || ep_is_any(opCode, g_ep_flags_kept) || ep_is_any(opCode, g_ep_carry_kept)) return js_dup(flag);
    return js_num(-1);
}

static JSVal ep_known_branch_result(JSCtx *pCtx, JSVal thisVal, int nArgc, JSVal *pArgv, void *pUser)
{
    JSVal opCode = ep_arg(nArgc, pArgv, 0), zero = ep_arg(nArgc, pArgv, 1), carry = ep_arg(nArgc, pArgv, 2);
    bool bZero = zero.tag == JT_NUM, bCarry = carry.tag == JT_NUM;
    char c;
    (void)pCtx;
    (void)thisVal;
    (void)pUser;

    if (opCode.tag != JT_STR || !opCode.u.s->nSize) return js_num(-1);
    c = opCode.u.s->pData[0];
    if (c == 'J') {
        if (ep_is(opCode, "JE") || ep_is(opCode, "JZ")) return js_dup(zero);
        if (ep_is(opCode, "JNE") || ep_is(opCode, "JNZ")) return ep_inverted(zero);
        if (ep_is(opCode, "JB") || ep_is(opCode, "JC") || ep_is(opCode, "JNAE")) return js_dup(carry);
        if (ep_is(opCode, "JAE") || ep_is(opCode, "JNB") || ep_is(opCode, "JNC")) return ep_inverted(carry);
        if (ep_is(opCode, "JA") || ep_is(opCode, "JNBE") || ep_is(opCode, "JBE") || ep_is(opCode, "JNA")) {
            int bAbove = ep_is(opCode, "JA") || ep_is(opCode, "JNBE");
            if ((bZero && zero.u.n == 1) || (bCarry && carry.u.n == 1)) return js_num(!bAbove);
            return js_num(bZero && zero.u.n == 0 && bCarry && carry.u.n == 0 ? bAbove : -1);
        }
        if (bZero && zero.u.n == 1) {
            if (ep_is(opCode, "JG") || ep_is(opCode, "JNLE")) return js_num(0);
            if (ep_is(opCode, "JLE") || ep_is(opCode, "JNG")) return js_num(1);
        }
    } else if (c == 'L' && bZero) {
        if (zero.u.n == 0 && (ep_is(opCode, "LOOPE") || ep_is(opCode, "LOOPZ"))) return js_num(0);
        if (zero.u.n == 1 && (ep_is(opCode, "LOOPNE") || ep_is(opCode, "LOOPNZ"))) return js_num(0);
    }
    return js_num(-1);
}

static JSVal ep_asm_op_code(JSCtx *pCtx, JSVal thisVal, int nArgc, JSVal *pArgv, void *pUser)
{
    JSVal instruction = ep_arg(nArgc, pArgv, 0);
    const char *p;
    size_t n = 0;
    (void)thisVal;
    (void)pUser;

    if (instruction.tag != JT_STR) return js_undefined();
    p = instruction.u.s->pData;
    while (n < instruction.u.s->nSize && p[n] != ' ') n++;
    if (n == 5 && xx_rt_memcmp(p, "LCALL", 5) == 0) return js_str(pCtx, "CALL");
    if (n == 4 && xx_rt_memcmp(p, "LJMP", 4) == 0) return js_str(pCtx, "JMP");
    if (n == 4 && xx_rt_memcmp(p, "LRET", 4) == 0) return js_str(pCtx, "RETF");
    return n == instruction.u.s->nSize ? js_dup(instruction) : js_strn(pCtx, p, n);
}

static int pe_range_section(DieEngine *pEngine, double nAddress, double nSize, uint32_t nFlags, bool bFileBacked, double *pOffset)
{
    const xx_pe_inspection *pPE = &pEngine->pe;
    double nBase = (double)pEngine->pMap->module_address, nRva = nAddress - nBase;
    int i;

    if (!pEngine->bHasPE || !(nAddress >= nBase) || !(nSize > 0) || !(nAddress + nSize > nAddress)) return -1;
    for (i = 0; i < pPE->nSectionCount; i++) {
        double nInside = nRva - (double)pPE->pSections[i].nVirtualAddress;

        double nExtent = (double)pPE->pSections[i].nSizeOfRawData;
        if (!bFileBacked && nExtent < pPE->pSections[i].nVirtualSize) nExtent = pPE->pSections[i].nVirtualSize;
        if (nInside >= 0 && nInside + nSize <= nExtent && ((uint32_t)pPE->pSections[i].nCharacteristics & nFlags) == nFlags) {
            double nOffset = (double)pPE->pSections[i].nPointerToRawData + nInside;

            if (!bFileBacked) return i;
            if (pOffset) *pOffset = nOffset;
            return nOffset + nSize <= (double)xx_io_total_size(pEngine->device) &&
                   (double)xx_memory_map_address_to_offset_ex(pEngine->pMap, (cd_u64)(cd_i64)nAddress, XX_MEMORY_MAP_LOOKUP_LAST_PHYSICAL) == nOffset &&
                   (double)xx_memory_map_address_to_offset_ex(pEngine->pMap, (cd_u64)(cd_i64)(nAddress + nSize - 1), XX_MEMORY_MAP_LOOKUP_LAST_PHYSICAL) == nOffset + nSize - 1 ? i : -1;
        }
    }
    return -1;
}

static bool ep_range_file_backed(DieEngine *pEngine, double nAddress, double nSize, uint32_t nFlags)
{
    return pe_range_section(pEngine, nAddress, nSize, nFlags, true, NULL) >= 0;
}

static JSVal pe_map_virtual_range(JSCtx *pCtx, JSVal thisVal, int nArgc, JSVal *pArgv, void *pUser)
{
    const double maxSafe = 9007199254740991.0;
    DieEngine *pEngine = engine_of(pCtx);
    double nOffset = 0;
    int nSection;
    JSVal result;
    (void)thisVal;
    (void)pUser;

    if (nArgc < 4 || !script_integer(pArgv[0], 0, maxSafe) || !script_integer(pArgv[1], 1, maxSafe) ||
        !script_integer(pArgv[2], 0, UINT32_MAX) || pArgv[3].tag != JT_BOOL || pArgv[1].u.n - 1 > maxSafe - pArgv[0].u.n ||
        xx_pd_is_stopped(pEngine->pd)) return js_null();
    nSection = pe_range_section(pEngine, pArgv[0].u.n, pArgv[1].u.n, (cd_u32)pArgv[2].u.n, pArgv[3].u.b, &nOffset);
    if (nSection < 0) return js_null();
    result = js_new_object(pCtx);
    if (pArgv[3].u.b) js_set(pCtx, result, "fileOffset", js_num(nOffset));
    js_set(pCtx, result, "sectionIndex", js_num(nSection));
    return result;
}

static JSVal ep_is_range_file_backed(JSCtx *pCtx, JSVal thisVal, int nArgc, JSVal *pArgv, void *pUser)
{
    cd_u32 nFlags = 0;
    (void)thisVal;
    (void)pUser;

    if (nArgc < 2 || pArgv[0].tag != JT_NUM || pArgv[1].tag != JT_NUM) return js_bool(0);
    if (nArgc > 2) nFlags = (cd_u32)arg_i64(pCtx, nArgc, pArgv, 2, 0);
    return js_bool(ep_range_file_backed(engine_of(pCtx), pArgv[0].u.n, pArgv[1].u.n, nFlags));
}

static JSVal ep_is_native_near_transfer(JSCtx *pCtx, JSVal thisVal, int nArgc, JSVal *pArgv, void *pUser)
{
    static const char *const aLoops[] = {"LOOP", "LOOPE", "LOOPNE", "LOOPNZ", "LOOPZ", NULL};
    DieEngine *pEngine = engine_of(pCtx);
    JSVal instruction = ep_arg(nArgc, pArgv, 1), opCode;
    JSStr token;
    bool bCall, bReturn, bWord = false;
    cd_i64 nOffset;
    int i, nLength;
    size_t n = 0;
    (void)thisVal;
    (void)pUser;

    if (nArgc < 3 || pArgv[0].tag != JT_NUM || instruction.tag != JT_STR || pArgv[2].tag != JT_NUM) return js_bool(0);
    while (n < instruction.u.s->nSize && instruction.u.s->pData[n] != ' ') n++;
    /* The first word only; far transfers start with L and are none of these. */
    token = *instruction.u.s;
    token.nSize = n;
    opCode = instruction;
    opCode.u.s = &token;
    bCall = ep_is(opCode, "CALL");
    bReturn = ep_is(opCode, "RET") || ep_is(opCode, "RETN");
    if (!bCall && !bReturn && !ep_is_any(opCode, aLoops) && (!ep_is_jump(opCode) || ep_starts(token.pData, n, "JMPF"))) return js_bool(0);
    if (!(pArgv[2].u.n >= 1 && pArgv[2].u.n <= 15) || !ep_range_file_backed(pEngine, pArgv[0].u.n, pArgv[2].u.n, 0x20000000u)) return js_bool(0);
    if (pEngine->pe.nMachine != 0x14C) return js_bool(1);

    nOffset = xx_memory_map_address_to_offset_ex(pEngine->pMap, (cd_u64)(cd_i64)pArgv[0].u.n, XX_MEMORY_MAP_LOOKUP_LAST_PHYSICAL);
    nLength = (int)pArgv[2].u.n;
    if ((double)nLength < pArgv[2].u.n) nLength++;
    for (i = 0; i < nLength; i++) {
        unsigned nByte = xx_io_get_u8(pEngine->device, nOffset + i);

        if (nByte == 0x66) {
            bWord = true;
            continue;
        }
        if (nByte == 0xF2 || nByte == 0xF3 || nByte == 0x2E || nByte == 0x36 || nByte == 0x3E || nByte == 0x26 || (nByte >= 0x64 && nByte <= 0x65) || nByte == 0x67) continue;
        if (bCall) return js_bool(!bWord && (nByte == 0xE8 || nByte == 0xFF));
        if (bReturn) return js_bool(!bWord && (nByte == 0xC2 || nByte == 0xC3));
        if (nByte == 0xEB || (nByte >= 0xE0 && nByte <= 0xE3) || (nByte >= 0x70 && nByte <= 0x7F) || nByte == 0xE9 || nByte == 0xFF) return js_bool(!bWord);
        if (nByte == 0x0F && (double)(i + 1) < pArgv[2].u.n) {
            nByte = xx_io_get_u8(pEngine->device, nOffset + i + 1);
            return js_bool(!bWord && nByte >= 0x80 && nByte <= 0x8F);
        }
        return js_bool(0);
    }
    return js_bool(0);
}

/* Whether some [...] holds one name or number: the only operands the script's
 * expressions for a null access accept. */
static bool ep_has_plain_address(const char *p, size_t n)
{
    size_t i, j;
    for (i = 0; i < n; i++) {
        if (p[i] != '[') continue;
        for (j = i + 1; j < n && ep_is_alnum(p[j]); j++) {
        }
        if (j < n && p[j] == ']') return true;
    }
    return false;
}

/* (instruction, opCode, isStackPointerZero, knownAddresses) */
static JSVal ep_quick_proven_faulting(JSCtx *pCtx, JSVal thisVal, int nArgc, JSVal *pArgv, void *pUser)
{
    JSVal instruction = ep_arg(nArgc, pArgv, 0), opCode = ep_arg(nArgc, pArgv, 1);
    (void)pCtx;
    (void)thisVal;
    (void)pUser;

    if (instruction.tag != JT_STR || opCode.tag != JT_STR || ep_has_plain_address(instruction.u.s->pData, instruction.u.s->nSize)) return js_undefined();
    if ((jsv_to_bool(ep_arg(nArgc, pArgv, 2)) || jsv_to_bool(ep_arg(nArgc, pArgv, 3))) &&
        (ep_is(opCode, "DIV") || ep_is(opCode, "IDIV") || ep_is_any(opCode, g_ep_stack_moves))) {
        return js_undefined();
    }
    return js_bool(0);
}

/* An instruction that names the stack pointer and may make it zero. */
static bool ep_may_zero_stack_pointer(const char *p, size_t n, bool bKnownValues)
{
    static const char *const aOperations[] = {"MOV ", "MOVABS ", "AND ", "XOR ", "SUB "};
    size_t i, nStart = 0;

    if (bKnownValues && (ep_starts(p, n, "MOV ") || ep_starts(p, n, "XCHG "))) return true;
    for (i = 0; i < sizeof(aOperations) / sizeof(aOperations[0]) && !nStart; i++) nStart = ep_starts(p, n, aOperations[i]);
    if (!nStart || (!ep_starts(p + nStart, n - nStart, "ESP, ") && !ep_starts(p + nStart, n - nStart, "RSP, "))) return false;
    nStart += 5;
    return nStart < n && (p[nStart] == '0' || ep_starts(p + nStart, n - nStart, "ESP") || ep_starts(p + nStart, n - nStart, "RSP"));
}

/* (instruction, opCode, isZero, knownAddresses) */
static JSVal ep_quick_stack_pointer_zero(JSCtx *pCtx, JSVal thisVal, int nArgc, JSVal *pArgv, void *pUser)
{
    JSVal instruction = ep_arg(nArgc, pArgv, 0), opCode = ep_arg(nArgc, pArgv, 1), zero = ep_arg(nArgc, pArgv, 2);
    const char *p;
    size_t i, n;
    (void)pCtx;
    (void)thisVal;
    (void)pUser;

    if (instruction.tag != JT_STR || zero.tag != JT_BOOL) return js_undefined();
    p = instruction.u.s->pData;
    n = instruction.u.s->nSize;
    /* Nothing but these moves and an instruction that names it changes it. */
    for (i = 0; i + 1 < n; i++) {
        if (ep_upper(p[i]) == 'S' && ep_upper(p[i + 1]) == 'P') {
            return zero.u.b || ep_may_zero_stack_pointer(p, n, jsv_to_bool(ep_arg(nArgc, pArgv, 3))) ? js_undefined() : js_bool(0);
        }
    }
    return js_bool(zero.u.b && !ep_is_any(opCode, g_ep_stack_moves));
}

static const struct {
    const char *pName;
    JSNativeFn fn;
    int nArgc;
} g_pe_ep_table[] = {{"advanceEpZeroFlag", ep_advance_zero_flag, 3},
                     {"advanceEpCarryFlag", ep_advance_carry_flag, 3},
                     {"getEpKnownBranchResult", ep_known_branch_result, 3},
                     {"getAsmOpCode", ep_asm_op_code, 1},
                     {"mapVirtualRange", pe_map_virtual_range, 4},
                     {"isVirtualAddressRangeFileBacked", ep_is_range_file_backed, 3},
                     {"isEpNativeNearTransfer", ep_is_native_near_transfer, 3},
                     {"quickEpProvenFaulting", ep_quick_proven_faulting, 4},
                     {"quickEpStackPointerZero", ep_quick_stack_pointer_zero, 4}};

void die_engine_api_register_pe(JSCtx *pCtx, JSVal object)
{
    size_t i;
    die_engine_api_register_entries(pCtx, object, g_pe_api_table);
    for (i = 0; i < sizeof(g_pe_ep_table) / sizeof(g_pe_ep_table[0]); i++) {
        js_def_method(pCtx, object, g_pe_ep_table[i].pName, g_pe_ep_table[i].fn, g_pe_ep_table[i].nArgc, NULL);
    }
}
/* XPE::checkFileFormat() stops at the first error, so one code is the whole
 * answer. It also reports a wrong checksum and a few odd values, but as
 * warnings, which the is...Correct() functions do not look at. */
typedef enum {
    PEFORMAT_UNCHECKED = 0,
    PEFORMAT_OK,
    PEFORMAT_ENTRYPOINT,
    PEFORMAT_SECTIONS,
    PEFORMAT_IMPORT,
    PEFORMAT_EXPORT
} PEFormatError;

static int64_t pe_align_up(uint32_t nValue, uint32_t nAlignment)
{
    return ((int64_t)nValue + nAlignment - 1) / nAlignment * nAlignment;
}

static PEFormatError pe_check_format(DieEngine *pEngine)
{
    xx_pe_inspection *pPE = &pEngine->pe;
    const xx_memory_map *pMap = &pPE->map;
    int64_t nOffset;
    int i;

    if (!xx_memory_map_is_relative_address_valid(pMap, pPE->nAddressOfEntryPoint)) return PEFORMAT_ENTRYPOINT;
    if ((pPE->nFileAlignment & (pPE->nFileAlignment - 1)) || pPE->nFileAlignment < 0x200) return PEFORMAT_SECTIONS;
    if ((pPE->nSectionAlignment & (pPE->nSectionAlignment - 1)) || pPE->nSectionAlignment < 0x1000) return PEFORMAT_SECTIONS;

    for (i = 0; i < pPE->nSectionCount; i++) {
        const xx_pe_inspect_section *pSection = &pPE->pSections[i];
        /* The sums wrap at 32 bits in the reference too */
        uint32_t nRawEnd = pSection->nPointerToRawData + pSection->nSizeOfRawData;
        uint32_t nVirtualEnd = pSection->nVirtualAddress + pSection->nVirtualSize;

        if ((int64_t)pSection->nPointerToRawData > pMap->binary_size || (int64_t)pSection->nVirtualAddress > pMap->image_size ||
            (int64_t)nRawEnd > pMap->binary_size || (int64_t)nVirtualEnd > pMap->image_size ||
            pe_align_up(pSection->nSizeOfRawData, pPE->nFileAlignment) > pe_align_up(pSection->nVirtualSize, pPE->nSectionAlignment)) {
            return PEFORMAT_SECTIONS;
        }
    }

    nOffset = pPE->pDirRVA[XX_PE_INSPECT_DIR_IMPORT] ? xx_memory_map_relative_address_to_offset(pMap, pPE->pDirRVA[XX_PE_INSPECT_DIR_IMPORT]) : -1;
    for (; nOffset >= 0 && nOffset < pPE->pInput->size && !xx_pd_is_stopped(pEngine->pd); nOffset += 20) {
        uint32_t nName = xx_exec_u32(pPE->pInput, nOffset + 12, false);
        uint32_t nFirstThunk = xx_exec_u32(pPE->pInput, nOffset + 16, false);
        int64_t nNameOffset;
        uint8_t nChar = 0;

        if (nName == 0 && xx_exec_u32(pPE->pInput, nOffset, false) == 0) break;
        nNameOffset = xx_memory_map_relative_address_to_offset(pMap, nName);
        if (nNameOffset < 0 || !xx_exec_read(pPE->pInput, nNameOffset, &nChar, 1) || nChar == 0) break; /* the list ends here */
        if (nName == 0 || nFirstThunk == 0 || !xx_memory_map_is_relative_address_valid(pMap, nFirstThunk) ||
            !xx_memory_map_is_relative_address_valid(pMap, nName)) {
            return PEFORMAT_IMPORT;
        }
    }

    if (pPE->pDirRVA[XX_PE_INSPECT_DIR_EXPORT]) {
        uint32_t nFunctions = 0;
        nOffset = xx_memory_map_relative_address_to_offset(pMap, pPE->pDirRVA[XX_PE_INSPECT_DIR_EXPORT]);
        if (nOffset >= 0) nFunctions = xx_exec_u32(pPE->pInput, nOffset + 28, false);
        if (nFunctions == 0 || !xx_memory_map_is_relative_address_valid(pMap, nFunctions)) return PEFORMAT_EXPORT;
    }

    return PEFORMAT_OK;
}

static JSVal pe_format_correct(DieEngine *pEngine, PEFormatError error)
{
    if (!pEngine->bHasPE) return js_bool(1);
    if (pEngine->nPEFormatError == PEFORMAT_UNCHECKED) pEngine->nPEFormatError = pe_check_format(pEngine);
    return js_bool(pEngine->nPEFormatError != (int)error);
}

bool die_engine_api_dispatch_pe(DieEngine *pEngine, JSCtx *pCtx, ApiId id, int nArgc, JSVal *pArgv, JSVal *pResult)
{
    xx_pe_inspection *pPE = &pEngine->pe;
    xx_dotnet_inspection *pDotNet = &pEngine->dotnet;
    xx_io_device *pFile = pEngine->device;

    switch (id) {
        /* PE_Script::getNumberOfSections is the raw FileHeader.NumberOfSections;
         * the section list itself stops at S_MAX_SECTIONCOUNT (0x60), and a
         * section past it reads as empty. */
        case A_getNumberOfSections: *pResult = js_num((double)(pEngine->bHasPE ? pPE->nNumberOfSections : 0)); return true;

        case A_getSectionName: {
            char sName[256];
            *pResult = js_str(pCtx, section_name(pEngine, (int)arg_i64(pCtx, nArgc, pArgv, 0, 0), sName));
            return true;
        }

        case A_getSectionVirtualSize:
        case A_getSectionVirtualAddress:
        case A_getSectionFileSize:
        case A_getSectionFileOffset:
        case A_getSectionCharacteristics: {
            int nNumber = (int)arg_i64(pCtx, nArgc, pArgv, 0, 0);

            if ((!pEngine->bHasPE) || (nNumber < 0) || (nNumber >= pPE->nSectionCount)) {
                *pResult = js_num(0);
                return true;
            }

            switch (id) {
                case A_getSectionVirtualSize: *pResult = js_num((double)pPE->pSections[nNumber].nVirtualSize); return true;
                case A_getSectionVirtualAddress: *pResult = js_num((double)pPE->pSections[nNumber].nVirtualAddress); return true;
                case A_getSectionFileSize: *pResult = js_num((double)pPE->pSections[nNumber].nSizeOfRawData); return true;
                case A_getSectionFileOffset: *pResult = js_num((double)pPE->pSections[nNumber].nPointerToRawData); return true;
                default: *pResult = js_num((double)pPE->pSections[nNumber].nCharacteristics); return true;
            }
        }

        case A_getNumberOfResources: *pResult = js_num((double)(pEngine->bHasPE ? pPE->nResourceCount : 0)); return true;

        case A_isSectionNamePresent: {
            char *pName = arg_string(pCtx, nArgc, pArgv, 0);
            int i = 0;
            int bResult = 0;

            if (pEngine->bHasPE) {
                for (i = 0; i < pPE->nSectionCount; i++) {
                    char sName[256];
                    if (x_strcmp(section_name(pEngine, i, sName), pName) == 0) {
                        bResult = 1;
                        break;
                    }
                }
            }

            cd_free(pName);
            *pResult = js_bool(bResult);
            return true;
        }

        case A_getAmd64UnwindError: *pResult = js_str(pCtx, pEngine->sAmd64UnwindError); return true;

        case A_isAmd64UnwindMetadataValid: {
            xx_pe_amd64_unwind_result result;
            char *error = pEngine->sAmd64UnwindError;
            size_t capacity = sizeof(pEngine->sAmd64UnwindError);
            error[0] = 0;
            if (pPE->nMachine == 0x8664 && pPE->nNumberOfRvaAndSizes > XX_PE_INSPECT_DIR_EXCEPTION &&
                xx_pe_inspect_validate_amd64_unwind(pPE, pEngine->device, pPE->pDirRVA[XX_PE_INSPECT_DIR_EXCEPTION],
                                                     pPE->pDirSize[XX_PE_INSPECT_DIR_EXCEPTION], &result)) {
                if (result.status == XX_PE_AMD64_UNWIND_INCOMPLETE_ENTRY) {
                    x_snprintf(error, capacity, "AMD64 unwind table ends with an incomplete function entry");
                } else if (result.status == XX_PE_AMD64_UNWIND_UNMAPPED_BODY) {
                    x_snprintf(error, capacity, "AMD64 unwind function entry #%u references an unmapped range from VA 0x%llx to VA 0x%llx",
                               result.entry_index, (unsigned long long)(pPE->nImageBase + result.begin_rva), (unsigned long long)(pPE->nImageBase + result.end_rva));
                } else if (result.status == XX_PE_AMD64_UNWIND_INVALID_UNWIND) {
                    x_snprintf(error, capacity, "AMD64 unwind function entry #%u references invalid metadata at VA 0x%llx",
                               result.entry_index, (unsigned long long)(pPE->nImageBase + result.unwind_rva));
                }
            }
            *pResult = js_bool(!error[0]);
            return true;
        }

        case A__isSectionNamePresentExp:
        case A_getSectionNumberExp: {
            char *pattern = arg_string(pCtx, nArgc, pArgv, 0);
            char *error = NULL;
            xx_regex *regex = js_compile_regexp(pattern, "", &error);
            int index = -1;
            if (regex) {
                cd_i32 *caps = (cd_i32 *)cd_malloc((size_t)(xx_regex_ngroups(regex) + 1) * 2 * sizeof(cd_i32));
                int i;
                for (i = 0; caps && i < pPE->nSectionCount && !xx_pd_is_stopped(pEngine->pd); ++i) {
                    char name[256];
                    section_name(pEngine, i, name);
                    if (xx_regex_exec(regex, name, x_strlen(name), 0, caps) && caps[1] > caps[0]) {
                        index = i;
                        break;
                    }
                }
                cd_free(caps);
                xx_regex_free(regex);
            }
            cd_free(error);
            cd_free(pattern);
            *pResult = id == A_getSectionNumberExp ? js_num(index) : js_bool(index >= 0);
            return true;
        }

        case A_getSectionNumber: {
            char *pName = arg_string(pCtx, nArgc, pArgv, 0);
            int i = 0;
            int nResult = -1;

            if (pEngine->bHasPE) {
                for (i = 0; i < pPE->nSectionCount; i++) {
                    char sName[256];
                    if (x_strcmp(section_name(pEngine, i, sName), pName) == 0) {
                        nResult = i;
                        break;
                    }
                }
            }

            cd_free(pName);
            *pResult = js_num((double)nResult);
            return true;
        }

        case A_getSectionNameCollision: {
            char *pString1 = arg_string(pCtx, nArgc, pArgv, 0);
            char *pString2 = arg_string(pCtx, nArgc, pArgv, 1);
            int i = 0;
            char sRoot1[256] = "";
            char sRoot2[256] = "";

            if (pEngine->bHasPE) {
                for (i = 0; i < pPE->nSectionCount; i++) {
                    char sName[256];
                    const char *pName = section_name(pEngine, i, sName);
                    const char *pMatch = x_strstr(pName, pString1);

                    /* XBinary::getStringCollision retains the prefix before
                     * the first delimiter, then stops at the first second
                     * delimiter after a nonempty first prefix was found. */
                    if (pMatch) {
                        size_t nLength = (size_t)(pMatch - pName);
                        if (nLength > sizeof(sRoot1) - 1) nLength = sizeof(sRoot1) - 1;

                        x_memcpy(sRoot1, pName, nLength);
                        sRoot1[nLength] = 0;
                    }

                    pMatch = x_strstr(pName, pString2);
                    if (sRoot1[0] && pMatch) {
                        size_t nLength = (size_t)(pMatch - pName);
                        if (nLength > sizeof(sRoot2) - 1) nLength = sizeof(sRoot2) - 1;

                        x_memcpy(sRoot2, pName, nLength);
                        sRoot2[nLength] = 0;
                        break;
                    }
                }
            }

            {
                JSVal res = js_str(pCtx, (sRoot1[0] && x_strcmp(sRoot1, sRoot2) == 0) ? sRoot1 : "");

                cd_free(pString1);
                cd_free(pString2);

                *pResult = res;
                return true;
            }
        }

        case A_isNET: *pResult = js_bool(pEngine->bHasDotNet && pDotNet->bIsNet); return true;
        case A_isPE32: *pResult = js_bool(pEngine->bHasPE && (!pPE->bIs64)); return true;
        case A_isPEPlus: *pResult = js_bool(pEngine->bHasPE && pPE->bIs64); return true;

        case A_getGeneralOptions: {
            char sBuf[64];

            if (!pEngine->bHasPE) {
                *pResult = js_str(pCtx, "");
                return true;
            }

            x_snprintf(sBuf, sizeof(sBuf), "%s%s", pe_type_name(pe_type(pPE)), pPE->bIs64 ? "64" : "32");
            *pResult = js_str(pCtx, sBuf);
            return true;
        }

        case A_getResourceIdByNumber:
        case A_getResourceNameByNumber:
        case A_getResourceOffsetByNumber:
        case A_getResourceSizeByNumber:
        case A_getResourceTypeByNumber: {
            int nNumber = (int)arg_i64(pCtx, nArgc, pArgv, 0, 0);

            if ((!pEngine->bHasPE) || (nNumber < 0) || (nNumber >= pPE->nResourceCount)) {
                if (id == A_getResourceNameByNumber) {
                    *pResult = js_str(pCtx, "");
                    return true;
                }

                if (id == A_getResourceOffsetByNumber) {
                    *pResult = js_num(-1);
                    return true;
                }

                *pResult = js_num(0);
                return true;
            }

            switch (id) {
                case A_getResourceIdByNumber: *pResult = js_num((double)pPE->pResources[nNumber].nNameId); return true;
                case A_getResourceNameByNumber:
                    if (pPE->pResources[nNumber].pName) {
                        *pResult = js_str(pCtx, pPE->pResources[nNumber].pName);
                        return true;
                    }

                    *pResult = js_str(pCtx, pPE->pResources[nNumber].pTypeName ? pPE->pResources[nNumber].pTypeName : "");
                    return true;
                case A_getResourceOffsetByNumber: *pResult = js_num((double)pPE->pResources[nNumber].nOffset); return true;
                case A_getResourceSizeByNumber: *pResult = js_num((double)pPE->pResources[nNumber].nSize); return true;
                default: *pResult = js_num((double)pPE->pResources[nNumber].nTypeId); return true;
            }
        }

        case A_getResourceNameOffset:
        case A_isResourceNamePresent: {
            char *pName = arg_string(pCtx, nArgc, pArgv, 0);
            cd_i64 nResult = -1;
            int i = 0;

            if (pEngine->bHasPE) {
                for (i = 0; i < pPE->nResourceCount; i++) {
                    if (pPE->pResources[i].pName && (x_strcmp(pPE->pResources[i].pName, pName) == 0)) {
                        nResult = pPE->pResources[i].nOffset;
                        break;
                    }
                }
            }

            cd_free(pName);

            if (id == A_isResourceNamePresent) {
                *pResult = js_bool(nResult != -1);
                return true;
            }

            *pResult = js_num((double)nResult);
            return true;
        }

        case A_isResourceGroupNamePresent: {
            char *pName = arg_string(pCtx, nArgc, pArgv, 0);
            int bResult = 0;
            int i = 0;

            if (pEngine->bHasPE) {
                for (i = 0; i < pPE->nResourceCount; i++) {
                    if (pPE->pResources[i].pTypeName && (x_strcmp(pPE->pResources[i].pTypeName, pName) == 0)) {
                        bResult = 1;
                        break;
                    }
                }
            }

            cd_free(pName);

            *pResult = js_bool(bResult);
            return true;
        }

        case A_isResourceGroupIdPresent: {
            cd_u32 nId = (cd_u32)arg_i64(pCtx, nArgc, pArgv, 0, 0);
            int i = 0;

            if (pEngine->bHasPE) {
                for (i = 0; i < pPE->nResourceCount; i++) {
                    if ((pPE->pResources[i].pTypeName == NULL) && (pPE->pResources[i].nTypeId == nId)) {
                        *pResult = js_bool(1);
                        return true;
                    }
                }
            }

            *pResult = js_bool(0);
            return true;
        }

        case A_getNumberOfImports: *pResult = js_num((double)(pEngine->bHasPE ? pPE->nImportCount : 0)); return true;

        case A_getImportLibraryName: {
            int nNumber = (int)arg_i64(pCtx, nArgc, pArgv, 0, 0);

            if ((!pEngine->bHasPE) || (nNumber < 0) || (nNumber >= pPE->nImportCount)) {
                *pResult = js_str(pCtx, "");
                return true;
            }

            *pResult = js_str(pCtx, pPE->pImports[nNumber].pName);
            return true;
        }

        case A_getNumberOfImportThunks: {
            int nNumber = (int)arg_i64(pCtx, nArgc, pArgv, 0, 0);

            if ((!pEngine->bHasPE) || (nNumber < 0) || (nNumber >= pPE->nImportCount)) {
                *pResult = js_num(0);
                return true;
            }

            *pResult = js_num((double)pPE->pImports[nNumber].nFunctionCount);
            return true;
        }

        case A_getImportFunctionName: {
            int nImport = (int)arg_i64(pCtx, nArgc, pArgv, 0, 0);
            int nFunction = (int)arg_i64(pCtx, nArgc, pArgv, 1, 0);

            if ((!pEngine->bHasPE) || (nImport < 0) || (nImport >= pPE->nImportCount)) {
                *pResult = js_str(pCtx, "");
                return true;
            }

            if ((nFunction < 0) || (nFunction >= pPE->pImports[nImport].nFunctionCount)) {
                *pResult = js_str(pCtx, "");
                return true;
            }

            *pResult = js_str(pCtx, pPE->pImports[nImport].ppFunctions[nFunction]);
            return true;
        }

        case A_isLibraryPresent: {
            char *pName = arg_string(pCtx, nArgc, pArgv, 0);
            int bCheckCase = arg_bool(pCtx, nArgc, pArgv, 1, 0);
            int i = 0;
            int bResult = 0;

            if (pEngine->bHasPE) {
                for (i = 0; i < pPE->nImportCount; i++) {
                    int bMatch = bCheckCase ? (x_strcmp(pPE->pImports[i].pName, pName) == 0) : (cd_stricmp_ascii(pPE->pImports[i].pName, pName) == 0);
                    if (bMatch) {
                        bResult = 1;
                        break;
                    }
                }
            }

            cd_free(pName);
            *pResult = js_bool(bResult);
            return true;
        }

        case A_isLibraryFunctionPresent: {
            char *pLibrary = arg_string(pCtx, nArgc, pArgv, 0);
            char *pFunction = arg_string(pCtx, nArgc, pArgv, 1);
            int i = 0;
            int j = 0;
            int bResult = 0;

            if (pEngine->bHasPE) {
                for (i = 0; (i < pPE->nImportCount) && (!bResult); i++) {
                    if (cd_stricmp_ascii(pPE->pImports[i].pName, pLibrary) != 0) {
                        continue;
                    }

                    for (j = 0; j < pPE->pImports[i].nFunctionCount; j++) {
                        if (x_strcmp(pPE->pImports[i].ppFunctions[j], pFunction) == 0) {
                            bResult = 1;
                            break;
                        }
                    }
                }
            }

            cd_free(pLibrary);
            cd_free(pFunction);

            *pResult = js_bool(bResult);
            return true;
        }

        case A_isFunctionPresent: {
            char *pFunction = arg_string(pCtx, nArgc, pArgv, 0);
            int i = 0;
            int j = 0;
            int bResult = 0;

            if (pEngine->bHasPE) {
                for (i = 0; (i < pPE->nImportCount) && (!bResult); i++) {
                    for (j = 0; j < pPE->pImports[i].nFunctionCount; j++) {
                        if (x_strcmp(pPE->pImports[i].ppFunctions[j], pFunction) == 0) {
                            bResult = 1;
                            break;
                        }
                    }
                }
            }

            cd_free(pFunction);

            *pResult = js_bool(bResult);
            return true;
        }

        case A_isEntryPointCorrect: *pResult = pe_format_correct(pEngine, PEFORMAT_ENTRYPOINT); return true;
        case A_isSectionsTableCorrect: *pResult = pe_format_correct(pEngine, PEFORMAT_SECTIONS); return true;
        case A_isImportTableCorrect: *pResult = pe_format_correct(pEngine, PEFORMAT_IMPORT); return true;
        case A_isExportTableCorrect: *pResult = pe_format_correct(pEngine, PEFORMAT_EXPORT); return true;

        case A_getImportSection: *pResult = js_num((double)pe_directory_section(pEngine, XX_PE_INSPECT_DIR_IMPORT)); return true;
        case A_getExportSection: *pResult = js_num((double)pe_directory_section(pEngine, XX_PE_INSPECT_DIR_EXPORT)); return true;
        case A_getResourceSection: *pResult = js_num((double)pe_directory_section(pEngine, XX_PE_INSPECT_DIR_RESOURCE)); return true;
        case A_getRelocsSection: *pResult = js_num((double)pe_directory_section(pEngine, XX_PE_INSPECT_DIR_BASERELOC)); return true;
        case A_getTLSSection: *pResult = js_num((double)pe_directory_section(pEngine, XX_PE_INSPECT_DIR_TLS)); return true;

        case A_getEntryPointSection: {
            const xx_memory_record *pRecord;
            if ((!pEngine->bHasPE) || (pPE->nAddressOfEntryPoint == 0)) {
                *pResult = js_num(-1);
                return true;
            }

            pRecord = xx_memory_map_record_by_address(&pPE->map, pPE->nEntryPointAddress);
            /* xx_pe_inspection preserves the header/default memory-record number zero;
             * only positive section record numbers are decremented. */
            *pResult = js_num((double)pe_section_number(pPE, pRecord));
            return true;
        }

        case A_getMajorLinkerVersion: *pResult = js_num((double)(pEngine->bHasPE ? pPE->nMajorLinkerVersion : 0)); return true;
        case A_getMinorLinkerVersion: *pResult = js_num((double)(pEngine->bHasPE ? pPE->nMinorLinkerVersion : 0)); return true;

        case A_getManifest:
            /* The shared script object also serves JAR/APK: JAR_Script::getManifest
             * returns the decompressed META-INF/MANIFEST.MF. */
            if (!pEngine->bHasPE && pEngine->bHasZip) {
                *pResult = js_str(pCtx, xx_zip_get_manifest(&pEngine->zip));
                return true;
            }
            *pResult = js_str(pCtx, (pEngine->bHasPE && pPE->pManifest) ? pPE->pManifest : "");
            return true;

        case A_getVersionStringInfo: {
            char *pKey = arg_string(pCtx, nArgc, pArgv, 0);
            JSVal res = js_str(pCtx, version_value(pEngine, pKey));

            cd_free(pKey);

            *pResult = res;
            return true;
        }

        case A_getCompilerVersion: {
            char sBuf[64];

            if (!pEngine->bHasPE) {
                *pResult = js_str(pCtx, "");
                return true;
            }

            x_snprintf(sBuf, sizeof(sBuf), "%u.%u", (unsigned)pPE->nMajorLinkerVersion, (unsigned)pPE->nMinorLinkerVersion);

            *pResult = js_str(pCtx, sBuf);
            return true;
        }

        case A_isConsole: *pResult = js_bool(pEngine->bHasPE && (pe_type(pPE) == PETYPE_CONSOLE)); return true;

        case A_isSignedFile: {
            cd_i64 nOffset = 0;
            cd_i64 nSize = 0;

            if (!pEngine->bHasPE) {
                *pResult = js_bool(0);
                return true;
            }

            nOffset = (cd_i64)pPE->pDirRVA[XX_PE_INSPECT_DIR_SECURITY];
            nSize = (cd_i64)pPE->pDirSize[XX_PE_INSPECT_DIR_SECURITY];

            *pResult = js_bool((nSize > 0) && (nOffset > 0) && (nOffset < xx_io_total_size(pFile)) && (nSize <= xx_io_total_size(pFile) - nOffset));
            return true;
        }
        case A_isDll: *pResult = js_bool(pEngine->bHasPE && (pe_type(pPE) == PETYPE_DLL)); return true;
        case A_isDriver: *pResult = js_bool(pEngine->bHasPE && (pe_type(pPE) == PETYPE_DRIVER)); return true;

        case A_getSizeOfCode: *pResult = js_num((double)(pEngine->bHasPE ? pPE->nSizeOfCode : 0)); return true;
        case A_getSizeOfUninitializedData: *pResult = js_num((double)(pEngine->bHasPE ? pPE->nSizeOfUninitializedData : 0)); return true;

        case A_getPEFileVersion: {
            char *pFileName = arg_string(pCtx, nArgc, pArgv, 0);
            xx_io_device *source = xx_io_file_open(pFileName, "rb");
            xx_io_device *other = source ? xx_io_buffer_open_auto(source, 0, xx_get_file_memory_limit(), true) : NULL;
            JSVal res = js_str(pCtx, "");

            if (other) {
                xx_pe_inspection otherPE = {0};

                if (xx_pe_inspect_analyze_from_device(&otherPE, other, 0, NULL)) {
                    int i = 0;

                    for (i = 0; i < otherPE.nVersionCount; i++) {
                        if (x_strcmp(otherPE.pVersionRecords[i].pKey, "FileVersion") == 0) {
                            js_release(pCtx, res);
                            res = js_str(pCtx, otherPE.pVersionRecords[i].pValue);
                            break;
                        }
                    }
                }
                xx_pe_inspect_free(&otherPE);

                xx_io_close(other);
            } else if (source) {
                xx_io_close(source);
            }

            cd_free(pFileName);

            *pResult = res;
            return true;
        }

        case A_getFileVersion: *pResult = js_str(pCtx, version_value(pEngine, "FileVersion")); return true;

        case A_getFileVersionMS: {
            char sBuf[64];

            if (!pEngine->bHasPE) {
                *pResult = js_str(pCtx, "");
                return true;
            }

            x_snprintf(sBuf, sizeof(sBuf), "%u.%u", (unsigned)(pPE->nFileVersionMS >> 16), (unsigned)(pPE->nFileVersionMS & 0xFFFF));

            *pResult = js_str(pCtx, sBuf);
            return true;
        }

        case A_calculateSizeOfHeaders: {
            cd_i64 nSize = 0;
            cd_u32 alignment;

            if (!pEngine->bHasPE) {
                *pResult = js_num(0);
                return true;
            }

            nSize = pPE->nLfanew + 4 + 20 + pPE->nSizeOfOptionalHeader + (cd_i64)pPE->nSectionCount * 40;

            alignment = script_alignment(pPE, true);
            nSize = ((nSize + alignment - 1) / alignment) * alignment;

            *pResult = js_num((double)nSize);
            return true;
        }

        case A_isExportFunctionPresent: {
            char *pName = arg_string(pCtx, nArgc, pArgv, 0);
            int i = 0;
            int bResult = 0;

            if (pEngine->bHasPE && pName && pName[0] && pPE->ppExportFunctions) {
                for (i = 0; i < pPE->nExportCount; i++) {
                    if (pPE->ppExportFunctions[i] && (x_strcmp(pPE->ppExportFunctions[i], pName) == 0)) {
                        bResult = 1;
                        break;
                    }
                }
            }

            cd_free(pName);

            *pResult = js_bool(bResult);
            return true;
        }

        case A_getNumberOfExportFunctions: *pResult = js_num((double)(pEngine->bHasPE ? pPE->nExportCount : 0)); return true;

        case A_getExportFunctionName: {
            int nNumber = (int)arg_i64(pCtx, nArgc, pArgv, 0, 0);

            if ((!pEngine->bHasPE) || (nNumber < 0) || (nNumber >= pPE->nExportCount)) {
                *pResult = js_str(pCtx, "");
                return true;
            }

            *pResult = js_str(pCtx, (pPE->ppExportFunctions && pPE->ppExportFunctions[nNumber]) ? pPE->ppExportFunctions[nNumber] : "");
            return true;
        }

        case A_getNextNamedExportFunctionIndex: {
            int64_t nPrevious = arg_i64(pCtx, nArgc, pArgv, 0, -1);
            int i = 0;

            if ((!pEngine->bHasPE) || (!pPE->ppExportFunctions) || (nPrevious >= (int64_t)pPE->nExportCount - 1)) {
                *pResult = js_num(-1);
                return true;
            }

            if (nPrevious < -1) nPrevious = -1;

            for (i = (int)(nPrevious + 1); i < pPE->nExportCount; i++) {
                if (pPE->ppExportFunctions[i] && pPE->ppExportFunctions[i][0]) {
                    *pResult = js_num((double)i);
                    return true;
                }
            }

            *pResult = js_num(-1);
            return true;
        }

        case A_isExportPresent: *pResult = js_bool(pEngine->bHasPE && (pPE->pDirRVA[XX_PE_INSPECT_DIR_EXPORT] != 0)); return true;
        case A_isTLSPresent: *pResult = js_bool(pEngine->bHasPE && (pPE->pDirRVA[XX_PE_INSPECT_DIR_TLS] != 0)); return true;
        case A_isImportPresent: *pResult = js_bool(pEngine->bHasPE && (pPE->pDirRVA[XX_PE_INSPECT_DIR_IMPORT] != 0)); return true;
        case A_isResourcesPresent: *pResult = js_bool(pEngine->bHasPE && (pPE->pDirRVA[XX_PE_INSPECT_DIR_RESOURCE] != 0)); return true;

        case A_getImportHash32: *pResult = js_num((double)(pEngine->bHasPE ? pPE->nImportHash32 : 0)); return true;
        case A_getImportHash64: *pResult = js_num((double)(pEngine->bHasPE ? pPE->nImportHash64 : 0)); return true;

        case A_isImportPositionHashPresent: {
            cd_i64 nIndex = arg_i64(pCtx, nArgc, pArgv, 0, -1);
            cd_u32 nHash = (cd_u32)arg_i64(pCtx, nArgc, pArgv, 1, 0);
            int i = 0;

            if (!pEngine->bHasPE) {
                *pResult = js_bool(0);
                return true;
            }

            if (nIndex == -1) {
                for (i = 0; i < pPE->nImportCount; i++) {
                    if (pPE->pImports[i].nPositionHash == nHash) {
                        *pResult = js_bool(1);
                        return true;
                    }
                }

                *pResult = js_bool(0);
                return true;
            }

            if ((nIndex >= 0) && (nIndex < pPE->nImportCount)) {
                *pResult = js_bool(pPE->pImports[nIndex].nPositionHash == nHash);
                return true;
            }

            *pResult = js_bool(0);
            return true;
        }

        case A_getImageFileHeader: {
            char *pKey = arg_string(pCtx, nArgc, pArgv, 0);
            JSVal res = js_num(pEngine->bHasPE ? (double)image_file_header_value(pPE, pKey) : 0);

            cd_free(pKey);

            *pResult = res;
            return true;
        }

        case A_getImageOptionalHeader: {
            char *pKey = arg_string(pCtx, nArgc, pArgv, 0);
            JSVal res = js_num(pEngine->bHasPE ? (double)image_optional_header_value(pPE, pKey) : 0);

            cd_free(pKey);

            *pResult = res;
            return true;
        }

        case A_getNumberOfDebugDataRecords: *pResult = js_num((double)(pEngine->bHasPE ? pPE->nDebugCount : 0)); return true;

        case A_getDebugDataType: {
            int nNumber = (int)arg_i64(pCtx, nArgc, pArgv, 0, 0);

            if ((!pEngine->bHasPE) || (nNumber < 0) || (nNumber >= pPE->nDebugCount)) {
                *pResult = js_str(pCtx, "");
                return true;
            }

            *pResult = js_str(pCtx, xx_pe_inspect_debug_type_name(pPE->pDebugRecords[nNumber].nType));
            return true;
        }

        case A_getDebugDataOffset:
        case A_getDebugDataSize: {
            int nNumber = (int)arg_i64(pCtx, nArgc, pArgv, 0, 0);

            if ((!pEngine->bHasPE) || (nNumber < 0) || (nNumber >= pPE->nDebugCount)) {
                *pResult = js_num(-1);
                return true;
            }

            if (id == A_getDebugDataOffset) {
                *pResult = js_num((double)pPE->pDebugRecords[nNumber].nOffset);
                return true;
            }

            *pResult = js_num((double)pPE->pDebugRecords[nNumber].nSize);
            return true;
        }

        default: break;
    }

    return false;
}
