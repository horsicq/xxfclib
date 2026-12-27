/* Copyright (c) 2017-2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Native implementation of SpecAbstract/modules/nfd_elf.cpp and its version readers.
 */
#include "xx_nfd_engine_executable.h"
#include "xxfclib/formats/executable/elf/xx_elf_inspect.h"

static const char *elf_os(const char *os)
{
    static const struct {
        const char *display;
        const char *token;
    } names[] = {{"Unix", "UNIX"},
                 {"Linux", "LINUX"},
                 {"FreeBSD", "FREEBSD"},
                 {"NetBSD", "NETBSD"},
                 {"OpenBSD", "OPENBSD"},
                 {"Android", "ANDROID"},
                 {"Hewlett-Packard HP-UX", "HPUX"},
                 {"Sun Solaris", "SOLARIS"},
                 {"AIX", "AIX"},
                 {"IRIX", "IRIX"},
                 {"Compaq TRU64 UNIX", "TRU64"},
                 {"Novell Modesto", "MODESTO"},
                 {"Open VMS", "OPENVMS"},
                 {"Hewlett-Packard Non-Stop Kernel", "NSK"},
                 {"Amiga Research OS", "AROS"},
                 {"FenixOS", "FENIXOS"},
                 {"Open VOS", "OPENVOS"},
                 {"Ubuntu Linux", "UBUNTULINUX"},
                 {"Debian Linux", "DEBIANLINUX"},
                 {"StartOS Linux", "STARTOSLINUX"},
                 {"Gentoo Linux", "GENTOOLINUX"},
                 {"Alpine Linux", "ALPINELINUX"},
                 {"Wind River Linux", "WINDRIVERLINUX"},
                 {"SUSE Linux", "SUSELINUX"},
                 {"Mandrake Linux", "MANDRAKELINUX"},
                 {"ASPLinux", "ASPLINUX"},
                 {"Red Hat Linux", "REDHATLINUX"},
                 {"Hancom Linux", "HANCOMLINUX"},
                 {"Turbolinux", "TURBOLINUX"},
                 {"Vine Linux", "VINELINUX"},
                 {"SunOS", "SUNOS"},
                 {"mClinux", "MCLINUX"},
                 {"QNX", "QNX"},
                 {"Syllable", "SYLLABLE"},
                 {"Minix", "MINIX"}};
    size_t i;
    for (i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        if (!xx_rt_strcmp(os, names[i].display)) return names[i].token;
    }
    return "UNKNOWN";
}

static const xx_elf_inspect_section *elf_section(const xx_nfd_binary_state *state, xx_elf_inspection *elf, const char *name)
{
    int index = xx_elf_inspect_section_number(elf, name);
    const xx_elf_inspect_section *section;
    if (index < 0 || index >= 100) return NULL;
    section = elf->pSections + index;
    if (section->nType == 8 || !nfd_exe_range(state, section->nOffset, section->nSize)) return NULL;
    return section;
}

static char *term(char *text, const char *delimiters)
{
    char *end = text;
    while (*end && !xx_rt_strchr(delimiters, *end))
        ++end;
    *end = 0;
    return text;
}

static const char *gcc_version(char *comment)
{
    char *pos, *last;
    unsigned words;
    if ((pos = xx_rt_strstr(comment, "(GNU) c ")) != NULL) return pos + 8;
    if (xx_rt_strstr(comment, "(experimental)") || xx_rt_strstr(comment, "(prerelease)"))
        words = 3;
    else if (xx_rt_strstr(comment, "GNU")) {
        pos = xx_rt_strchr(comment, ' ');
        if (pos) pos = xx_rt_strchr(pos + 1, ' ');
        return pos ? pos + 1 : "";
    } else if (xx_rt_strstr(comment, "Rev1, Built by MSYS2 project"))
        words = 2;
    else if (xx_rt_strstr(comment, "(Ubuntu ")) {
        pos = xx_rt_strstr(comment, ") ");
        return pos ? term(pos + 2, " ") : "";
    } else if ((pos = xx_rt_strstr(comment, "StartOS)")) != NULL)
        return term(pos + 8, " ");
    else if ((pos = xx_rt_strstr(comment, "GCC: (c) ")) != NULL)
        return pos + 9;
    else
        words = 1;
    last = comment + xx_rt_strlen(comment);
    while (last > comment) {
        --last;
        if (*last == ' ' && --words == 0) return last + 1;
    }
    return comment;
}

