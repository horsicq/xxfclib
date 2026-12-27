/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */

/* xx_die_engine_api_elf.c - ELF script API dispatch. */

#include "xx_die_engine_api_internal.h"
#include "xxfclib/strings/xx_string.h"

static const ApiEntry g_elf_api_table[] = {{"isStringInTablePresent", A_isStringInTablePresent, 2},
                                           {"getNumberOfPrograms", A_getNumberOfPrograms, 0},
                                           {"getProgramFileOffset", A_getProgramFileOffset, 1},
                                           {"getProgramFileSize", A_getProgramFileSize, 1},
                                           {"getElfHeader_type", A_getElfHeader_type, 0},
                                           {"getElfHeader_machine", A_getElfHeader_machine, 0},
                                           {"getElfHeader_version", A_getElfHeader_version, 0},
                                           {"getElfHeader_flags", A_getElfHeader_flags, 0},
                                           {"getElfHeader_ehsize", A_getElfHeader_ehsize, 0},
                                           {"getElfHeader_entry", A_getElfHeader_entry, 0},
                                           {"getElfHeader_phoff", A_getElfHeader_phoff, 0},
                                           {"getElfHeader_shoff", A_getElfHeader_shoff, 0},
                                           {"getElfHeader_phnum", A_getElfHeader_phnum, 0},
                                           {"getElfHeader_shnum", A_getElfHeader_shnum, 0},
                                           {"getElfHeader_shentsize", A_getElfHeader_shentsize, 0},
                                           {"getElfHeader_phentsize", A_getElfHeader_phentsize, 0},
                                           {"getElfHeader_shstrndx", A_getElfHeader_shstrndx, 0},
                                           {"getRunPath", A_getRunPath, 0},
                                           {"isNotePresent", A_isNotePresent, 1},
                                           {"getNumberOfSections", A_getNumberOfSections, 0},
                                           {"getSectionFileSize", A_getSectionFileSize, 1},
                                           {"getSectionFileOffset", A_getSectionFileOffset, 1},
                                           {"isSectionNamePresent", A_isSectionNamePresent, 1},
                                           {"getGeneralOptions", A_getGeneralOptions, 0},
                                           {"isLibraryPresent", A_isLibraryPresent, 2},
                                           {"getSectionNumber", A_getSectionNumber, 1},
                                           /* APKiD ELF */
                                           {"getSectionName", A_getSectionName, 1},
                                           {NULL, A_NONE, 0}};

void die_engine_api_register_elf(JSCtx *pCtx, JSVal object)
{
    die_engine_api_register_entries(pCtx, object, g_elf_api_table);
}
/* ELF_Script examines the first 100 program headers, falling back to section
 * notes only when there were no program notes. An unrelated section may lie
 * beyond EOF, so use the same inspection as getSectionFileOffset. */
static bool elf_note_present(DieEngine *engine, const char *name)
{
    const xx_elf_inspection *elf = &engine->elf;
    cd_u64 total = (cd_u64)xx_io_total_size(engine->device);
    int source, i, seen = 0;
    for (source = 0; source < 2 && !seen; ++source) {
        int count = source ? elf->nSectionCount : elf->nProgramCount;
        for (i = 0; i < count && i < 100; ++i) {
            cd_u64 offset, size;
            int j;
            if (source) {
                if (elf->pSections[i].nType != 7) continue; /* SHT_NOTE */
                offset = elf->pSections[i].nOffset;
                size = elf->pSections[i].nSize;
            } else {
                if (elf->pPrograms[i].nType != 4) continue; /* PT_NOTE */
                offset = elf->pPrograms[i].nOffset;
                size = elf->pPrograms[i].nFileSize;
            }
            if (offset >= total) continue;
            if (size > total - offset) size = total - offset;
            for (j = 0; j <= 1000 && size >= 12 && !xx_pd_is_stopped(engine->pd); ++j) {
                cd_u64 names = xx_io_get_u32(engine->device, (cd_i64)offset, elf->bBigEndian);
                cd_u64 desc = xx_io_get_u32(engine->device, (cd_i64)offset + 4, elf->bBigEndian);
                cd_u64 length = 12 + ((names + 3) & ~UINT64_C(3)) + ((desc + 3) & ~UINT64_C(3));
                char *owner;
                bool match;
                if (length > size) break;
                seen = 1;
                owner = names > 1 ? xx_str_read_ansi(engine->device, (cd_i64)offset + 12, names > 65537 ? 65536 : (cd_i64)names - 1) : NULL;
                match = x_strcmp(owner ? owner : "", name) == 0;
                xx_str_free(owner);
                if (match) return true;
                offset += length;
                size -= length;
            }
        }
    }
    return false;
}

