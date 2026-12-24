/* Copyright (c) 2026 hors <horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 * Frontend compatibility bridge to the format-owned native reader factories. */
#include "xxfc_readers.h"
#ifdef XFU_SUPPORT_FORMAT_TAR
#include "xxfclib/formats/archive/tar/xx_tar.h"
#endif
#include "xxfclib/formats/archive/zip/xx_zip.h"
#if XFU_FORMAT_SUPPORT_FULL
#include "xxfclib/formats/archive/uue/xx_uue.h"
#include "xxfclib/formats/archive/sfx_lha/xx_sfx_lha.h"
#include "xxfclib/formats/archive/sfx_zipcentral/xx_sfx_zipcentral.h"
#include "xxfclib/formats/archive/yenc_encoded_file/xx_yenc_encoded_file.h"
#include "xxfclib/formats/filesystem/gpt/xx_gpt.h"
#include "xxfclib/formats/filesystem/mbr/xx_mbr.h"
#include "xxfclib/formats/archive/bigaf/xx_bigaf.h"
#include "xxfclib/formats/archive/chz/xx_chz.h"
#include "xxfclib/formats/archive/sfx_chz/xx_sfx_chz.h"
#include "xxfclib/formats/archive/spis/xx_spis.h"
#include "xxfclib/formats/archive/swag/xx_swag.h"
#include "xxfclib/formats/archive/sfx_swag/xx_sfx_swag.h"
#include "xxfclib/formats/other/base64/xx_base64.h"
#include "xxfclib/formats/xx_legacy_archive.h"
#endif
#include <string.h>