static const char *delphi_tool(const char *version)
{
    static const char *const names[] = {"XE7", "XE8", "10 Seattle", "10.1 Berlin", "10.2 Tokyo", "10.3 Rio", "10.4 Sydney", "11.0 Alexandria", "12.0 Athens"};
    unsigned major;
    if (!*version) return "";
    if (*version >= '0' && *version <= '9' && version[1] >= '0' && version[1] <= '9' && !xx_rt_strncmp(version + 2, ".0", 2)) {
        major = (unsigned)(*version - '0') * 10u + (unsigned)(version[1] - '0');
        if (major >= 28 && major <= 36) return names[major - 28];
    }
    return "12.x Athens++";
}

/* One .comment string may include an SDK label as well as a compiler banner.
 * The compiler-specific patterns must precede the generic clang spelling. */
static bool elf_comment(xx_nfd_binary_state *state, char *text, xx_pd_struct *pd)
{
    static const struct {
        const char *marker;
        const char *token;
        const char *delimiters;
        bool prefix;
    } compilers[] = {{"Apple LLVM version ", "APPLELLVM", " ", false},
                     {"Android clang version ", "ANDROIDCLANG", " ", false},
                     {"Alipay clang version ", "ALIPAYCLANG", " ", false},
                     {"Alpine clang version ", "ALPINECLANG", " ", false},
                     {"Alibaba clang version ", "ALIBABACLANG", " ", false},
                     {"Plex clang version ", "PLEXCLANG", " ", false},
                     {"Ubuntu clang version ", "UBUNTUCLANG", " ", false},
                     {"Debian clang version ", "DEBIANCLANG", " ", false},
                     {"Apportable clang version ", "APPORTABLECLANG", " ", false},
                     {"ARM Assembler, ", "ARMASSEMBLER", "", false},
                     {"ARM C Compiler, ", "ARMC", "", false},
                     {"ARM C/C++ Compiler, ", "ARMCCPP", "", false},
                     {"ARM NEON C/C++ Compiler, ", "ARMNEONCCPP", "", false},
                     {"ARM/Thumb C/C++ Compiler, ", "ARMTHUMBCCPP", "", false},
                     {"ARM/Thumb Macro Assembler, ", "ARMTHUMBMACROASSEMBLER", "", false},
                     {"Thumb C Compiler, ", "THUMBC", "", false},
                     {"clang version ", "CLANG", " ", true},
                     {"DynASM ", "DYNASM", " ", false},
                     {"Snapdragon LLVM ARM Compiler ", "SNAPDRAGONLLVMARM", " ", true},
                     {"The Netwide Assembler ", "NASM", "", true},
                     {"rustc version ", "RUST", " ", true},
                     {"rustc ", "RUST", " ", true}};
    static const struct {
        const char *marker;
        const char *name;
        const char *delimiters;
    } additional[] = {{"ByteGuard ", "BYTEGUARD", "-)"},
                      {"Byteguard ", "BYTEGUARD", "-)"},
                      {"Obfuscator-clang version ", "OBFUSCATORLLVM", " ("},
                      {"Obfuscator- clang version ", "OBFUSCATORLLVM", " ("},
                      {"Obfuscator-LLVM clang version ", "OBFUSCATORLLVM", " ("},
                      {"wangzehua clang version ", "WANGZEHUALLVM", ""},
                      {"Nagain-LLVM clang version ", "NAGAINLLVM", " "},
                      {"ijiami LLVM Compiler- clang version ", "IJIAMILLVM", " "},
                      {"Safengine clang version ", "SAFEENGINELLVM", " "},
                      {"Tencent-Obfuscation Compiler", "TENCENTPROTECTION", NULL},
                      {"HikariObfuscator", "HIKARIOBFUSCATOR", NULL},
                      {"_Hikari", "HIKARIOBFUSCATOR", NULL},
                      {"Hikari.git", "HIKARIOBFUSCATOR", NULL},
                      {"snap.protect version ", "SNAPPROTECT", " "},
                      {"ByteDance-SecCompiler", "BYTEDANCESECCOMPILER", NULL},
                      {"dingbaozeng/native_obfuscator.git", "DINGBAOZENGNATIVEOBFUSCATOR", NULL},
                      {"ollvm-tll.git", "OLLVMTLL", NULL}};
    size_t i;
    char *pos;
    if ((pos = xx_rt_strstr(text, "Sourcery CodeBench ")) != NULL) {
        char version[128];
        bool lite;
        pos += sizeof("Sourcery CodeBench ") - 1;
        lite = !xx_rt_strncmp(pos, "Lite ", 5);
        xx_rt_snprintf(version, sizeof(version), "%s", pos + (lite ? 5 : 0));
        if (!nfd_exe_record(state, XX_NFD_GROUP_TOOL, "TOOL", lite ? "SOURCERYCODEBENCHLITE" : "SOURCERYCODEBENCH", term(version, ")"), "", pd)) return false;
    }
    if (xx_rt_strstr(text, "GCC:")) {
        const char *info = xx_rt_strstr(text, "MinGW") ? "MinGW" : xx_rt_strstr(text, "MSYS2") ? "MSYS2" : xx_rt_strstr(text, "Cygwin") ? "Cygwin" : "";
        const char *version = gcc_version(text);
        return !*version || nfd_exe_record(state, XX_NFD_GROUP_COMPILER, "COMPILER", "GCC", version, info, pd);
    }
    if (xx_rt_strstr(text, "Android (") && (pos = xx_rt_strstr(text, " clang version ")) != NULL)
        return nfd_exe_record(state, XX_NFD_GROUP_COMPILER, "COMPILER", "ANDROIDCLANG", term(pos + sizeof(" clang version ") - 1, " "), "", pd);
    if (xx_rt_strstr(text, "ARM/Thumb Macro Assembler") && (pos = xx_rt_strstr(text, "vsn ")) != NULL)
        return nfd_exe_record(state, XX_NFD_GROUP_COMPILER, "COMPILER", "ARMTHUMBMACROASSEMBLER", pos + 4, "", pd);
    for (i = 0; i < sizeof(compilers) / sizeof(compilers[0]); ++i) {
        pos = xx_rt_strstr(text, compilers[i].marker);
        if (!pos || (compilers[i].prefix && pos != text)) continue;
        pos += xx_rt_strlen(compilers[i].marker);
        return nfd_exe_record(state, XX_NFD_GROUP_COMPILER, "COMPILER", compilers[i].token, term(pos, compilers[i].delimiters), "", pd);
    }
    if (!xx_rt_strncmp(text, "Embarcadero Delphi for", sizeof("Embarcadero Delphi for") - 1)) {
        pos = xx_rt_strstr(text, "version ");
        pos = pos ? pos + 8 : text + xx_rt_strlen(text);
        return nfd_exe_record(state, XX_NFD_GROUP_COMPILER, "COMPILER", "EMBARCADEROOBJECTPASCALDELPHI", pos, "", pd) &&
               nfd_exe_record(state, XX_NFD_GROUP_TOOL, "TOOL", "EMBARCADERODELPHI", delphi_tool(pos), "", pd);
    }
    if (!xx_rt_strncmp(text, "Linker: LLD ", 12)) return nfd_exe_record(state, XX_NFD_GROUP_LINKER, "LINKER", "LLD", term(text + 12, "("), "", pd);
    if ((pos = xx_rt_strstr(text, "ARM Linker, ")) != NULL) {
        char *end = xx_rt_strchr(pos, ']');
        if (end) end[1] = 0;
        return nfd_exe_record(state, XX_NFD_GROUP_LINKER, "LINKER", "ARMLINKER", pos + 12, "", pd);
    }
    if ((pos = xx_rt_strstr(text, "Solaris Link Editors: ")) != NULL)
        return nfd_exe_record(state, XX_NFD_GROUP_LINKER, "LINKER", "ORACLESOLARISLINKEDITORS", pos + sizeof("Solaris Link Editors: ") - 1, "", pd);
    if ((pos = xx_rt_strstr(text, "Sun WorkShop ")) != NULL)
        return nfd_exe_record(state, XX_NFD_GROUP_TOOL, "TOOL", "SUNWORKSHOP", term(pos + 13, "\r\n"), "", pd);
    if ((pos = xx_rt_strstr(text, "WorkShop Compilers ")) != NULL)
        return nfd_exe_record(state, XX_NFD_GROUP_COMPILER, "COMPILER", "SUNWORKSHOPCOMPILERS", term(pos + 19, "\r\n"), "", pd);
    if (xx_rt_strstr(text, "AppImage by Simon Peter, http://appimage.org/")) return nfd_exe_record(state, XX_NFD_GROUP_TOOL, "TOOL", "APPIMAGE", "", "", pd);
    if (!xx_rt_strncmp(text, "legu", 4)) return nfd_exe_record(state, XX_NFD_GROUP_PROTECTOR, "PROTECTOR", "TENCENTLEGU", "", "", pd);
    for (i = 0; i < sizeof(additional) / sizeof(additional[0]); ++i) {
        pos = xx_rt_strstr(text, additional[i].marker);
        if (pos) {
            const char *version = additional[i].delimiters ? term(pos + xx_rt_strlen(additional[i].marker), additional[i].delimiters) : "";
            return nfd_exe_record(state, XX_NFD_GROUP_PROTECTOR, "PROTECTOR", additional[i].name, version, "", pd);
        }
    }
    return true;
}

