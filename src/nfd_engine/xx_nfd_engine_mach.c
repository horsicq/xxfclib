/* Copyright (c) 2017-2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * Native implementation of SpecAbstract/modules/nfd_mach.cpp.
 */
#include "xx_nfd_engine_executable.h"
#include "xxfclib/formats/executable/macho/xx_macho_inspect.h"

typedef enum nfd_sdk_kind { SDK_MAC, SDK_IOS, SDK_WATCH, SDK_TV, SDK_BRIDGE, SDK_NONE } nfd_sdk_kind;

typedef struct nfd_mach_build {
    nfd_sdk_kind sdk;
    uint32_t version;
    unsigned priority;
    char clang[16];
    char swift[16];
    char linker[16];
    bool signed_code;
    bool objc;
} nfd_mach_build;

/* First SDK match in Formats/exec/xmach.cpp's _TABLE_XCODE_VERSIONS,
 * joined to _TABLE_XCODE_TOOLCHAINS_5. Empty entries have no SDK. */
typedef struct nfd_xcode {
    const char *sdk[4];
    const char *version;
    const char *clang;
    const char *swift;
} nfd_xcode;

static const nfd_xcode toolchains[] = {
    {{"10.3.0", "", "", ""}, "1.0", "", ""},
    {{"10.3.7", "", "", ""}, "1.5", "", ""},
    {{"10.4.0", "", "", ""}, "2.0", "", ""},
    {{"10.4.1", "", "", ""}, "2.1", "", ""},
    {{"10.4.3", "", "", ""}, "2.2", "", ""},
    {{"10.4.6", "", "", ""}, "2.3", "", ""},
    {{"10.4.7", "", "", ""}, "2.4", "", ""},
    {{"10.4.8", "", "", ""}, "2.4.1", "", ""},
    {{"10.4.10", "", "", ""}, "2.5", "", ""},
    {{"10.5.0", "", "", ""}, "3.0", "", ""},
    {{"10.5.4", "2.0.0", "", ""}, "3.1", "", ""},
    {{"10.5.5", "2.1.0", "", ""}, "3.1.1", "", ""},
    {{"10.5.6", "2.2.1", "", ""}, "3.1.2", "", ""},
    {{"10.5.7", "3.0.0", "", ""}, "3.1.3", "", ""},
    {{"10.5.8", "3.1.0", "", ""}, "3.1.4", "", ""},
    {{"10.6.0", "3.0.0", "", ""}, "3.2", "", ""},
    {{"10.6.2", "3.1.2", "", ""}, "3.2.1", "", ""},
    {{"10.6.2", "3.2.0", "", ""}, "3.2.2", "", ""},
    {{"10.6.4", "4.0.0", "", ""}, "3.2.3", "", ""},
    {{"10.6.4", "4.1.0", "", ""}, "3.2.4", "", ""},
    {{"10.6.5", "4.2.0", "", ""}, "3.2.5", "", ""},
    {{"10.6.7", "4.3.0", "", ""}, "3.2.6", "", ""},
    {{"10.7.0", "5.0.0", "", ""}, "4.1", "", ""},
    {{"10.7.2", "5.0.0", "", ""}, "4.2", "", ""},
    {{"10.7.3", "5.1.0", "", ""}, "4.3", "", ""},
    {{"10.7.4", "5.1.0", "", ""}, "4.3.3", "", ""},
    {{"10.8.0", "6.0.0", "", ""}, "4.4", "", ""},
    {{"10.8.0", "6.1.0", "", ""}, "4.6", "", ""},
    {{"10.8.5", "7.0.0", "", ""}, "5.0", "5.0", ""},
    {{"10.9.0", "7.0.0", "", ""}, "5.0.1", "5.0", ""},
    {{"10.9.2", "7.1.0", "", ""}, "5.1", "5.1", ""},
    {{"10.10.0", "8.0.0", "", ""}, "6.0", "6.0", "1.0"},
    {{"10.10.1", "8.1.0", "", ""}, "6.1", "6.0", "1.1"},
    {{"10.10.2", "8.2.0", "1.0.0", ""}, "6.2", "6.0", "1.2"},
    {{"10.10.3", "8.3.0", "1.0.0", ""}, "6.3", "6.1", "1.2"},
    {{"10.10.4", "8.4.0", "1.0.1", ""}, "6.4", "6.1", "1.2"},
    {{"10.11.0", "9.0.0", "2.0.0", "9.0.0"}, "7.0", "7.0.0", "2.0"},
    {{"10.11.0", "9.1.0", "2.0.0", "9.0.0"}, "7.1", "7.0.0", "2.1"},
    {{"10.11.1", "9.1.0", "2.0.1", "9.0.1"}, "7.1.1", "7.0.0", "2.1"},
    {{"10.11.2", "9.2.0", "2.1.0", "9.1.0"}, "7.2", "7.0.2", "2.1.1"},
    {{"10.11.4", "9.3.0", "2.2.0", "9.2.0"}, "7.3", "7.3.0", "2.2"},
    {{"10.12.0", "10.0.0", "3.0.0", "10.0.0"}, "8.0", "8.0.0", "3.0"},
    {{"10.12.1", "10.1.0", "3.1.0", "10.0.1"}, "8.1", "8.0.0", "3.0.1"},
    {{"10.12.2", "10.2.0", "3.1.1", "10.1.0"}, "8.2", "8.0.0", "3.0.2"},
    {{"10.12.4", "10.3.0", "3.2.0", "10.2.0"}, "8.3", "8.1.0", "3.1"},
    {{"10.12.4", "10.3.1", "3.2.0", "10.2.0"}, "8.3.2", "8.1.0", "3.1"},
    {{"10.13.0", "11.0.0", "4.0.0", "11.0.0"}, "9.0", "9.0.0", "4.0"},
    {{"10.13.0", "11.0.1", "4.0.0", "11.0.1"}, "9.0.1", "9.0.0", "4.0"},
    {{"10.13.1", "11.1.0", "4.1.0", "11.1.0"}, "9.1", "9.0.0", "4.0.2"},
    {{"10.13.2", "11.2.0", "4.2.0", "11.2.0"}, "9.2", "9.0.0", "4.0.3"},
    {{"10.13.4", "11.3.0", "4.3.0", "11.3.0"}, "9.3", "9.1.0", "4.1"},
    {{"10.13.4", "11.3.1", "4.3.0", "11.3.0"}, "9.3.1", "9.1.0", "4.1"},
    {{"10.13.6", "11.4.0", "4.3.1", "11.4.0"}, "9.4", "9.1.0", "4.1.2"},
    {{"10.13.6", "11.4.1", "4.3.1", "11.4.1"}, "9.4.1", "9.1.0", "4.1.2"},
    {{"10.14.0", "12.0.0", "5.0.0", "12.0.0"}, "10.0", "10.0.0", "4.2"},
    {{"10.14.1", "12.1.0", "5.1.0", "12.1.0"}, "10.1", "10.0.0", "4.2.1"},
    {{"10.14.4", "12.2.0", "5.2.0", "12.2.0"}, "10.2", "10.0.1", "5.0"},
    {{"10.14.6", "12.4.0", "5.3.0", "12.4.0"}, "10.3", "10.0.1", "5.0.1"},
    {{"10.15.0", "13.0.0", "6.0.0", "13.0.0"}, "11.0", "11.0.0", "5.1"},
    {{"10.15.0", "13.1.0", "6.0.0", "13.0.0"}, "11.1", "11.0.0", "5.1"},
    {{"10.15.1", "13.2.0", "6.1.0", "13.2.0"}, "11.2", "11.0.0", "5.1"},
    {{"10.15.1", "13.2.2", "6.1.0", "13.2.0"}, "11.2.1", "11.0.0", "5.1.2"},
    {{"10.15.2", "13.3.0", "6.1.1", "13.3.0"}, "11.3", "11.0.0", "5.1.3"},
    {{"10.15.4", "13.4.0", "6.2.0", "13.4.0"}, "11.4", "11.0.3", "5.2"},
    {{"10.15.4", "13.4.1", "6.2.0", "13.4.0"}, "11.4.1", "11.0.3", "5.2.2"},
    {{"10.15.4", "13.5.0", "6.2.5", "13.4.5"}, "11.5", "11.0.3", "5.2.4"},
    {{"10.15.6", "13.6.0", "6.2.8", "13.4.8"}, "11.6", "11.0.3", "5.2.4"},
    {{"10.15.6", "13.7.0", "6.2.9", "13.4.8"}, "11.7", "11.0.3", "5.2.4"},
    {{"11.0.0", "14.0.0", "7.0.0", "14.0.0"}, "12.0", "12.0.0", "5.3"},
    {{"11.0.0", "14.1.0", "7.0.1", "14.0.1"}, "12.1", "12.0.0", "5.3"},
    {{"11.0.1", "14.2.0", "7.1.0", "14.2.0"}, "12.2", "12.0.0", "5.3.1"},
    {{"11.1.0", "14.3.0", "7.2.0", "14.3.0"}, "12.3", "12.0.0", "5.3.2"},
    {{"11.1.0", "14.4.0", "7.3.0", "14.4.0"}, "12.4", "12.0.0", "5.3.2"},
    {{"11.3.0", "14.5.0", "7.4.0", "14.5.0"}, "12.5", "12.0.5", "5.4"},
    {{"12.0.0", "15.0.0", "8.0.0", "15.0.0"}, "13.0", "13.0.0", "5.5"},
    {{"12.0.1", "15.0.0", "8.0.0", "15.0.0"}, "13.1", "13.0.0", "5.5.1"},
    {{"12.1.0", "15.2.0", "8.3.0", "15.2.0"}, "13.2", "13.0.0", "5.5.2"},
    {{"12.3.0", "15.4.0", "8.5.0", "15.4.0"}, "13.3", "13.1.6", "5.6"},
    {{"12.3.0", "15.5.0", "8.5.0", "15.5.0"}, "13.4", "13.1.6", "5.6.1"},
    {{"13.0.0", "16.0.0", "9.0.0", "16.0.0"}, "14.0", "14.0.0", "5.7"},
    {{"13.1.0", "16.1.0", "9.1.0", "16.1.0"}, "14.1", "14.0.0", "5.7.1"},
    {{"13.1.0", "16.2.0", "9.1.0", "16.1.0"}, "14.2", "14.0.0", "5.7.2"},
    {{"13.3.0", "16.4.0", "9.4.0", "16.4.0"}, "14.3", "14.0.3", "5.8"},
    {{"14.0.0", "17.0.0", "10.0.0", "17.0.0"}, "15.0", "15.0.0", "5.9"},
    {{"14.2.0", "17.2.0", "10.2.0", "17.2.0"}, "15.1", "15.0.0", "5.9.2"},
    {{"14.4.0", "17.4.0", "10.4.0", "17.4.0"}, "15.3", "15.0.0", "5.10"},
    {{"14.5.0", "17.5.0", "10.5.0", "17.5.0"}, "15.4", "15.0.0", "5.10"},
    {{"15.0.0", "18.0.0", "11.0.0", "18.0.0"}, "16.0", "16.0.0", "6.0"},
    {{"15.1.0", "18.1.0", "11.1.0", "18.1.0"}, "16.1", "16.0.0", "6.0.2"},
    {{"15.2.0", "18.2.0", "11.2.0", "18.2.0"}, "16.2", "16.0.0", "6.0.3"},
    {{"15.4.0", "18.4.0", "11.4.0", "18.4.0"}, "16.3", "16.0.0", "6.1"},
    {{"15.5.0", "18.5.0", "11.5.0", "18.5.0"}, "16.4", "16.0.0", "6.1.2"},
    {{"26.0.0", "26.0.0", "26.0.0", "26.0.0"}, "26.0", "17.0.0", "6.2"},
    {{"26.1.0", "26.1.0", "26.1.0", "26.1.0"}, "26.1", "17.0.0", "6.2.1"},
    {{"26.2.0", "26.2.0", "26.2.0", "26.2.0"}, "26.2", "17.0.0", "6.2.3"},
    {{"27.0.0", "27.0.0", "27.0.0", "27.0.0"}, "27.0", "", ""},
};