typedef struct xxfc_reader_alias {
    const char *name;
    xx_file_type_t type;
} xxfc_reader_alias;
static const xxfc_reader_alias aliases[] = {
#if !XFU_FORMAT_SUPPORT_FULL
#define XX_SUPPORTED_FORMAT(type, name, label) {#name, XX_FILE_TYPE_##type},
#include "xxfclib/formats/xx_format_support_rows.inc"
#undef XX_SUPPORTED_FORMAT
#ifdef XFU_SUPPORT_FORMAT_ZIP
    {"zip64", XX_FILE_TYPE_ZIP64},
#endif
#ifdef XFU_SUPPORT_FORMAT_7ZIP
    {"7z", XX_FILE_TYPE_7ZIP},
#endif
#ifdef XFU_SUPPORT_FORMAT_GZ
    {"gzip", XX_FILE_TYPE_GZ},
#endif
#ifdef XFU_SUPPORT_FORMAT_BZ2
    {"bzip2", XX_FILE_TYPE_BZ2},
#endif
#ifdef XFU_SUPPORT_FORMAT_SONY_PS3_PUP
    {"sony_ps3_pup", XX_FILE_TYPE_SONY_PS3_PUP},
    {"sony_psvita_pup", XX_FILE_TYPE_SONY_PSVITA_PUP},
    {"sony_slb2", XX_FILE_TYPE_SONY_SLB2},
#endif
#ifdef XFU_SUPPORT_FORMAT_SONY_PS4_PKG
    {"sony_ps5_pkg", XX_FILE_TYPE_SONY_PS5_PKG},
#endif
#else
    {"7z", XX_FILE_TYPE_7ZIP},
    {"gzip", XX_FILE_TYPE_GZ},
    {"bzip2", XX_FILE_TYPE_BZ2},
    {"compress", XX_FILE_TYPE_UNIX_COMPRESS},
    {"txt", XX_FILE_TYPE_TEXT},
    {"executable_overlay", XX_FILE_TYPE_EXECUTABLE_OVERLAY},
    {"py2exe", XX_FILE_TYPE_PY2EXE},
    {"nuitka_onefile", XX_FILE_TYPE_NUITKA_ONEFILE},
    {"scummvm_dxa", XX_FILE_TYPE_SCUMMVM_DXA},
    {"apple_diags", XX_FILE_TYPE_APPLE_DIAGS},
    {"eid", XX_FILE_TYPE_EID},
    {"installjammer", XX_FILE_TYPE_INSTALLJAMMER},
    {"crap02", XX_FILE_TYPE_INSTALLJAMMER},
    {"patchwise", XX_FILE_TYPE_PATCHWISE},
    {"zsb", XX_FILE_TYPE_PATCHWISE},
    {"secura", XX_FILE_TYPE_SECURA},
    {"sac", XX_FILE_TYPE_SECURA},
    {"self_unstuffer", XX_FILE_TYPE_SELF_UNSTUFFER},
    {"unstuffer", XX_FILE_TYPE_SELF_UNSTUFFER},
    {"starforce_ovl", XX_FILE_TYPE_STARFORCE_OVL},
    {"ovl", XX_FILE_TYPE_STARFORCE_OVL},
    {"sod_installer", XX_FILE_TYPE_SOD_INSTALLER},
    {"pe_rawfile", XX_FILE_TYPE_PE_RAWFILE},
    {"pklite", XX_FILE_TYPE_PKLITE},
    {"dfsee", XX_FILE_TYPE_DFSEE_IMZ},
    {"dfsee_imz", XX_FILE_TYPE_DFSEE_IMZ},
    {"dh", XX_FILE_TYPE_DH},
    {"djcomp", XX_FILE_TYPE_DJCOMP},
    {"dpc", XX_FILE_TYPE_DPC},
    {"dsl1", XX_FILE_TYPE_DSL1},
    {"dwc", XX_FILE_TYPE_DWC},
    {"fury_dat", XX_FILE_TYPE_FURY_DAT},
    {"fury", XX_FILE_TYPE_FURY_DAT},
    {"mas_pack", XX_FILE_TYPE_MAS_PACK},
    {"mas", XX_FILE_TYPE_MAS_PACK},
    {"demonstar_glb", XX_FILE_TYPE_DEMONSTAR_GLB},
    {"demonstar", XX_FILE_TYPE_DEMONSTAR_GLB},
    {"carman", XX_FILE_TYPE_CARMAN},
    {"cbm_ark", XX_FILE_TYPE_CBM_ARK},
    {"ark", XX_FILE_TYPE_CBM_ARK},
    {"cwc", XX_FILE_TYPE_CWC},
    {"causeway", XX_FILE_TYPE_CWC},
    {"csd", XX_FILE_TYPE_CSD},
    {"fixpak", XX_FILE_TYPE_CSD},
    {"consplus", XX_FILE_TYPE_CONSPLUS_DB},
    {"consultant_plus", XX_FILE_TYPE_CONSPLUS_DB},
    {"c64_sda", XX_FILE_TYPE_C64_SDA},
    {"sda", XX_FILE_TYPE_C64_SDA},
    {"cpff", XX_FILE_TYPE_CPFF},
    {"compaq_msgdata", XX_FILE_TYPE_COMPAQ_MSGDATA},
    {"msgdata", XX_FILE_TYPE_COMPAQ_MSGDATA},
    {"chasm_csid", XX_FILE_TYPE_CHASM_CSID},
    {"c64s", XX_FILE_TYPE_C64S},
    {"createinstall_pak", XX_FILE_TYPE_CREATEINSTALL_PAK},
    {"chieflz_v1", XX_FILE_TYPE_CHIEFLZ_V1},
    {"ebt", XX_FILE_TYPE_EBT},
    {"alphaskin_asz", XX_FILE_TYPE_ALPHASKIN_ASZ},
    {"gta_img_v1", XX_FILE_TYPE_GTA_IMG_V1},
    {"onestore", XX_FILE_TYPE_ONESTORE},
    {"cisco_sgz", XX_FILE_TYPE_CISCO_SGZ},
    {"sygic_pak", XX_FILE_TYPE_SYGIC_PAK},
    {"simh_tap", XX_FILE_TYPE_SIMH_TAP},
    {"tinstall", XX_FILE_TYPE_TINSTALL},
    {"angelica", XX_FILE_TYPE_ANGELICA},
    {"installshield_java", XX_FILE_TYPE_INSTALLSHIELD_JAVA},
    {"instyler_sfx", XX_FILE_TYPE_INSTYLER_SFX},
    {"setup_specialist", XX_FILE_TYPE_SETUP_SPECIALIST},
    {"mioplanet", XX_FILE_TYPE_MIOPLANET},
    {"sax_setup", XX_FILE_TYPE_SAX_SETUP},
    {"chilkat_sfx", XX_FILE_TYPE_CHILKAT_SFX},
    {"stardust_sfx", XX_FILE_TYPE_STARDUST_SFX},
    {"fxc", XX_FILE_TYPE_FXC},
    {"mikrotik_npk", XX_FILE_TYPE_MIKROTIK_NPK},
    {"readimg", XX_FILE_TYPE_READIMG},
    {"netzip_uleb", XX_FILE_TYPE_NETZIP_ULEB},
    {"rnsetup", XX_FILE_TYPE_RNSETUP},
    {"nyf", XX_FILE_TYPE_NYF},
    {"sky_dnr", XX_FILE_TYPE_SKY_DNR},
    {"impressions_res", XX_FILE_TYPE_IMPRESSIONS_RES},
    {"cork", XX_FILE_TYPE_CORK},
    {"cvrb", XX_FILE_TYPE_CVRB},
    {"caere", XX_FILE_TYPE_CVRB},
    {"cpz", XX_FILE_TYPE_CPZ},
    {"cpshrink", XX_FILE_TYPE_CPZ},
    {"cadc", XX_FILE_TYPE_CADC},
    {"squirrel", XX_FILE_TYPE_SQUIRREL},
    {"dotnet_bundle", XX_FILE_TYPE_DOTNET_BUNDLE},
    {"installshield_script_setup", XX_FILE_TYPE_INSTALLSHIELD_SCRIPT_SETUP},
    {"msi_resource", XX_FILE_TYPE_MSI_RESOURCE},
    {"msi_package", XX_FILE_TYPE_MSI_PACKAGE},
    {"node_pkg", XX_FILE_TYPE_NODE_PKG},
    {"chromium_mini_installer", XX_FILE_TYPE_CHROMIUM_MINI_INSTALLER},
    {"msmpi_bootstrapper", XX_FILE_TYPE_MSMPI_BOOTSTRAPPER},
    {"splashtop_unpackc", XX_FILE_TYPE_SPLASHTOP_UNPACKC},
    {"autohotkey_compiled", XX_FILE_TYPE_AUTOHOTKEY_COMPILED},
    {"omaha_meta_installer", XX_FILE_TYPE_OMAHA_META_INSTALLER},
    {"dotnet_resources_archive", XX_FILE_TYPE_DOTNET_RESOURCES_ARCHIVE},
    {"install4j", XX_FILE_TYPE_INSTALL4J},
    {"sumatra_lzsa", XX_FILE_TYPE_SUMATRA_LZSA},
    {"calibre_portable", XX_FILE_TYPE_CALIBRE_PORTABLE},
    {"palminput_360", XX_FILE_TYPE_PALMINPUT_360},
    {"car", XX_FILE_TYPE_CADC},
    {"sod_package", XX_FILE_TYPE_SOD_INSTALLER},
    {"pftw_pkg", XX_FILE_TYPE_PFTW_PKG},
    {"pftw", XX_FILE_TYPE_PFTW_PKG},
    {"obl", XX_FILE_TYPE_INSTALLSHIELD_OBL},
    {"installshield_obl", XX_FILE_TYPE_INSTALLSHIELD_OBL},
    {"stor", XX_FILE_TYPE_STOR_RESOURCE},
    {"stor_resource", XX_FILE_TYPE_STOR_RESOURCE},
    {"natata", XX_FILE_TYPE_NATATA_EBOOK},
    {"natata_ebook", XX_FILE_TYPE_NATATA_EBOOK},
    {"Executable overlay", XX_FILE_TYPE_EXECUTABLE_OVERLAY},
    {"tar_lz", XX_FILE_TYPE_TAR_LZIP},
    {"tar_zst", XX_FILE_TYPE_TAR_ZSTD},
#include "xxfc_reader_aliases.inc"
#endif
};