/* Stream NUL-separated banners. A large comment section never requires a
 * section-sized allocation, and an overlong string cannot start a second record. */
static bool elf_comments(xx_nfd_binary_state *state, const xx_elf_inspect_section *section, xx_pd_struct *pd)
{
    char buffer[4096], text[2048];
    size_t used = 0;
    uint64_t done = 0;
    while (done < section->nSize && !xx_pd_is_stopped(pd)) {
        size_t i, n = section->nSize - done > sizeof(buffer) ? sizeof(buffer) : (size_t)(section->nSize - done);
        if (!xx_io_read_at(state->device, (int64_t)(section->nOffset + done), buffer, n)) return false;
        for (i = 0; i < n; ++i) {
            if (buffer[i]) {
                if (used < sizeof(text) - 1) text[used++] = buffer[i];
            } else if (used) {
                text[used] = 0;
                if (!elf_comment(state, text, pd)) return false;
                used = 0;
            }
        }
        done += n;
    }
    text[used] = 0;
    return !xx_pd_is_stopped(pd) && (!used || elf_comment(state, text, pd));
}

static bool elf_android(xx_nfd_binary_state *state, const xx_elf_note *note, xx_pd_struct *pd)
{
    static const char *const android[] = {"Unknown",     "1.0",  "1.1",  "1.5",   "1.6",         "2.0",         "2.0.1", "2.1",   "2.2.X", "2.3-2.3.2",
                                          "2.3.3-2.3.7", "3.0",  "3.1",  "3.2.X", "4.0.1-4.0.2", "4.0.3-4.0.4", "4.1.X", "4.2.X", "4.3.X", "4.4-4.4.4",
                                          "4.4W",        "5.0",  "5.1",  "6.0",   "7.0",         "7.1",         "8.0",   "8.1",   "9.0",   "10.0",
                                          "11.0",        "12.0", "12.1", "13.0",  "14.0",        "15.0",        "16.0",  "17.0"};
    char sdk[64] = "", ndk[136] = "";
    int64_t offset = (int64_t)note->descriptor_offset;
    if (note->descriptor_size >= 4) {
        uint32_t api = xx_io_get_u32(state->device, offset, false);
        const char *version = api < sizeof(android) / sizeof(android[0]) ? android[api] : android[0];
        xx_rt_snprintf(sdk, sizeof(sdk), "API %u(Android %s)", (unsigned)api, version);
    }
    if (note->descriptor_size >= 132) {
        char version[65] = {0}, build[65] = {0};
        if (!xx_io_read_at(state->device, offset + 4, version, 64) || !xx_io_read_at(state->device, offset + 68, build, 64)) return false;
        xx_rt_snprintf(ndk, sizeof(ndk), "%s(%s)", version, build);
    }
    return nfd_exe_record(state, XX_NFD_GROUP_TOOL, "TOOL", "ANDROIDSDK", sdk, "", pd) &&
           nfd_exe_record(state, XX_NFD_GROUP_TOOL, "TOOL", "ANDROIDNDK", ndk, "", pd);
}