/* XMACH::getSDKVersionFromFoundation uses exclusive, ordered upper bounds. */
typedef struct nfd_foundation {
    uint32_t limit;
    const char *version;
} nfd_foundation;
static const nfd_foundation foundation_mac[] = {
    {0x01a90000, "10.0.0"},  {0x01ce0000, "10.1.0"},  {0x01ce4600, "10.2.0"},  {0x01f40000, "10.2.7"},  {0x01f41e00, "10.3.0"},  {0x01f43600, "10.3.2"},
    {0x01f43800, "10.3.3"},  {0x01f43a00, "10.3.4"},  {0x02370000, "10.3.9"},  {0x02370c00, "10.4.0"},  {0x02371500, "10.4.2"},  {0x02371900, "10.4.4"},
    {0x02371a00, "10.4.5"},  {0x02371b00, "10.4.6"},  {0x02371c00, "10.4.7"},  {0x02371d00, "10.4.8"},  {0x02372400, "10.4.9"},  {0x02a50000, "10.4.11"},
    {0x02a50a00, "10.5.0"},  {0x02a50f00, "10.5.1"},  {0x02a51300, "10.5.2"},  {0x02a51500, "10.5.3"},  {0x02a51600, "10.5.5"},  {0x02a51800, "10.5.6"},
    {0x02a51a00, "10.5.7"},  {0x02ef0000, "10.5.8"},  {0x02ef0e00, "10.6.0"},  {0x02ef1500, "10.6.2"},  {0x02ef1d00, "10.6.3"},  {0x02ef2a00, "10.6.4"},
    {0x02ef3500, "10.6.5"},  {0x02ef3e00, "10.6.6"},  {0x02ef3f00, "10.6.7"},  {0x03410a00, "10.6.8"},  {0x03411400, "10.7.0"},  {0x03411800, "10.7.1"},
    {0x03411900, "10.7.2"},  {0x03b10000, "10.7.4"},  {0x03b10b00, "10.8.0"},  {0x03b11000, "10.8.2"},  {0x03b11200, "10.8.3"},  {0x04200000, "10.8.4"},
    {0x04200d00, "10.9.0"},  {0x047f1000, "10.9.2"},  {0x04800e00, "10.10.0"}, {0x04811400, "10.10.2"}, {0x04820000, "10.10.3"}, {0x04af0000, "10.10.5"},
    {0x04e40000, "10.10.5"}, {0x04e70a00, "10.11.0"}, {0x04e80a00, "10.11.1"}, {0x04ea0000, "10.11.3"}, {0x05130000, "10.11.4"}, {0x05780a00, "10.11.4"},
};
static const nfd_foundation foundation_ios[] = {
    {0x02a61800, "1.0.0"}, {0x02a61a00, "2.0.0"}, {0x02a61d00, "2.1.0"}, {0x02a62f00, "2.2.0"}, {0x02a63300, "3.0.0"}, {0x02a63c00, "3.1.0"},
    {0x02ef2000, "3.2.0"}, {0x02ef2500, "4.0.0"}, {0x02ef3100, "4.1.0"}, {0x03710000, "4.2.0"}, {0x037a0a00, "5.0.0"}, {0x03e00000, "5.1.0"},
    {0x03e10000, "6.0.0"}, {0x04171400, "6.1.0"}, {0x04171900, "7.0.0"}, {0x04740b00, "7.1.0"}, {0x04750100, "8.0.0"}, {0x04760e00, "8.1.0"},
    {0x04781100, "8.2.0"}, {0x04790f00, "8.3.0"}, {0x04783200, "8.4.0"}, {0x04b00000, "8.4.1"}, {0x04d80100, "9.0.0"}, {0x04d90e00, "9.1.0"},
    {0x04da0c00, "9.2.0"}, {0x04da0d00, "9.3.0"}, {0x05001900, "9.4.0"}, {0x05140000, "9.4.0"},
};