static bool same_name(const char *a, const char *b)
{
    if (!a || !b) return false;
    while (*a || *b) {
        unsigned char x, y;
        while (*a && !((*a >= 'a' && *a <= 'z') || (*a >= 'A' && *a <= 'Z') || (*a >= '0' && *a <= '9'))) ++a;
        while (*b && !((*b >= 'a' && *b <= 'z') || (*b >= 'A' && *b <= 'Z') || (*b >= '0' && *b <= '9'))) ++b;
        x = (unsigned char)*a;
        y = (unsigned char)*b;
        if (x >= 'A' && x <= 'Z') x += 'a' - 'A';
        if (y >= 'A' && y <= 'Z') y += 'a' - 'A';
        if (x != y) return false;
        if (!x) return true;
        ++a;
        ++b;
    }
    return true;
}

static void set_name(xxfc_opened *opened, const char *name)
{
    size_t n = 0;
    if (!name) name = "unknown";
    while (*name && n + 1 < sizeof(opened->name_storage)) {
        unsigned char c = (unsigned char)*name++;
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        opened->name_storage[n++] = (char)c;
    }
    opened->name_storage[n] = '\0';
    opened->reader_name = opened->name_storage;
}

static xx_file_type_t named_type(const char *name)
{
    size_t i;
    for (i = 0; i < sizeof(aliases) / sizeof(aliases[0]); ++i)
        if (same_name(name, aliases[i].name)) return aliases[i].type;
    return XX_FILE_TYPE_UNKNOWN;
}