static bool elf_notes(xx_nfd_binary_state *state, xx_elf *reader, xx_pd_struct *pd)
{
    xx_elf_note_options options = xx_elf_note_options_default();
    bool found = false, go = false, android = false;
    int pass;
    /* SpecAbstract prefers program notes and falls back to section notes. */
    for (pass = 0; pass < 2 && !found && !xx_pd_is_stopped(pd); ++pass) {
        xx_elf_note_cursor *cursor;
        const xx_elf_note *note;
        options.source = pass == 0 ? XX_ELF_NOTE_SOURCE_PROGRAM : XX_ELF_NOTE_SOURCE_SECTION;
        cursor = xx_elf_note_cursor_create(reader, &options, NULL);
        if (!cursor) continue;
        while ((note = xx_elf_note_cursor_current(cursor)) != NULL && !xx_pd_is_stopped(pd)) {
            if (note->table_index >= 100) break;
            found = true;
            if (!go && !xx_rt_strcmp(note->owner, "Go")) {
                go = true;
                if (!nfd_exe_record(state, XX_NFD_GROUP_COMPILER, "COMPILER", "GO", "", "", pd)) {
                    xx_elf_note_cursor_free(cursor);
                    return false;
                }
            }
            if (!android && !xx_rt_strcmp(note->owner, "Android")) {
                android = true;
                if (!elf_android(state, note, pd)) {
                    xx_elf_note_cursor_free(cursor);
                    return false;
                }
            }
            if ((go && android) || !xx_elf_note_cursor_move_next(cursor, NULL)) break;
        }
        xx_elf_note_cursor_free(cursor);
    }
    return !xx_pd_is_stopped(pd);
}