bool die_engine_api_dispatch_elf(DieEngine *pEngine, JSCtx *pCtx, ApiId id, int nArgc, JSVal *pArgv, JSVal *pResult)
{
    switch (id) {
        /* ELF_Script answers the header questions from XELF::getHdr: the
         * stored e_shnum/e_phnum/e_shstrndx, not the resolved table sizes. */
        case A_getNumberOfSections: *pResult = js_num((double)pEngine->elf.nRawShnum); return true;

        case A_getSectionName: {
            /* Section name resolved via e_shstrndx; "" for an index outside the section table. */
            int nNumber = (int)arg_i64(pCtx, nArgc, pArgv, 0, -1);
            const char *pName = "";
            if (pEngine->bHasElf && nNumber >= 0 && nNumber < pEngine->elf.nSectionCount && pEngine->elf.pSections[nNumber].pName) {
                pName = pEngine->elf.pSections[nNumber].pName;
            }
            *pResult = js_str(pCtx, pName);
            return true;
        }

        case A_getSectionVirtualSize:
        case A_getSectionVirtualAddress:
        case A_getSectionFileSize:
        case A_getSectionFileOffset:
        case A_getSectionCharacteristics: {
            int nNumber = (int)arg_i64(pCtx, nArgc, pArgv, 0, 0);
            if (id == A_getSectionFileSize) {
                *pResult = js_num((double)xx_elf_inspect_section_size(&pEngine->elf, nNumber));
            } else if (id == A_getSectionFileOffset) {
                *pResult = js_num((double)xx_elf_inspect_section_offset(&pEngine->elf, nNumber));
            } else {
                *pResult = js_num(0);
            }
            return true;
        }

        case A_isSectionNamePresent: {
            char *pName = arg_string(pCtx, nArgc, pArgv, 0);
            int bResult = xx_elf_inspect_section_present(&pEngine->elf, pName);
            cd_free(pName);
            *pResult = js_bool(bResult);
            return true;
        }

        case A_getSectionNumber: {
            char *pName = arg_string(pCtx, nArgc, pArgv, 0);
            int nResult = xx_elf_inspect_section_number(&pEngine->elf, pName);
            cd_free(pName);
            *pResult = js_num((double)nResult);
            return true;
        }

        case A_getGeneralOptions: *pResult = js_str(pCtx, pEngine->elf.sGeneralOptions); return true;

        case A_isLibraryPresent: {
            char *pName = arg_string(pCtx, nArgc, pArgv, 0);
            int bResult = xx_elf_inspect_library_present(&pEngine->elf, pName);
            cd_free(pName);
            *pResult = js_bool(bResult);
            return true;
        }

        case A_isStringInTablePresent: {
            char *pSectionName = arg_string(pCtx, nArgc, pArgv, 0);
            char *pString = arg_string(pCtx, nArgc, pArgv, 1);
            int bResult = pEngine->bHasElf && *pString ? xx_elf_inspect_string_in_table_present(&pEngine->elf, pSectionName, pString) : 0;

            cd_free(pSectionName);
            cd_free(pString);

            *pResult = js_bool(bResult);
            return true;
        }

        case A_getNumberOfPrograms: *pResult = js_num((double)(pEngine->bHasElf ? pEngine->elf.nRawPhnum : 0)); return true;

        case A_getProgramFileOffset:
            *pResult = js_num((double)(pEngine->bHasElf ? xx_elf_inspect_program_offset(&pEngine->elf, (int)arg_i64(pCtx, nArgc, pArgv, 0, 0)) : 0));
            return true;

        case A_getProgramFileSize:
            *pResult = js_num((double)(pEngine->bHasElf ? xx_elf_inspect_program_size(&pEngine->elf, (int)arg_i64(pCtx, nArgc, pArgv, 0, 0)) : 0));
            return true;

        case A_getElfHeader_type: *pResult = js_num((double)(pEngine->bHasElf ? pEngine->elf.nType : 0)); return true;

        case A_getElfHeader_machine: *pResult = js_num((double)(pEngine->bHasElf ? pEngine->elf.nMachine : 0)); return true;

        case A_getElfHeader_version: *pResult = js_num(pEngine->elf.nVersion); return true;
        case A_getElfHeader_flags: *pResult = js_num(pEngine->elf.nFlags); return true;
        case A_getElfHeader_ehsize: *pResult = js_num(pEngine->elf.nEhsize); return true;
        case A_getElfHeader_entry: *pResult = js_num((double)(pEngine->bHasElf ? pEngine->elf.nEntry : 0)); return true;

        case A_getElfHeader_phoff: *pResult = js_num((double)(pEngine->bHasElf ? pEngine->elf.nPhoff : 0)); return true;

        case A_getElfHeader_shoff: *pResult = js_num((double)(pEngine->bHasElf ? pEngine->elf.nShoff : 0)); return true;

        case A_getElfHeader_phnum: *pResult = js_num((double)(pEngine->bHasElf ? pEngine->elf.nRawPhnum : 0)); return true;

        case A_getElfHeader_shnum: *pResult = js_num((double)(pEngine->bHasElf ? pEngine->elf.nRawShnum : 0)); return true;

        case A_getElfHeader_shentsize: *pResult = js_num((double)(pEngine->bHasElf ? pEngine->elf.nShentsize : 0)); return true;

        case A_getElfHeader_phentsize: *pResult = js_num((double)(pEngine->bHasElf ? pEngine->elf.nPhentsize : 0)); return true;

        case A_getElfHeader_shstrndx: *pResult = js_num((double)(pEngine->bHasElf ? pEngine->elf.nRawShstrndx : 0)); return true;

        case A_getRunPath: *pResult = js_str(pCtx, (pEngine->bHasElf && pEngine->elf.pRunPath) ? pEngine->elf.pRunPath : ""); return true;

        case A_isNotePresent: {
            char *pName = arg_string(pCtx, nArgc, pArgv, 0);
            bool found = pEngine->bHasElf && elf_note_present(pEngine, pName);
            cd_free(pName);
            *pResult = js_bool(found);
            return true;
        }

        default: break;
    }

    return false;
}