bool xxfc_open_type(xxfc_opened *opened, xx_io_device *device, int64_t base, xx_file_type_t type)
{
    Abstractformat *format;
    if (!opened || !device || base < 0) return false;
    format = xx_format_create_reader(type, device, base);
    if (!format) return false;
    if (type == XX_FILE_TYPE_ZIP || type == XX_FILE_TYPE_ZIP64) ((xx_zip *)format)->allow_leading_data = true;
    memset(opened, 0, sizeof(*opened));
    opened->format = format;
    opened->type = type;
    set_name(opened, xx_format_file_type_to_string(type));
    return true;
}

bool xxfc_open_named(xxfc_opened *opened, xx_io_device *device, int64_t base, const char *name)
{
    xx_file_type_t type = named_type(name);
    if (type == XX_FILE_TYPE_UNKNOWN || !xxfc_open_type(opened, device, base, type)) return false;
    set_name(opened, name);
    return true;
}

void xxfc_close(xxfc_opened *opened)
{
    if (!opened) return;
    if (opened->format) xx_format_free_reader(opened->format);
    memset(opened, 0, sizeof(*opened));
}

static bool validate(xxfc_opened *opened, const char *password, xx_pd_struct *pd)
{
    Abstractformat *f = opened->format;
    if (!f || (pd && xx_pd_is_stopped(pd))) return false;
    if (password && !xx_format_set_password(f, password)) return false;
    if (!xx_format_is_valid(f, pd) || !xx_format_handle_base_info(f, pd) || !f->create_archive_records_reading || !f->get_current_archive_record ||
        !f->unpack_current_archive_record)
        return false;
    if (f->file_type != XX_FILE_TYPE_UNKNOWN) opened->type = f->file_type;
    return true;
}

bool xxfc_open_extension_fast(xxfc_opened *opened, xx_io_device *device, int64_t base, const char *path, xx_pd_struct *pd)
{
    xx_file_type_t type = xx_format_get_file_type_extension(path);
    if (type == XX_FILE_TYPE_UNKNOWN || !xxfc_open_type(opened, device, base, type)) return false;
    if (validate(opened, NULL, pd)) return true;
    xxfc_close(opened);
    return false;
}

bool xxfc_open_extension(xxfc_opened *opened, xx_io_device *device, int64_t base, const char *path, xx_pd_struct *pd)
{
    const char *suffix;
    size_t i;
    if (xxfc_open_extension_fast(opened, device, base, path, pd)) return true;
    if (!path || (suffix = strrchr(path, '.')) == NULL) return false;
    for (i = 0; i < sizeof(aliases) / sizeof(aliases[0]); ++i) {
        if (pd && xx_pd_is_stopped(pd)) break;
        if (!same_name(suffix + 1, aliases[i].name) || !xxfc_open_type(opened, device, base, aliases[i].type)) continue;
        if (validate(opened, NULL, pd)) return true;
        xxfc_close(opened);
    }
    return false;
}

bool xxfc_open_fallback(xxfc_opened *opened, xx_io_device *device, int64_t base, const char *path, const char *password, xx_file_type_t previous, xx_pd_struct *pd)
{
    xx_list_t *handles;
    size_t i;
    (void)path;
    if (base != 0 || (pd && xx_pd_is_stopped(pd))) return false;
    handles = xx_format_get_unpack_handle_types_device(device, true);
    if (!handles) return false;
    for (i = 0; i < xx_list_count(handles); ++i) {
        xx_unpack_handle_t handle = *(const xx_unpack_handle_t *)xx_list_at(handles, i);
        xx_file_type_t type = handle.type;
        if (type == previous || (pd && xx_pd_is_stopped(pd)) || !xxfc_open_type(opened, device, base, type)) continue;
        if (validate(opened, password, pd)) {
            xx_list_destroy(handles);
            return true;
        }
        xxfc_close(opened);
    }
    xx_list_destroy(handles);
    return false;
}