static bool elf_debug(xx_nfd_binary_state *state, xx_elf_inspection *elf, xx_pd_struct *pd)
{
    const xx_elf_inspect_section *s = elf_section(state, elf, ".symtab");
    unsigned int stride = elf->bIs64 ? 24 : 16;
    char info[64];
    if (s && s->nOffset && s->nSize >= stride) {
        unsigned int count = 1;
        /* Match XELF::getNumberOfSymbols, counting the null entry, then
         * terminating on a zero st_info or nonzero st_other. */
        while (count < s->nSize / stride && count < INT32_MAX && !xx_pd_is_stopped(pd)) {
            uint8_t fields[2];
            int64_t offset = (int64_t)(s->nOffset + (uint64_t)count * stride + (elf->bIs64 ? 4 : 12));
            if (!xx_io_read_at(state->device, offset, fields, sizeof(fields))) return false;
            if (!fields[0] || fields[1]) break;
            ++count;
        }
        xx_rt_snprintf(info, sizeof(info), ".symtab, %u symbols", count);
        if (!nfd_exe_record(state, XX_NFD_GROUP_DEBUG_DATA, "DEBUGDATA", "SYMBOLTABLE", "", info, pd)) return false;
    }
    if (elf_section(state, elf, ".stab") && elf_section(state, elf, ".stabstr") &&
        !nfd_exe_record(state, XX_NFD_GROUP_DEBUG_DATA, "DEBUGDATA", "STABSDEBUGINFO", "", "", pd))
        return false;
    s = elf_section(state, elf, ".debug_info");
    if (s && s->nOffset && s->nSize > 8) {
        unsigned int version = xx_io_get_u16(state->device, (int64_t)s->nOffset + 4, elf->bBigEndian != 0);
        if (version <= 7) {
            xx_rt_snprintf(info, sizeof(info), "%u.0", version);
            return nfd_exe_record(state, XX_NFD_GROUP_DEBUG_DATA, "DEBUGDATA", "DWARFDEBUGINFO", info, "", pd);
        }
    }
    return !xx_pd_is_stopped(pd);
}