static const char *foundation_version(nfd_sdk_kind kind, uint32_t v)
{
    size_t i;
    const nfd_foundation *table = kind == SDK_MAC ? foundation_mac : foundation_ios;
    size_t count = kind == SDK_MAC ? sizeof(foundation_mac) / sizeof(*table) : sizeof(foundation_ios) / sizeof(*table);
    for (i = 0; i < count; ++i) {
        if (v < table[i].limit) return table[i].version;
    }
    return "";
}

static nfd_sdk_kind build_sdk(uint32_t platform)
{
    switch (platform) {
        case 1: return SDK_MAC;
        case 2:
        case 7: return SDK_IOS;
        case 3:
        case 8: return SDK_TV;
        case 4:
        case 9: return SDK_WATCH;
        case 5: return SDK_BRIDGE;
        default: return SDK_NONE;
    }
}

static void mach_build_command(Abstractformat *format, const xx_macho_load_command *cmd, nfd_mach_build *build, xx_pd_struct *pd)
{
    uint32_t i;
    if (cmd->cmd == XX_MACHO_LOAD_CODE_SIGNATURE) build->signed_code = true;
    if (!cmd->typed) return;
    if (cmd->cmd == XX_MACHO_LOAD_SEGMENT || cmd->cmd == XX_MACHO_LOAD_SEGMENT_64) {
        if (xx_rt_strcmp(cmd->data.segment.name, "__OBJC") == 0) build->objc = true;
        return;
    }
    if (cmd->cmd == XX_MACHO_LOAD_BUILD_VERSION && build->priority < 5) {
        build->sdk = build_sdk(cmd->data.build_version.platform);
        build->version = cmd->data.build_version.sdk;
        build->priority = 5;
        for (i = 0; i < cmd->data.build_version.ntools && !xx_pd_is_stopped(pd); ++i) {
            xx_macho_build_tool tool;
            if (!xx_macho_load_command_get_build_tool(format, cmd, i, &tool, NULL)) break;
            if (tool.tool == 1) nfd_exe_version(build->clang, sizeof(build->clang), tool.version);
            if (tool.tool == 2) nfd_exe_version(build->swift, sizeof(build->swift), tool.version);
            if (tool.tool == 3) nfd_exe_version(build->linker, sizeof(build->linker), tool.version);
        }
    } else {
        static const struct {
            uint32_t cmd;
            nfd_sdk_kind sdk;
        } mins[] = {{XX_MACHO_LOAD_VERSION_MIN_WATCHOS, SDK_WATCH},
                    {XX_MACHO_LOAD_VERSION_MIN_TVOS, SDK_TV},
                    {XX_MACHO_LOAD_VERSION_MIN_MACOSX, SDK_MAC},
                    {XX_MACHO_LOAD_VERSION_MIN_IPHONEOS, SDK_IOS}};
        for (i = build->priority; i < sizeof(mins) / sizeof(mins[0]); ++i) {
            if (cmd->cmd != mins[i].cmd) continue;
            build->sdk = mins[i].sdk;
            build->priority = i + 1;
            build->version = cmd->data.version_min.sdk;
            break;
        }
    }
}