Abstractformat *xxfc_make_writer(const char *name, xx_io_device *output, xxfc_release_fn *release)
{
    xx_file_type_t type = named_type(name);
    Abstractformat *format;
    if (release) *release = NULL;
    if (type == XX_FILE_TYPE_UNKNOWN || !output) return NULL;
    format = xx_format_create_reader(type, output, 0);
    if (!format) return NULL;
    if (!format->create_archive_records_writing || !format->pack_archive_record) {
        xx_format_free_reader(format);
        return NULL;
    }
    if (release) *release = xx_format_free_reader;
    return format;
}

void xxfc_attach_source_files(xxfc_opened *opened, const char *path)
{
    /* Native readers borrow their device, which retains the source path and
     * volume set. No helper executable or separate filename factory is used. */
    (void)opened;
    (void)path;
}

void xxfc_refresh_sevenzip_type(xxfc_opened *opened)
{
    if (opened && opened->format && opened->format->file_type != XX_FILE_TYPE_UNKNOWN) opened->type = opened->format->file_type;
}

bool xxfc_reader_uses_helper(const xxfc_opened *opened)
{
    const char *name = opened ? opened->reader_name : NULL;
    return name && (strstr(name, "engine") != NULL || strstr(name, "backend") != NULL);
}

bool xxfc_is_incomplete(const xxfc_opened *opened)
{
    xx_file_type_t type;
    if (!opened || !opened->format) return false;
    type = opened->format->file_type != XX_FILE_TYPE_UNKNOWN ? opened->format->file_type : opened->type;
#ifdef XFU_SUPPORT_FORMAT_TAR
    if (xx_tar_compressed_is_incomplete(opened->format)) return true;
#endif
    /* Destructors can be identical across native formats and folded by the
     * linker. Use the reader's actual enum identity before concrete casts. */
    if (type == XX_FILE_TYPE_ZIP || type == XX_FILE_TYPE_ZIP64) return ((const xx_zip *)opened->format)->directory_damaged;

#if !XFU_FORMAT_SUPPORT_FULL
    return false;
#else
    if (type == XX_FILE_TYPE_BASE64) {
        const xx_base64 *archive = (const xx_base64 *)opened->format;
        /* Bare RFC 4648 text has no envelope terminator to lose. The native
         * reader aggregates termination across its wrapped members. */
        return archive->is_wrapped && !archive->is_terminated;
    }
    if (type == XX_FILE_TYPE_UUE) return !((const xx_uue *)opened->format)->is_terminated;
    if (type == XX_FILE_TYPE_YENC_ENCODED_FILE) return ((const xx_yenc_encoded_file *)opened->format)->is_incomplete;
    if (type == XX_FILE_TYPE_SFX_ZIPCENTRAL) return ((const xx_sfx_zipcentral *)opened->format)->inner_ready && ((const xx_sfx_zipcentral *)opened->format)->inner.directory_damaged;
    /* A protective table is read only when the GPT behind it cannot be. */
    if (type == XX_FILE_TYPE_MBR) return ((const xx_mbr *)opened->format)->is_truncated || ((const xx_mbr *)opened->format)->is_protective;
    if (type == XX_FILE_TYPE_GPT) return ((const xx_gpt *)opened->format)->is_truncated;
    if (type == XX_FILE_TYPE_SFX_LHA) return ((const xx_sfx_lha *)opened->format)->incomplete_tail;
    if (type == XX_FILE_TYPE_BIGAF) return !((const xx_bigaf *)opened->format)->is_complete;
    if (type == XX_FILE_TYPE_CHZ) return !((const xx_chz *)opened->format)->is_complete;
    if (type == XX_FILE_TYPE_SFX_CHZ) return !((const xx_sfx_chz *)opened->format)->is_complete;
    if (type == XX_FILE_TYPE_SPIS) return !((const xx_spis *)opened->format)->is_complete;
    if (type == XX_FILE_TYPE_SWAG) return !((const xx_swag *)opened->format)->is_complete;
    if (type == XX_FILE_TYPE_SFX_SWAG) return !((const xx_sfx_swag *)opened->format)->is_complete;
    switch (type) {
#include "xxfc_legacy_incomplete.inc"
        return ((const xx_legacy_archive_info *)opened->format)->incomplete;
        default: return false;
    }
#endif
}