static bool elf_tools(xx_nfd_binary_state *state, xx_elf_inspection *elf, xx_pd_struct *pd)
{
    const xx_elf_inspect_section *s = elf_section(state, elf, ".qtversion");
    const char *qt = NULL;
    char version[80] = "";
    if (s) {
        uint32_t v = 0;
        if (elf->bIs64 && s->nSize == 16) v = (uint32_t)xx_io_get_u64(state->device, (int64_t)s->nOffset + 8, elf->bBigEndian != 0);
        if (!elf->bIs64 && s->nSize == 8) v = xx_io_get_u32(state->device, (int64_t)s->nOffset + 4, elf->bBigEndian != 0);
        if (v) nfd_exe_version(version, sizeof(version), v);
        qt = version;
    } else if ((s = elf_section(state, elf, ".qtplugin")) != NULL) {
        int64_t start = xx_io_find_ansi_string_in_range(state->device, (int64_t)s->nOffset, (int64_t)s->nSize, "version=", pd);
        if (start >= 0) {
            uint64_t remaining = s->nOffset + s->nSize - ((uint64_t)start + 8);
            if (!xx_io_read_at(state->device, start + 8, version, remaining < sizeof(version) ? (size_t)remaining : sizeof(version) - 1)) return false;
            term(version, "\n");
        }
        qt = version;
    } else if (xx_elf_inspect_library_present(elf, "libQt5Core.so.5"))
        qt = "5.X";
    else if (xx_elf_inspect_library_present(elf, "libQt6Core_x86.so") || xx_elf_inspect_library_present(elf, "libQt6Core.so.6"))
        qt = "6.X";
    if (qt && !nfd_exe_record(state, XX_NFD_GROUP_LIBRARY, "LIBRARY", "QT", qt, "", pd)) return false;
    s = elf_section(state, elf, ".note.gnu.gold-version");
    if (s) {
        int64_t start = xx_io_find_ansi_string_in_range(state->device, (int64_t)s->nOffset, (int64_t)s->nSize, "gold ", pd);
        xx_rt_memset(version, 0, sizeof(version));
        if (start >= 0) {
            uint64_t remaining = s->nOffset + s->nSize - ((uint64_t)start + 5);
            if (!xx_io_read_at(state->device, start + 5, version, remaining < sizeof(version) ? (size_t)remaining : sizeof(version) - 1)) return false;
            term(version, " ");
        }
        if (!nfd_exe_record(state, XX_NFD_GROUP_LINKER, "LINKER", "GOLD", version, "", pd)) return false;
    }
    if (elf->pRunPath && !xx_rt_strcmp(elf->pRunPath, "$ORIGIN/netcoredeps") && !nfd_exe_record(state, XX_NFD_GROUP_TOOL, "LOADER", "DOTNET", "", "", pd))
        return false;
    s = elf_section(state, elf, ".rodata");
    if (s && !nfd_exe_zig(state, s->nOffset, s->nSize, pd)) return false;
    s = elf_section(state, elf, ".comment");
    return !s || elf_comments(state, s, pd);
}