static const char *mach_os(const char *os)
{
    static const struct {
        const char *name;
        const char *token;
    } names[] = {{"Mac OS", "MAC_OS"},
                 {"Mac OS X", "MAC_OS_X"},
                 {"macOS", "MACOS"},
                 {"OS X", "OS_X"},
                 {"iPhone OS", "IPHONEOS"},
                 {"iOS", "IOS"},
                 {"watchOS", "WATCHOS"},
                 {"tvOS", "TVOS"},
                 {"bridgeOS", "BRIDGEOS"},
                 {"Mac Catalyst", "MACCATALYST"},
                 {"Mac DriverKit", "MACDRIVERKIT"},
                 {"Mac Firmware", "MACFIRMWARE"},
                 {"sepOS", "SEPOS"}};
    size_t i;
    for (i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        if (xx_rt_strcmp(os, names[i].name) == 0) return names[i].token;
    }
    return "UNKNOWN";
}

static bool mach_tools(xx_nfd_binary_state *state, xx_macho_inspection *mach, xx_macho *reader, xx_pd_struct *pd)
{
    static const char *const sdk_names[] = {"MACOSSDK", "IOSSDK", "WATCHOSSDK", "TVOSSDK", "BRIDGEOS"};
    static const struct {
        const char *library;
        const char *name;
        bool version;
    } libraries[] = {{"Foundation", "FOUNDATION", true}, {"QtCore", "QT", true}, {"Carbon", "CARBON", false}, {"Cocoa", "COCOA", false}};
    nfd_mach_build build = {0};
    xx_macho_load_command_state *commands;
    xx_macho_section_state *sections;
    const xx_macho_load_command *cmd;
    const xx_macho_section *section;
    const char *sdk_version = "", *xcode = "", *clang_version, *swift_version;
    const char *objc;
    char version[16];
    size_t i;
    bool gcc = xx_macho_inspect_library_present(mach, "libgcc_s.1.dylib");
    bool swift = xx_macho_inspect_library_present(mach, "libswiftCore.dylib");
    bool qt = false, checked_zig = false;
    build.sdk = SDK_NONE;
    build.objc = xx_macho_inspect_library_present(mach, "libobjc.A.dylib");
    if (xx_macho_inspect_library_present(mach, "Foundation")) {
        if (xx_rt_strcmp(mach->sOsName, "macOS") == 0 || xx_rt_strcmp(mach->sOsName, "OS X") == 0 || xx_rt_strcmp(mach->sOsName, "Mac OS X") == 0)
            build.sdk = SDK_MAC;
        if (xx_rt_strcmp(mach->sOsName, "iPhone OS") == 0 || xx_rt_strcmp(mach->sOsName, "iOS") == 0) build.sdk = SDK_IOS;
        if (build.sdk != SDK_NONE) sdk_version = foundation_version(build.sdk, xx_macho_inspect_library_current_version(mach, "Foundation"));
    }
    /* Optional invalid command payloads must not invalidate the OS result. */
    commands = xx_macho_create_load_commands_reading(&reader->format, NULL);
    if (!commands) goto no_memory;
    while ((cmd = xx_macho_get_current_load_command(&reader->format, commands)) != NULL && !xx_pd_is_stopped(pd)) {
        mach_build_command(&reader->format, cmd, &build, pd);
        if (!xx_macho_load_command_move_to_next(&reader->format, commands, NULL)) break;
    }
    xx_macho_free_load_commands_reading(&reader->format, commands);
    if (xx_pd_is_stopped(pd)) return false;
    sections = xx_macho_create_sections_reading(&reader->format, NULL);
    if (!sections) goto no_memory;
    while ((section = xx_macho_get_current_section(&reader->format, sections)) != NULL && !xx_pd_is_stopped(pd)) {
        const char *name = section->sectname;
        if (!xx_rt_strcmp(name, "__swift5_proto") || !xx_rt_strcmp(name, "__swift5_types") || !xx_rt_strcmp(name, "__swift2_proto")) swift = true;
        if (!xx_rt_strcmp(name, "__objc_selrefs")) build.objc = true;
        if (!xx_rt_strcmp(name, ".qtmimedatabase")) qt = true;
        if (!checked_zig && !xx_rt_strcmp(name, "__cstring")) {
            checked_zig = true;
            if (!nfd_exe_zig(state, section->offset, section->size, pd)) {
                xx_macho_free_sections_reading(&reader->format, sections);
                return false;
            }
        }
        if (!xx_macho_section_move_to_next(&reader->format, sections, NULL)) break;
    }
    xx_macho_free_sections_reading(&reader->format, sections);
    if (xx_pd_is_stopped(pd)) return false;
    if (qt && !xx_macho_inspect_library_present(mach, "QtCore") && !nfd_exe_record(state, XX_NFD_GROUP_LIBRARY, "LIBRARY", "QT", "", "", pd)) return false;
    for (i = 0; i < sizeof(libraries) / sizeof(libraries[0]); ++i) {
        if (!xx_macho_inspect_library_present(mach, libraries[i].library)) continue;
        version[0] = 0;
        if (libraries[i].version) nfd_exe_version(version, sizeof(version), xx_macho_inspect_library_current_version(mach, libraries[i].library));
        if (!nfd_exe_record(state, XX_NFD_GROUP_LIBRARY, "LIBRARY", libraries[i].name, version, "", pd)) return false;
    }
    if (xx_macho_inspect_library_present(mach, "libVMProtectSDK.dylib") && !nfd_exe_record(state, XX_NFD_GROUP_PROTECTOR, "PROTECTOR", "VMPROTECT", "", "", pd))
        return false;

    clang_version = build.clang;
    swift_version = build.swift;
    if (build.sdk != SDK_NONE) {
        if (build.version) {
            nfd_exe_version(version, sizeof(version), build.version);
            sdk_version = version;
        }
        if (*sdk_version && build.sdk < SDK_BRIDGE) {
            for (i = 0; i < sizeof(toolchains) / sizeof(toolchains[0]); ++i) {
                if (xx_rt_strcmp(toolchains[i].sdk[build.sdk], sdk_version)) continue;
                xcode = toolchains[i].version;
                if (!*clang_version) clang_version = toolchains[i].clang;
                if (!*swift_version) swift_version = toolchains[i].swift;
                break;
            }
        }
        if (!nfd_exe_record(state, XX_NFD_GROUP_TOOL, "TOOL", sdk_names[build.sdk], sdk_version, "", pd) ||
            !nfd_exe_record(state, XX_NFD_GROUP_TOOL, "TOOL", "XCODE", xcode, "", pd))
            return false;
    }
    objc = build.objc ? "Objective-C" : "";
    if (gcc && !nfd_exe_record(state, XX_NFD_GROUP_COMPILER, "COMPILER", "GCC", "", objc, pd)) return false;
    if ((!gcc || *clang_version) && !nfd_exe_record(state, XX_NFD_GROUP_COMPILER, "COMPILER", "CLANG", clang_version, objc, pd)) return false;
    if ((swift || *swift_version) && !nfd_exe_record(state, XX_NFD_GROUP_COMPILER, "COMPILER", "SWIFT", swift_version, "", pd)) return false;
    if (*build.linker && !nfd_exe_record(state, XX_NFD_GROUP_LINKER, "LINKER", "XCODELINKER", build.linker, "", pd)) return false;
    return !build.signed_code || nfd_exe_record(state, XX_NFD_GROUP_SIGN_TOOL, "SIGNTOOL", "CODESIGN", "", "", pd);

no_memory:
    xx_pd_set_error(pd, XXFC_ERR_OUT_OF_MEMORY, "Cannot allocate Mach-O metadata cursor");
    return false;
}