/* Read the embedded package version and compression description. No data
 * stream is unpacked. The ID banner can be present without a header. */
static void elf_version_at(xx_nfd_binary_state *state, int64_t at, size_t count, char version[11])
{
    size_t i;
    version[0] = 0;
    if (at < 0 || at >= state->region->size) return;
    if (state->region->size - at < (int64_t)count) count = (size_t)(state->region->size - at);
    if (!xx_io_read_at(state->device, at, version, count)) {
        version[0] = 0;
        return;
    }
    version[count] = 0;
    for (i = 0; i < count && version[i]; ++i) {
        if (version[i] == ' ') {
            version[i] = 0;
            break;
        }
        if (version[i] != '.' && (version[i] < '0' || version[i] > '9')) {
            version[0] = 0;
            break;
        }
    }
}

static const char *elf_compression(xx_nfd_binary_state *state, int64_t at, unsigned *level)
{
    static const uint8_t formats[] = {10, 12, 14, 15, 16, 19, 20, 22, 23, 24, 25, 26, 27, 28, 30, 31, 39, 40, 42, 132, 133, 135, 136, 137, 140, 141};
    static const char *const methods[] = {"",           "",        "NRV2B_LE32", "NRV2B_8", "NRV2B_LE16", "NRV2D_LE32", "NRV2D_8", "NRV2D_LE16",
                                          "NRV2E_LE32", "NRV2E_8", "NRV2E_LE16", "",        "",           "",           "LZMA",    "zlib"};
    uint8_t data[32];
    bool be;
    size_t lengths;
    if (at < 0 || state->region->size - at < 36 || !xx_io_read_at(state->device, at, data, sizeof(data))) return "";
    if (!xx_rt_memchr(formats, data[5], sizeof(formats)) || data[4] > 14 || data[6] < 2 || data[6] > 15 || data[7] > 10) return "";
    be = data[5] >= 128;
    lengths = be ? 8 : 16;
    if (xx_data_get_u32(data, sizeof(data), lengths + 4, be) > xx_data_get_u32(data, sizeof(data), lengths, be)) return "";
    *level = data[7];
    return methods[data[6]];
}

static bool elf_package(xx_nfd_binary_state *state, xx_pd_struct *pd)
{
    int64_t size = state->region->size;
    int64_t marker = xx_io_find_ansi_string_in_range(state->device, 0, size, "UPX!", pd);
    int64_t id = xx_io_find_ansi_string_in_range(state->device, 0, size, "$Id: UPX", pd);
    char version[11] = "", nrv[11] = "", info[80] = "";
    unsigned level = 0;
    const char *method;
    if (id < 0 && marker < 0) return !xx_pd_is_stopped(pd);
    if (id >= 0 && size - id >= 9) {
        int64_t nrv_id = xx_io_find_ansi_string_in_range(state->device, 0, size, "$Id: NRV ", pd);
        elf_version_at(state, id + 9, 10, version);
        if (nrv_id >= 0) elf_version_at(state, nrv_id + 9, 10, nrv);
    }
    if (!version[0] && marker >= 5) elf_version_at(state, marker - 5, 4, version);
    method = elf_compression(state, marker, &level);
    if (!*method) method = elf_compression(state, size - 36, &level);
    xx_rt_snprintf(info, sizeof(info), "%s%s%s%s%s", *nrv ? "NRV " : "", nrv, *nrv && *method ? ", " : "", method,
                   !*method     ? ""
                   : level == 8 ? ", best"
                                : ", brute");
    return nfd_exe_record(state, XX_NFD_GROUP_PACKER, "PACKER", "UPX", version, info, pd);
}