bool xx_nfd_mach_scan(xx_nfd_binary_state *state, xx_pd_struct *pd)
{
    static const char *const types[] = {"Unknown", "OBJECT",     "EXECUTE", "FVMLIB",      "CORE",    "PRELOAD",     "DYLIB",    "DYLINKER",
                                        "BUNDLE",  "DYLIB_STUB", "DSYM",    "KEXT_BUNDLE", "FILESET", "GPU_EXECUTE", "GPU_DYLIB"};
    xx_macho_inspection mach = {0};
    xx_macho reader;
    xx_macho_header header;
    bool ok = true;

    xx_macho_init(&reader, state->device, 0);
    /* OS inspection also collects LC_LOAD_DYLIB names. Skip unrelated symbol and export data. */
    if (xx_macho_get_header(&reader.format, &header, NULL) && header.ncmds && header.file_type < sizeof(types) / sizeof(types[0]) &&
        xx_macho_inspect_os_from_device(&mach, state->device, pd)) {
        state->file_type = header.is_64 ? XX_FILE_TYPE_MACHO64 : XX_FILE_TYPE_MACHO32;
        ok = nfd_exe_os(state, mach_os(mach.sOsName), mach.sOsVersion, mach.sArch, header.is_64 ? "64-bit" : "32-bit", types[header.file_type],
                        header.big_endian, pd) &&
             mach_tools(state, &mach, &reader, pd);
    }
    xx_macho_inspect_free(&mach);
    xx_macho_destroy(&reader);
    return ok && !xx_pd_is_stopped(pd);
}