static bool elf_entry(xx_nfd_binary_state *state, const xx_elf_inspection *elf, xx_pd_struct *pd)
{
    const xx_nfd_table *table = xx_nfd_find_table("g_ELF_entrypoint_records", XX_NFD_TABLE_SIGNATURE);
    const xx_nfd_signature_row *rows;
    size_t i;
    for (i = 0; i < (size_t)elf->nProgramCount && i < 100; ++i) {
        const xx_elf_inspect_program *program = &elf->pPrograms[i];
        if (program->nType == 4) {
            char banner[17] = {0};
            if (program->nFileSize >= 16 && nfd_exe_range(state, program->nOffset, program->nFileSize) &&
                xx_io_read_at(state->device, (int64_t)program->nOffset, banner, program->nFileSize == 16 ? 16 : 17) &&
                !xx_rt_memcmp(banner, "Virbox Protector", 17) && !nfd_exe_record(state, XX_NFD_GROUP_PROTECTOR, "PROTECTOR", "VIRBOXPROTECTOR", "", "", pd))
                return false;
            break;
        }
    }
    if (!table || elf->nEntryPointOffset < 0) return true;
    rows = (const xx_nfd_signature_row *)table->rows;
    for (i = 0; i < table->row_count; ++i) {
        const xx_nfd_basic_info *basic = &rows[i].basic;
        const char *info = NULL;
        if (xx_rt_strcmp(basic->file_type, "ELF") && xx_rt_strcmp(basic->file_type, elf->bIs64 ? "ELF64" : "ELF32")) continue;
        if (!xx_nfd_signature_match(&rows[i], state->device, elf->nEntryPointOffset, NULL, NULL)) continue;
        if (!xx_rt_strcmp(basic->record_name, "BURNEYE") &&
            xx_io_find_ansi_string_in_range(state->device, 0x1000, 0x200, "TEEE burneye - TESO ELF Encryption Engine", pd) < 0)
            info = "Modified";
        if (!xx_nfd_put_basic(state, XX_NFD_GROUP_PROTECTOR, basic, NULL, info, pd)) return false;
    }
    return !xx_pd_is_stopped(pd);
}

bool xx_nfd_elf_scan(xx_nfd_binary_state *state, xx_pd_struct *pd)
{
    static const char *const types[] = {"Unknown", "REL", "EXEC", "DYN", "CORE", "NUM"};
    xx_elf_inspection elf = {0};
    xx_elf reader;
    bool ok = true;

    xx_elf_init(&reader, state->device, 0);
    /* The inspector accepts the short ELF headers XELF recognizes. Detailed
     * note cursors need the stricter reader and are optional on such inputs. */
    if (xx_elf_inspect_analyze_from_device(&elf, state->device, 0, pd)) {
        const char *type = elf.nType < sizeof(types) / sizeof(types[0]) ? types[elf.nType] : types[0];
        state->file_type = elf.bIs64 ? XX_FILE_TYPE_ELF64 : XX_FILE_TYPE_ELF32;
        ok = nfd_exe_os(state, elf_os(elf.sOsName), elf.sOsVersion, elf.sArch, elf.bIs64 ? "64-bit" : "32-bit", type, elf.bBigEndian != 0, pd) &&
             elf_debug(state, &elf, pd) && elf_tools(state, &elf, pd) && elf_entry(state, &elf, pd) && elf_package(state, pd);
        if (ok && !xx_pd_is_stopped(pd) && xx_elf_handle_base_info(&reader.format, NULL)) ok = elf_notes(state, &reader, pd);
    }
    xx_elf_inspect_free(&elf);
    xx_elf_destroy(&reader);
    return ok && !xx_pd_is_stopped(pd);
}
