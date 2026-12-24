#include "xxfclib/formats/installer/tarma_installer/xx_tarma_installer.h"
/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#include "xx_format_additional.h"
#include "xxfclib/data/xx_data.h"
#include "xxfclib/formats/filesystem/dfsee_imz/xx_dfsee_imz.h"
#include "xxfclib/formats/archive/dh/xx_dh.h"
#include "xxfclib/formats/archive/djcomp/xx_djcomp.h"
#include "xxfclib/formats/archive/dpc/xx_dpc.h"
#include "xxfclib/formats/installer/dsl1/xx_dsl1.h"
#include "xxfclib/formats/archive/dwc/xx_dwc.h"
#include "xxfclib/formats/archive/stor_resource/xx_stor_resource.h"
#include "xxfclib/formats/archive/installshield_obl/xx_installshield_obl.h"
#include "xxfclib/formats/archive/pftw_pkg/xx_pftw_pkg.h"
#include "xxfclib/formats/archive/sod_installer/xx_sod_installer.h"
#include "xxfclib/formats/game/fury_dat/xx_fury_dat.h"
#include "xxfclib/formats/game/mas_pack/xx_mas_pack.h"
#include "xxfclib/formats/game/demonstar_glb/xx_demonstar_glb.h"
#include "xxfclib/formats/archive/carman/xx_carman.h"
#include "xxfclib/formats/archive/cbm_ark/xx_cbm_ark.h"
#include "xxfclib/formats/archive/cwc/xx_cwc.h"
#include "xxfclib/formats/archive/csd/xx_csd.h"
#include "xxfclib/formats/installer/instalit_data/xx_instalit_data.h"
#include "xxfclib/formats/archive/chieflz_v1/xx_chieflz_v1.h"
#include "xxfclib/formats/archive/ebt/xx_ebt.h"
#include "xxfclib/formats/archive/alphaskin_asz/xx_alphaskin_asz.h"
#include "xxfclib/formats/game/gta_img_v1/xx_gta_img_v1.h"
#include "xxfclib/formats/archive/onestore/xx_onestore.h"
#include "xxfclib/formats/archive/cisco_sgz/xx_cisco_sgz.h"
#include "xxfclib/formats/archive/sygic_pak/xx_sygic_pak.h"
#include "xxfclib/formats/installer/tinstall/xx_tinstall.h"
#include "xxfclib/formats/game/angelica/xx_angelica.h"
#include "xxfclib/formats/installer/installshield_java/xx_installshield_java.h"
#include "xxfclib/formats/installer/instyler_sfx/xx_instyler_sfx.h"
#include "xxfclib/formats/installer/setup_specialist/xx_setup_specialist.h"
#include "xxfclib/formats/installer/mioplanet/xx_mioplanet.h"
#include "xxfclib/formats/installer/sax_setup/xx_sax_setup.h"
#include "xxfclib/formats/installer/chilkat_sfx/xx_chilkat_sfx.h"
#include "xxfclib/formats/installer/stardust_sfx/xx_stardust_sfx.h"
#include "xxfclib/formats/archive/fxc/xx_fxc.h"
#include "xxfclib/formats/archive/mikrotik_npk/xx_mikrotik_npk.h"
#include "xxfclib/formats/filesystem/readimg/xx_readimg.h"
#include "xxfclib/formats/archive/netzip_uleb/xx_netzip_uleb.h"
#include "xxfclib/formats/installer/rnsetup/xx_rnsetup.h"
#include "xxfclib/formats/archive/nyf/xx_nyf.h"
#include "xxfclib/formats/archive/sky_dnr/xx_sky_dnr.h"
#include "xxfclib/formats/archive/createinstall_pak/xx_createinstall_pak.h"
#include "xxfclib/formats/game/impressions_res/xx_impressions_res.h"
#include "xxfclib/formats/archive/chasm_csid/xx_chasm_csid.h"
#include "xxfclib/formats/archive/compaq_msgdata/xx_compaq_msgdata.h"
#include "xxfclib/formats/archive/cpff/xx_cpff.h"
#include "xxfclib/formats/archive/c64_sda/xx_c64_sda.h"
#include "xxfclib/formats/archive/consplus/xx_consplus.h"
#include "xxfclib/algo/csdpack/xx_csdpack.h"
#include "xxfclib/formats/archive/cork/xx_cork.h"
#include "xxfclib/formats/archive/cvrb/xx_cvrb.h"
#include "xxfclib/formats/archive/cpz/xx_cpz.h"
#include "xxfclib/formats/archive/cadc/xx_cadc.h"
#include "xxfclib/formats/archive/starforce_ovl/xx_starforce_ovl.h"
#include "xxfclib/formats/archive/stuffit5/xx_stuffit5.h"
#include "xxfclib/formats/archive/self_unstuffer/xx_self_unstuffer.h"
#include "xxfclib/formats/archive/secura/xx_secura.h"
#include "xxfclib/formats/archive/patchwise/xx_patchwise.h"
#include "xxfclib/formats/archive/installjammer/xx_installjammer.h"
#include "xxfclib/formats/installer/natata_ebook/xx_natata_ebook.h"
#include "xxfclib/formats/archive/eid/xx_eid.h"
#include "xxfclib/formats/archive/apple_diags/xx_apple_diags.h"
#include "xxfclib/formats/filesystem/dmk/xx_dmk.h"
#include "xxfclib/formats/filesystem/mfs/xx_mfs.h"
#include "xxfclib/formats/filesystem/hfs/xx_hfs.h"
#include "xxfclib/formats/game/catsystem_kif/xx_catsystem_kif.h"
#include "xxfclib/formats/game/malie_lib/xx_malie_lib.h"
#include "xxfclib/formats/game/nexas_pac/xx_nexas_pac.h"
#include "xxfclib/formats/game/nitroplus_npa/xx_nitroplus_npa.h"
#include "xxfclib/formats/filesystem/ufs1/xx_ufs1.h"
#include "xxfclib/formats/filesystem/apple_dos33/xx_apple_dos33.h"
#include "xxfclib/formats/filesystem/apple_pascal/xx_apple_pascal.h"
#include "xxfclib/formats/game/nitroplus_npk2/xx_nitroplus_npk2.h"
#include "xxfclib/formats/filesystem/thomson_sap/xx_thomson_sap.h"
#include "xxfclib/formats/filesystem/exfat/xx_exfat.h"
#include "xxfclib/formats/game/majiro/xx_majiro.h"
#include "xxfclib/formats/game/wux/xx_wux.h"
#include "xxfclib/formats/filesystem/sdi/xx_sdi.h"
#include "xxfclib/formats/filesystem/nhd/xx_nhd.h"
#include "xxfclib/formats/filesystem/virtual98/xx_virtual98.h"
#include "xxfclib/formats/filesystem/xva/xx_xva.h"
#include "xxfclib/formats/game/qlie_pack/xx_qlie_pack.h"
#include "xxfclib/formats/filesystem/hfsplus/xx_hfsplus.h"
#include "xxfclib/formats/filesystem/partimage/xx_partimage.h"
#include "xxfclib/formats/filesystem/aaruformat/xx_aaruformat.h"
#include "xxfclib/formats/filesystem/acorn_adfs/xx_acorn_adfs.h"
#include "xxfclib/formats/game/gdi/xx_gdi.h"
#include "xxfclib/formats/filesystem/mds/xx_mds.h"
#include "xxfclib/formats/filesystem/cbm_d64/xx_cbm_d64.h"
#include "xxfclib/formats/filesystem/cbm_d71/xx_cbm_d71.h"
#include "xxfclib/formats/filesystem/cbm_d81/xx_cbm_d81.h"
#include "xxfclib/formats/filesystem/ccd/xx_ccd.h"
#include "xxfclib/formats/filesystem/cdrdao_toc/xx_cdrdao_toc.h"
#include "xxfclib/formats/filesystem/diskcopy42/xx_diskcopy42.h"
#include "xxfclib/formats/filesystem/acorn_dfs/xx_acorn_dfs.h"
#include "xxfclib/formats/filesystem/atari_dos2/xx_atari_dos2.h"
#include "xxfclib/formats/filesystem/apridisk/xx_apridisk.h"
#include "xxfclib/formats/filesystem/ti99_dsk/xx_ti99_dsk.h"
#include "xxfclib/formats/filesystem/apple_dos32/xx_apple_dos32.h"
#include "xxfclib/formats/filesystem/apple_dos33_32/xx_apple_dos33_32.h"
#include "xxfclib/formats/filesystem/cbm_d8x/xx_cbm_d8x.h"
#include "xxfclib/formats/filesystem/cbm_d67/xx_cbm_d67.h"
#include "xxfclib/formats/filesystem/cbm_d90/xx_cbm_d90.h"
#include "xxfclib/formats/filesystem/snatchit_cp2/xx_snatchit_cp2.h"
#include "xxfclib/formats/filesystem/pce_pri/xx_pce_pri.h"
#include "xxfclib/formats/filesystem/pce_pfi/xx_pce_pfi.h"
#include "xxfclib/formats/filesystem/pce_pfdc/xx_pce_pfdc.h"
#include "xxfclib/formats/filesystem/pce_pbi/xx_pce_pbi.h"
#include "xxfclib/formats/filesystem/pce_pbit/xx_pce_pbit.h"
#include "xxfclib/formats/filesystem/pce_tc/xx_pce_tc.h"
#include "xxfclib/formats/filesystem/pce_anadisk/xx_pce_anadisk.h"
#include "xxfclib/formats/filesystem/erofs/xx_erofs.h"
#include "xxfclib/formats/filesystem/ldbs/xx_ldbs.h"
#include "xxfclib/formats/filesystem/ldbst/xx_ldbst.h"
#include "xxfclib/formats/archive/bytekiller/xx_bytekiller.h"
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/memory/xx_memory.h"
#include <stdio.h>
#include "xxfclib/formats/filesystem/pmdiskcopy/xx_pmdiskcopy.h"
#include "xxfclib/formats/filesystem/qrst/xx_qrst.h"
#include "xxfclib/formats/archive/phar/xx_phar.h"
#include "xxfclib/formats/archive/bzip1/xx_bzip1.h"
#include "xxfclib/formats/archive/freeze/xx_freeze.h"
#include "xxfclib/formats/archive/lpak/xx_lpak.h"
#include "xxfclib/formats/archive/lha/xx_lha.h"
#include "xxfclib/formats/executable/starkit/xx_starkit.h"
#include "xxfclib/formats/other/gitobject/xx_gitobject.h"
#include "xxfclib/formats/game/bgi/xx_bgi.h"
#include "xxfclib/formats/game/bgi2/xx_bgi2.h"
#include "xxfclib/formats/archive/binscii/xx_binscii.h"
#include "xxfclib/formats/filesystem/blindwrite_5_6_image/xx_blindwrite_5_6_image.h"
#include "xxfclib/formats/filesystem/btrfs_stream/xx_btrfs_stream.h"
#include "xxfclib/formats/game/cpk/xx_cpk.h"
#include "xxfclib/formats/game/crt/xx_crt.h"
#include "xxfclib/formats/firmware/d_link_alpha_encimg_v2/xx_d_link_alpha_encimg_v2.h"
#include "xxfclib/formats/firmware/d_link_fpkg_cpkg/xx_d_link_fpkg_cpkg.h"
#include "xxfclib/formats/filesystem/daemon_tools_mdx/xx_daemon_tools_mdx.h"
#include "xxfclib/formats/archive/diet_compression/xx_diet_compression.h"
#include "xxfclib/formats/game/dxa/xx_dxa.h"
#include "xxfclib/formats/image/ea_fsh/xx_ea_fsh.h"
#include "xxfclib/formats/filesystem/ewf2_ex01/xx_ewf2_ex01.h"
#include "xxfclib/formats/filesystem/ewf2_lx01/xx_ewf2_lx01.h"
#include "xxfclib/formats/filesystem/ewf_l01/xx_ewf_l01.h"
#include "xxfclib/formats/audio/fmod_sample_bank/xx_fmod_sample_bank.h"
#include "xxfclib/formats/filesystem/gbi/xx_gbi.h"
#include "xxfclib/formats/filesystem/hsf/xx_hsf.h"
#include "xxfclib/formats/firmware/htc_nbh_rom_image/xx_htc_nbh_rom_image.h"
#include "xxfclib/formats/filesystem/hxc_hfe_extended/xx_hxc_hfe_extended.h"
#include "xxfclib/formats/filesystem/hxc_hfe_hddd_a2_variant/xx_hxc_hfe_hddd_a2_variant.h"
#include "xxfclib/formats/filesystem/hxc_hfe_v3/xx_hxc_hfe_v3.h"
#include "xxfclib/formats/document/hxs/xx_hxs.h"
#include "xxfclib/formats/filesystem/jffs2_old/xx_jffs2_old.h"
#include "xxfclib/formats/archive/kgb_archiver/xx_kgb_archiver.h"
#include "xxfclib/formats/game/livemaker/xx_livemaker.h"
#include "xxfclib/formats/game/maxis_far_archive/xx_maxis_far_archive.h"
#include "xxfclib/formats/filesystem/minix/xx_minix.h"
#include "xxfclib/formats/filesystem/moof/xx_moof.h"
#include "xxfclib/formats/archive/ms_dos_backup2/xx_ms_dos_backup2.h"
#include "xxfclib/formats/game/noa/xx_noa.h"
#include "xxfclib/formats/document/outlook_express_dbx_mailbox/xx_outlook_express_dbx_mailbox.h"
#include "xxfclib/formats/filesystem/partclone_image/xx_partclone_image.h"
#include "xxfclib/formats/archive/ppmd/xx_ppmd.h"
#include "xxfclib/formats/game/rpa/xx_rpa.h"
#include "xxfclib/formats/game/rpg_maker_rgssad/xx_rpg_maker_rgssad.h"
#include "xxfclib/formats/audio/sfark_compressed_soundfont/xx_sfark_compressed_soundfont.h"
#include "xxfclib/formats/installer/sis/xx_sis.h"
#include "xxfclib/formats/filesystem/spectrum_udi/xx_spectrum_udi.h"
#include "xxfclib/formats/filesystem/squashfs_sqlz/xx_squashfs_sqlz.h"
#include "xxfclib/formats/game/stos_memory_bank/xx_stos_memory_bank.h"
#include "xxfclib/formats/archive/stuffitx/xx_stuffitx.h"
#include "xxfclib/formats/filesystem/sufs/xx_sufs.h"
#include "xxfclib/formats/filesystem/nextstep_diskimage/xx_nextstep_diskimage.h"
#include "xxfclib/formats/archive/sfx_vms_dcx/xx_sfx_vms_dcx.h"
#include "xxfclib/formats/installer/oberon/xx_oberon.h"
#include "xxfclib/formats/installer/solitaire_deluxe/xx_solitaire_deluxe.h"
#include "xxfclib/formats/filesystem/sunvtoc/xx_sunvtoc.h"
#include "xxfclib/formats/game/telltale_ttarch/xx_telltale_ttarch.h"
#include "xxfclib/formats/filesystem/ufs2/xx_ufs2.h"
#include "xxfclib/formats/filesystem/uif/xx_uif.h"
#include "xxfclib/formats/game/valve_gcf_cache/xx_valve_gcf_cache.h"
#include "xxfclib/formats/game/valve_xzp/xx_valve_xzp.h"
#include "xxfclib/formats/filesystem/vmdk_cowd_sparse/xx_vmdk_cowd_sparse.h"
#include "xxfclib/formats/filesystem/vmdk_sesparse/xx_vmdk_sesparse.h"
#include "xxfclib/formats/firmware/xiaomi_hdr1/xx_xiaomi_hdr1.h"
#include "xxfclib/formats/firmware/xiaomi_hdr2/xx_xiaomi_hdr2.h"
#include "xxfclib/formats/game/xp3/xx_xp3.h"
#include "xxfclib/formats/archive/xpk_compressed_file/xx_xpk_compressed_file.h"
#include "xxfclib/formats/archive/yenc_encoded_file/xx_yenc_encoded_file.h"
#include "xxfclib/formats/game/ypf/xx_ypf.h"
#include "xxfclib/formats/archive/bga/xx_bga.h"

static bool probe_read_exact(xx_io_device *device, unsigned char *buffer, size_t size)
{
    size_t done = 0U;
    while (done < size) {
        ssize_t got = xx_io_read(device, buffer + done, size - done);
        if (got <= 0 || (size_t)got > size - done) return false;
        done += (size_t)got;
    }
    return true;
}

/* Validate anchors with bounded reads. Negative offsets are relative to EOF. */
static bool matches(xx_io_device *device, const unsigned char *prefix, size_t prefix_size, int64_t size, int64_t offset, const unsigned char *bytes, size_t count)
{
    unsigned char buffer[32];
    if (offset < 0) offset += size;
    if (count > sizeof(buffer) || offset < 0 || offset > size || (int64_t)count > size - offset) return false;
    if (offset <= (int64_t)prefix_size && count <= prefix_size - (size_t)offset) return xx_rt_memcmp(prefix + (size_t)offset, bytes, count) == 0;
    return xx_io_seek64(device, offset, SEEK_SET) == 0 && probe_read_exact(device, buffer, count) && xx_rt_memcmp(buffer, bytes, count) == 0;
}

/* The FTSV launcher has more than one executable header.  Its distinctive
 * archive banner may be a few kilobytes into the image, so check a bounded
 * prefix before asking the reader to validate and decode the full stream. */
static bool has_vms_dcx_ftsv_banner(xx_io_device *device, int64_t size)
{
    static const unsigned char banner[] = "OpenVMS DCX FTSV Compressed File";
    unsigned char block[4096];
    int64_t limit = size < 1024 * 1024 ? size : 1024 * 1024;
    int64_t at = 0;
    size_t i;
    if (!device || limit < (int64_t)(sizeof(banner) - 1U)) return false;
    while (at < limit) {
        size_t take = (size_t)(limit - at);
        if (take > sizeof(block)) take = sizeof(block);
        if (xx_io_seek64(device, at, SEEK_SET) != 0 || !probe_read_exact(device, block, take)) return false;
        for (i = 0U; i + sizeof(banner) - 1U <= take; ++i) {
            if (xx_rt_memcmp(block + i, banner, sizeof(banner) - 1U) == 0) return true;
        }
        if (take <= sizeof(banner) - 1U) break;
        at += (int64_t)(take - (sizeof(banner) - 2U));
    }
    return false;
}

/* End of the furthest PE section's raw data (the overlay start), from the
 * 64-byte prefix and one bounded read of the section table. */
static bool pe_overlay_end(xx_io_device *device, const unsigned char *prefix, size_t prefix_size, int64_t size, int64_t *overlay)
{
    unsigned char head[24], table[96U * 40U];
    uint32_t pe, count, opt, i;
    int64_t end = 0;
    if (prefix_size < 64U || prefix[0] != 'M' || prefix[1] != 'Z') return false;
    pe = xx_data_get_u32(prefix + 0x3C, 4, 0, false);
    if (pe < 0x40U || (int64_t)pe + 24 > size) return false;
    if (xx_io_seek64(device, pe, SEEK_SET) != 0 || !probe_read_exact(device, head, sizeof(head)) || xx_rt_memcmp(head, "PE\0\0", 4U)) return false;
    count = xx_data_get_u16(head + 6, 2, 0, false);
    opt = xx_data_get_u16(head + 20, 2, 0, false);
    if (!count || count > 96U || (int64_t)pe + 24 + opt + (int64_t)count * 40 > size) return false;
    if (xx_io_seek64(device, (int64_t)pe + 24 + opt, SEEK_SET) != 0 || !probe_read_exact(device, table, (size_t)count * 40U)) return false;
    for (i = 0; i < count; ++i) {
        uint32_t raw = xx_data_get_u32(table + i * 40U + 16U, 4, 0, false), at = xx_data_get_u32(table + i * 40U + 20U, 4, 0, false);
        if (raw && (int64_t)at + raw > end) end = (int64_t)at + raw;
    }
    if (end <= 0 || end > size) return false;
    *overlay = end;
    return true;
}

xx_file_type_t xx_format_detect_additional(xx_io_device *device)
{
    int64_t saved, size;
    unsigned char prefix[64] = {0};
    size_t prefix_size;
    xx_file_type_t result = XX_FILE_TYPE_UNKNOWN;
    if (!device) return result;
    saved = xx_io_tell(device);
    if (saved < 0) saved = 0;
    size = xx_io_total_size(device);
    if (size <= 0) goto done;
    prefix_size = size < (int64_t)sizeof(prefix) ? (size_t)size : sizeof(prefix);
    if (xx_io_seek64(device, 0, SEEK_SET) != 0 || !probe_read_exact(device, prefix, prefix_size)) goto done;
    if (size >= 14 && (!xx_rt_memcmp(prefix, "tiz1", 4) || !xx_rt_memcmp(prefix, "tiz2", 4))) {
        xx_tarma_installer *reader = xx_tarma_installer_create(device, 0);
        bool valid = reader && xx_tarma_installer_check_is_valid(&reader->format, NULL);
        xx_tarma_installer_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_TARMA_INSTALLER;
            goto done;
        }
    }
    /* TInstall (Delphi component) self-extractor: "\x0ESELFEXTRACTING" trailer
     * at the end of the file, two archives of zlib members before it. */
    if (size >= 0x100 && xx_tinstall_is_valid_device(device, 0)) {
        result = XX_FILE_TYPE_TINSTALL;
        goto done;
    }
    /* Angelica File Package (.pck, Perfect World engine): two magic words. */
    if (prefix_size >= 16U && xx_data_get_u32(prefix, 4, 0, false) == 0x4DCA23EFU && xx_data_get_u32(prefix + 8, 4, 0, false) == 0x56A089B7U &&
        xx_angelica_fast_detect(device, 0, false)) {
        result = XX_FILE_TYPE_ANGELICA;
        goto done;
    }
    /* Sax Setup: "SaxSetup" ends the file. */
    if (size >= 0x400 && prefix[0] == 'M' && prefix[1] == 'Z' && matches(device, prefix, prefix_size, size, -8, (const unsigned char *)"SaxSetup", 8U) &&
        xx_sax_setup_fast_detect(device, 0, false)) {
        result = XX_FILE_TYPE_SAX_SETUP;
        goto done;
    }
    /* InstallShield Java Edition launcher: the last u32 names the overlay,
     * whose first record name starts with "isj". */
    if (size >= 0x400 && prefix[0] == 'M' && prefix[1] == 'Z') {
        unsigned char tail[4];
        uint32_t first;
        if (xx_io_seek64(device, size - 4, SEEK_SET) == 0 && probe_read_exact(device, tail, 4U) && (first = xx_data_get_u32(tail, 4, 0, false)) >= 0x40U &&
            (int64_t)first + 16 < size && matches(device, prefix, prefix_size, size, (int64_t)first, (const unsigned char *)"isj", 3U)) {
            xx_installshield_java *reader = xx_installshield_java_create(device, 0);
            bool valid = reader && xx_installshield_java_check_is_valid(&reader->format, NULL);
            xx_installshield_java_free(reader);
            if (valid) {
                result = XX_FILE_TYPE_INSTALLSHIELD_JAVA;
                goto done;
            }
        }
    }
    /* TGC Setup Specialist: a "TGCF" trailer ends the file (NE and PE stubs),
     * or a signed PE has "TGCF" at its overlay. */
    if (size >= 0x400 && prefix[0] == 'M' && prefix[1] == 'Z') {
        int64_t overlay = 0;
        if (matches(device, prefix, prefix_size, size, -10, (const unsigned char *)"TGCF\0\0", 6U) ||
            (pe_overlay_end(device, prefix, prefix_size, size, &overlay) && matches(device, prefix, prefix_size, size, overlay, (const unsigned char *)"TGCF", 4U))) {
            xx_setup_specialist *reader = xx_setup_specialist_create(device, 0);
            bool valid = reader && xx_setup_specialist_check_is_valid(&reader->format, NULL);
            xx_setup_specialist_free(reader);
            if (valid) {
                result = XX_FILE_TYPE_SETUP_SPECIALIST;
                goto done;
            }
        }
    }
    /* PE stubs with a magic at the overlay: Instyler SFX ("IS" 01 1A),
     * Mioplanet ("[(*|*)]MZ"), Chilkat SFX and Stardust SFX (8 bytes). */
    if (size >= 0x400 && prefix[0] == 'M' && prefix[1] == 'Z') {
        static const unsigned char chilkat_magic[8] = {0x07, 0xD2, 0x6C, 0xBF, 0x21, 0x59, 0xAB, 0xAA};
        static const unsigned char stardust_magic[8] = {0x78, 0x56, 0x34, 0x12, 0x78, 0x56, 0x34, 0x12};
        int64_t overlay = 0;
        unsigned char head[9];
        if (pe_overlay_end(device, prefix, prefix_size, size, &overlay) && overlay + 16 <= size && xx_io_seek64(device, overlay, SEEK_SET) == 0 &&
            probe_read_exact(device, head, sizeof(head))) {
            if (!xx_rt_memcmp(head, "IS\x01\x1a", 4U)) {
                xx_instyler_sfx *reader = xx_instyler_sfx_create(device, 0);
                bool valid = reader && xx_instyler_sfx_check_is_valid(&reader->format, NULL);
                xx_instyler_sfx_free(reader);
                if (valid) {
                    result = XX_FILE_TYPE_INSTYLER_SFX;
                    goto done;
                }
            } else if (!xx_rt_memcmp(head, "[(*|*)]MZ", 9U)) {
                if (xx_mioplanet_fast_detect(device, 0, false)) {
                    result = XX_FILE_TYPE_MIOPLANET;
                    goto done;
                }
            } else if (!xx_rt_memcmp(head, chilkat_magic, 8U)) {
                if (xx_chilkat_sfx_fast_detect(device, 0, false)) {
                    result = XX_FILE_TYPE_CHILKAT_SFX;
                    goto done;
                }
            } else if (!xx_rt_memcmp(head, stardust_magic, 8U)) {
                if (xx_stardust_sfx_fast_detect(device, 0, false)) {
                    result = XX_FILE_TYPE_STARDUST_SFX;
                    goto done;
                }
            }
        }
    }
    /* FlexCompress (FXC): ZIP-shaped records under 'a\' 04 05 ... "AA" 05 06. */
    if (size >= 98 && prefix_size >= 4U && xx_data_get_u32(prefix, 4, 0, false) == 0x05045C61U &&
        matches(device, prefix, prefix_size, size, -22, (const unsigned char *)"AA\x05\x06", 4U) && xx_fxc_fast_detect(device, 0, false)) {
        result = XX_FILE_TYPE_FXC;
        goto done;
    }
    /* MikroTik RouterOS package: 1e f1 d0 ba, u32 part size. */
    if (size >= 14 && prefix_size >= 8U && xx_data_get_u32(prefix, 4, 0, false) == 0xBAD0F11EU &&
        (int64_t)xx_data_get_u32(prefix + 4, 4, 0, false) + 8 <= size && xx_mikrotik_npk_fast_detect(device, 0, false)) {
        result = XX_FILE_TYPE_MIKROTIK_NPK;
        goto done;
    }
    /* ReadImg floppy image: 0xff fill, "RR" at 0x1fe, FAT image at 0x400. */
    if (size >= 0x600 && prefix_size >= 16U && prefix[0] == 0xFFU && prefix[15] == 0xFFU &&
        matches(device, prefix, prefix_size, size, 0x1fe, (const unsigned char *)"RR", 2U) && xx_readimg_detect(device, 0) == XX_FILE_TYPE_READIMG) {
        result = XX_FILE_TYPE_READIMG;
        goto done;
    }
    /* Netzip XZipSFX with a ULEB106 solid archive: the SFX marker behind the PE
     * sections and the CRC-32 of the 36-byte archive header. */
    if (size >= 0x400 && prefix[0] == 'M' && prefix[1] == 'Z' && xx_netzip_uleb_is_valid_device(device, 0)) {
        result = XX_FILE_TYPE_NETZIP_ULEB;
        goto done;
    }
    /* RNSetup 6.0 (RealNetworks): a ".rzt" directory in the BINARY/ARCHIVE
     * resource; a few bounded reads, nothing is decoded. */
    if (size >= 0x400 && prefix[0] == 'M' && prefix[1] == 'Z' && xx_rnsetup_is_valid_device(device, 0)) {
        result = XX_FILE_TYPE_RNSETUP;
        goto done;
    }
    /* myBase NYF database: "uT1" 01 at 0 (".ssgindex" index-only copies are refused by the reader). */
    if (size >= 0x80 && prefix_size >= 4U && xx_data_get_u32(prefix, 4, 0, false) == 0x01315475U && xx_nyf_fast_detect(device, 0, false)) {
        result = XX_FILE_TYPE_NYF;
        goto done;
    }
    /* Beneath a Steel Sky sky.dnr / sky.dsk pair: only a file named *.dnr
     * (size 4 + 8 * count) or *.dsk with the companion beside it; the reader
     * checks every directory entry against the .dsk. */
    if (size >= 12 && xx_sky_dnr_candidate(device, prefix, prefix_size, size) && xx_sky_dnr_fast_detect(device, 0, false)) {
        result = XX_FILE_TYPE_SKY_DNR;
        goto done;
    }
    if (size >= 512 && xx_installjammer_fast_detect(device, 0, false)) {
        result = XX_FILE_TYPE_INSTALLJAMMER;
        goto done;
    }
    if (size >= 18 && xx_patchwise_fast_detect(device, 0, false)) {
        result = XX_FILE_TYPE_PATCHWISE;
        goto done;
    }
    if (size >= 18 && xx_secura_fast_detect(device, 0, false)) {
        result = XX_FILE_TYPE_SECURA;
        goto done;
    }
    if (size >= 18 && xx_self_unstuffer_fast_detect(device, 0, false)) {
        result = XX_FILE_TYPE_SELF_UNSTUFFER;
        goto done;
    }
    if (size >= 18 && xx_starforce_ovl_fast_detect(device, 0, false)) {
        result = XX_FILE_TYPE_STARFORCE_OVL;
        goto done;
    }
    if (size >= 100 && ((prefix[0] == 'M' && prefix[1] == 'Z') || !xx_rt_memcmp(prefix, "\xbd\x05\xfe\xef", 4U)) && xx_stuffit5_fast_detect(device, 0, false)) {
        result = XX_FILE_TYPE_STUFFIT5;
        goto done;
    }
    if (size >= 32 && (prefix[0] | ((unsigned)prefix[1] << 8)) >= 1980U && (prefix[0] | ((unsigned)prefix[1] << 8)) <= 2100U && prefix[3] == 0 && prefix[2] >= 1 &&
        prefix[2] <= 12 && xx_sod_installer_fast_detect(device, 0, false)) {
        result = XX_FILE_TYPE_SOD_INSTALLER;
        goto done;
    }
    if (prefix_size >= 36U && xx_pftw_pkg_fast_detect(device, 0, false)) {
        result = XX_FILE_TYPE_PFTW_PKG;
        goto done;
    }
    if (prefix_size >= 24U && (prefix[0] || prefix[1]) && prefix[2] >= 0x21U && prefix[2] <= 0x7eU && prefix[23] <= 1U && xx_fury_dat_fast_detect(device, 0, false)) {
        result = XX_FILE_TYPE_FURY_DAT;
        goto done;
    }
    if (prefix_size >= 12U && !xx_rt_memcmp(prefix, "GLB2.0\0\0", 8U) && xx_demonstar_glb_fast_detect(device, 0, false)) {
        result = XX_FILE_TYPE_DEMONSTAR_GLB;
        goto done;
    }
    /* A MAS pack opens with its entry count (below 65536) and has no magic:
     * the reader validates the whole table. */
    if (prefix_size >= 40U && prefix[0] && !prefix[2] && !prefix[3] && xx_mas_pack_fast_detect(device, 0, false)) {
        result = XX_FILE_TYPE_MAS_PACK;
        goto done;
    }
    /* CARMAN opens with a printable member name; its two CRC-32s per member
     * authenticate the whole archive. */
    if (prefix_size >= 19U && prefix[0] >= 0x20U && prefix[0] != 0x7fU && xx_carman_fast_detect(device, 0, false)) {
        result = XX_FILE_TYPE_CARMAN;
        goto done;
    }
    /* A C64 ARK opens with its entry count and a CBM file-type byte. */
    if (prefix_size >= 30U && prefix[0] && (prefix[1] & 0x80U) && !(prefix[1] & 0x38U) && (prefix[1] & 7U) <= 4U && xx_cbm_ark_fast_detect(device, 0, false)) {
        result = XX_FILE_TYPE_CBM_ARK;
        goto done;
    }
    /* CauseWay Compressor data: "CWC", the position width, both sizes. */
    if (prefix_size >= 12U && !xx_rt_memcmp(prefix, "CWC", 3U) && prefix[3] >= 9U && prefix[3] <= 16U && xx_cwc_fast_detect(device, 0, false)) {
        result = XX_FILE_TYPE_CWC;
        goto done;
    }
    /* IBM OS/2 service-pack member: "S" ? ? "S" and a word, one of six
     * magics; the reader decodes the whole stream to its end code. */
    if (prefix_size >= 8U && prefix[0] == 0x53U && prefix[3] == 0x53U && xx_csdpack_header_key(prefix, prefix_size) && xx_csd_fast_detect(device, 0, false)) {
        result = XX_FILE_TYPE_CSD;
        goto done;
    }
    /* Consultant Plus database: an envelope chunk 0x00D2 of size 0xD2, or a
     * raw 0x819A chunk spanning the whole file. */
    if (prefix_size >= 14U &&
        ((prefix[0] == 0xD2U && !prefix[1] && prefix[2] == 0xD2U && !prefix[3] && !prefix[4] && !prefix[5]) ||
         (prefix[0] == 0x9AU && prefix[1] == 0x81U && xx_data_get_u32(prefix + 2, 4, 0, false) == (uint64_t)size)) &&
        xx_consplus_fast_detect(device, 0, false)) {
        result = XX_FILE_TYPE_CONSPLUS_DB;
        goto done;
    }
    /* C64 self-dissolving archive: a PRG whose one BASIC line is SYS. */
    if (prefix_size >= 0x23U && prefix[1] && (prefix[1] == 0x04U || prefix[1] == 0x08U || prefix[1] == 0x1CU) && prefix[0] == 0x01U && prefix[6] == 0x9EU &&
        prefix[7] == 0x28U && xx_c64_sda_fast_detect(device, 0, false)) {
        result = XX_FILE_TYPE_C64_SDA;
        goto done;
    }
    if (prefix_size >= 16U && !xx_rt_memcmp(prefix, "CPFFLZW ", 8U) && xx_cpff_fast_detect(device, 0, false)) {
        result = XX_FILE_TYPE_CPFF;
        goto done;
    }
    /* Compaq MSGDATA: NUL-terminated 13-byte names and the first slice offset. */
    if (prefix_size >= 0x44U && prefix[0] > 0x20U && !prefix[12] && prefix[13] > 0x20U && !prefix[25] && xx_compaq_msgdata_fast_detect(device, 0, false)) {
        result = XX_FILE_TYPE_COMPAQ_MSGDATA;
        goto done;
    }
    /* Chasm "CSid" resource archive (ahead of the generic "CS" readers). */
    if (prefix_size >= 27U && !xx_rt_memcmp(prefix, "CSid", 4U) && xx_chasm_csid_fast_detect(device, 0, false)) {
        result = XX_FILE_TYPE_CHASM_CSID;
        goto done;
    }
    /* CreateInstall package: three u16 1 at 8, or "xxx" at 0x39. */
    if (prefix_size >= 64U &&
        ((prefix[8] == 1U && !prefix[9] && prefix[10] == 1U && !prefix[11] && prefix[12] == 1U && !prefix[13]) ||
         (prefix[0x33] == 0x0AU && prefix[0x34] == 0x0AU && !xx_rt_memcmp(prefix + 0x39, "xxx", 3U))) &&
        xx_createinstall_pak_fast_detect(device, 0, false)) {
        result = XX_FILE_TYPE_CREATEINSTALL_PAK;
        goto done;
    }
    if (prefix_size >= 0x3DU &&
        !xx_rt_memcmp(prefix,
                      "\x0a\x04\x0d"
                      "ChfLZ\x05\x06\x08",
                      11U) &&
        xx_chieflz_v1_fast_detect(device, 0, false)) {
        result = XX_FILE_TYPE_CHIEFLZ_V1;
        goto done;
    }
    /* Loose EBT e-book files: the h.ebt header ("YBD" 02, zero dword, zlib
     * at 40) or a page (zlib at 32 that inflates to a DefineSprite tag). */
    if (prefix_size >= 48U &&
        ((!xx_rt_memcmp(prefix, "YBD\x02\0\0\0\0", 8U) && prefix[40] == 0x78U) ||
         (prefix[32] == 0x78U && (prefix[33] == 0x01U || prefix[33] == 0x5EU || prefix[33] == 0x9CU || prefix[33] == 0xDAU))) &&
        xx_ebt_fast_detect(device, 0, false)) {
        result = XX_FILE_TYPE_EBT;
        goto done;
    }
    /* AlphaControls skin package: "ASzf" + count + length-prefixed members. */
    if (prefix_size >= 16U && !xx_rt_memcmp(prefix, "ASzf", 4U) && xx_alphaskin_asz_fast_detect(device, 0, false)) {
        result = XX_FILE_TYPE_ALPHASKIN_ASZ;
        goto done;
    }
    /* OneNote revision store: guidFileType (.one / .onetoc2) at 0, guidFileFormat at 0x30. */
    if (prefix_size >= 64U &&
        (!xx_rt_memcmp(prefix, "\xE4\x52\x5C\x7B\x8C\xD8\xA7\x4D\xAE\xB1\x53\x78\xD0\x29\x96\xD3", 16U) ||
         !xx_rt_memcmp(prefix, "\xA1\x2F\xFF\x43\xD9\xEF\x76\x4C\x9E\xE2\x10\xEA\x57\x22\x76\x5F", 16U)) &&
        !xx_rt_memcmp(prefix + 0x30, "\x3F\xDD\x9A\x10\x1B\x91\xF5\x49\xA5\xD0\x17\x91\xED\xC8\xAE\xD8", 16U) &&
        xx_onestore_fast_detect(device, 0, false)) {
        result = XX_FILE_TYPE_ONESTORE;
        goto done;
    }
    /* Cisco ASDM/AnyConnect .sgz: u16 BE 1 then a gzip member at 0x16 (the
     * 20-byte tag before it is opaque; the reader checks CRC-32 + records). */
    if (prefix_size >= 32U && !prefix[20] && prefix[21] == 1U && prefix[22] == 0x1FU && prefix[23] == 0x8BU && prefix[24] == 8U &&
        xx_cisco_sgz_fast_detect(device, 0, false)) {
        result = XX_FILE_TYPE_CISCO_SGZ;
        goto done;
    }
    /* Sygic Drive resource pack: "1kap", u16 count, UTF-16 names + "sffo". */
    if (prefix_size >= 16U && !xx_rt_memcmp(prefix, "1kap", 4U) && xx_sygic_pak_fast_detect(device, 0, false)) {
        result = XX_FILE_TYPE_SYGIC_PAK;
        goto done;
    }
    /* GTA III/VC IMG v1 directory (.dir, no magic): the reader checks the name
     * and every 32-byte entry, and needs the .img companion beside it. */
    if (prefix_size >= 32U && (xx_io_total_size(device) % 32) == 0) {
        const char *dir_path = xx_io_source_path(device);
        size_t dir_len = dir_path ? xx_rt_strlen(dir_path) : 0U;
        if (dir_len > 4U && dir_path[dir_len - 4U] == '.' && (dir_path[dir_len - 3U] | 0x20) == 'd' &&
            (dir_path[dir_len - 2U] | 0x20) == 'i' && (dir_path[dir_len - 1U] | 0x20) == 'r' &&
            xx_gta_img_v1_fast_detect(device, 0, false)) {
            result = XX_FILE_TYPE_GTA_IMG_V1;
            goto done;
        }
    }
    /* Impressions ".RES" resource archive (extension .gob; the reader validates
     * the exact directory-tail size relation). */
    if (prefix_size >= 12U && !xx_rt_memcmp(prefix, ".RES", 4U) && xx_impressions_res_fast_detect(device, 0, false)) {
        result = XX_FILE_TYPE_IMPRESSIONS_RES;
        goto done;
    }
    /* Instalit volume: trailer + "[PVM]" directory (before the numbered-split
     * fallback claims *.001 files). */
    if (size >= 64 && xx_instalit_data_has_directory(device, 0)) {
        xx_instalit_data *reader = xx_instalit_data_create(device, 0);
        bool valid = reader && xx_instalit_data_check_is_valid(&reader->format, NULL);
        xx_instalit_data_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_INSTALIT_DATA;
            goto done;
        }
    }
    /* CORK installer member: "CORK" and version 1. */
    if (prefix_size >= 33U && !xx_rt_memcmp(prefix, "CORK\x01\x00", 6U) && xx_cork_fast_detect(device, 0, false)) {
        result = XX_FILE_TYPE_CORK;
        goto done;
    }
    /* CVRB installer member: "CVRB", method 0 at +18; the plaintext CRC is
     * verified by the reader. */
    if (prefix_size >= 19U && !xx_rt_memcmp(prefix, "CVRB", 4U) && prefix[18] == 0U && xx_cvrb_fast_detect(device, 0, false)) {
        result = XX_FILE_TYPE_CVRB;
        goto done;
    }
    /* Central Point CPZ has no magic: a member count below 65536 and the
     * directory CRC-32 plus every member's packed CRC-32, checked by the
     * reader, identify it. */
    if (prefix_size >= 40U && (prefix[0] || prefix[1]) && !prefix[2] && !prefix[3] && xx_cpz_fast_detect(device, 0, false)) {
        result = XX_FILE_TYPE_CPZ;
        goto done;
    }
    /* CADC .CAR: a 03 01 record tag and a printable name; every member's
     * CRC-32 is verified by the reader. */
    if (prefix_size >= 24U && prefix[0] == 0x03U && prefix[1] == 0x01U && prefix[2] >= 0x20U && prefix[2] != 0x7FU && xx_cadc_fast_detect(device, 0, false)) {
        result = XX_FILE_TYPE_CADC;
        goto done;
    }
    if (prefix_size >= 12U && !xx_rt_memcmp(prefix, "pOdA", 4U) && xx_installshield_obl_fast_detect(device, 0, false)) {
        result = XX_FILE_TYPE_INSTALLSHIELD_OBL;
        goto done;
    }
    if (prefix_size >= 8U && !xx_rt_memcmp(prefix, "STOR", 4U) && xx_stor_resource_fast_detect(device, 0, false)) {
        result = XX_FILE_TYPE_STOR_RESOURCE;
        goto done;
    }
    if ((prefix_size >= 4U && !xx_rt_memcmp(prefix, "#1!#", 4U)) || (prefix_size >= 2U && prefix[0] == 'M' && prefix[1] == 'Z')) {
        if (xx_natata_ebook_fast_detect(device, 0, false)) {
            result = XX_FILE_TYPE_NATATA_EBOOK;
            goto done;
        }
    }
    if (size >= 202 && prefix[0] < 104U && matches(device, prefix, prefix_size, size, 108, (const unsigned char *)"\x04\0\0\0\x04\0\0\0", 8U)) {
        if (xx_eid_fast_detect(device, 0, false)) {
            result = XX_FILE_TYPE_EID;
            goto done;
        }
    }
    if (prefix_size >= 12U && !xx_rt_memcmp(prefix, "|_|_", 4U)) {
        Abstractformat *reader = xx_apple_diags_create(device, 0);
        bool valid = reader && xx_format_is_valid(reader, NULL);
        xx_apple_diags_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_APPLE_DIAGS;
            goto done;
        }
    }
    if (prefix_size >= 30U && !xx_rt_memcmp(prefix, "SOFTWARE PIRATESRelease 3.02$0", 30U)) {
        xx_snatchit_cp2 *reader = xx_snatchit_cp2_create(device, 0);
        bool valid = reader && xx_format_is_valid(&reader->format, NULL);
        xx_snatchit_cp2_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_SNATCHIT_CP2;
            goto done;
        }
    }
    if (prefix_size >= 4U && !xx_rt_memcmp(prefix, "PRI ", 4U)) {
        xx_pce_pri *reader = xx_pce_pri_create(device, 0);
        bool valid = reader && xx_format_is_valid(&reader->format, NULL);
        xx_pce_pri_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_PCE_PRI;
            goto done;
        }
    }
    if (prefix_size >= 4U && !xx_rt_memcmp(prefix, "PFI ", 4U)) {
        xx_pce_pfi *reader = xx_pce_pfi_create(device, 0);
        bool valid = reader && xx_format_is_valid(&reader->format, NULL);
        xx_pce_pfi_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_PCE_PFI;
            goto done;
        }
    }
    if (prefix_size >= 8U && !xx_rt_memcmp(prefix, "PFDC", 4U)) {
        unsigned version;
        xx_file_type_t type;
        xx_pce_pfdc *reader;
        if (prefix[4] == 0U && prefix[5] == 0U && prefix[6] == 0U && prefix[7] == 0U) {
            version = 0U;
            type = XX_FILE_TYPE_PCE_PFDC_V0;
        } else if (prefix[4] == 0U && prefix[5] == 1U && prefix[6] == 0U && prefix[7] == 0U) {
            version = 1U;
            type = XX_FILE_TYPE_PCE_PFDC_V1;
        } else if (prefix[4] == 0U && prefix[5] == 2U && prefix[6] == 0U && prefix[7] == 0U) {
            version = 2U;
            type = XX_FILE_TYPE_PCE_PFDC_V2;
        } else if (prefix[4] == 0U && prefix[5] == 0U && prefix[6] == 0U && prefix[7] == 4U) {
            version = 4U;
            type = XX_FILE_TYPE_PCE_PFDC_V4;
        } else goto done;
        reader = xx_pce_pfdc_create(device, 0, version);
        if (reader) {
            bool valid = xx_format_is_valid(&reader->format, NULL);
            xx_pce_pfdc_free(reader);
            if (valid) {
                result = type;
                goto done;
            }
        }
    }
    if (prefix_size >= 4U && (!xx_rt_memcmp(prefix, "PBI ", 4U) || !xx_rt_memcmp(prefix, "PBIn", 4U))) {
        xx_pce_pbi *reader = xx_pce_pbi_create(device, 0);
        bool valid = reader && xx_format_is_valid(&reader->format, NULL);
        xx_pce_pbi_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_PCE_PBI;
            goto done;
        }
    }
    if (prefix_size >= 4U && !xx_rt_memcmp(prefix, "PBIT", 4U)) {
        xx_pce_pbit *reader = xx_pce_pbit_create(device, 0);
        bool valid = reader && xx_format_is_valid(&reader->format, NULL);
        xx_pce_pbit_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_PCE_PBIT;
            goto done;
        }
    }
    if (prefix_size >= 2U && prefix[0] == 0x5aU && prefix[1] == 0xa5U) {
        xx_pce_tc *reader = xx_pce_tc_create(device, 0);
        bool valid = reader && xx_format_is_valid(&reader->format, NULL);
        xx_pce_tc_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_PCE_TC;
            goto done;
        }
    }
    if (size >= 1028) {
        uint8_t magic[4];
        bool found = xx_io_seek64(device, 1024, SEEK_SET) == 0 && probe_read_exact(device, magic, sizeof(magic)) && !xx_rt_memcmp(magic, "\xe2\xe1\xf5\xe0", 4U);
        if (xx_io_seek64(device, 0, SEEK_SET) != 0) goto done;
        if (found) {
            xx_erofs *reader = xx_erofs_create(device, 0);
            bool valid = reader && xx_format_is_valid(&reader->format, NULL);
            xx_erofs_free(reader);
            if (valid) {
                result = XX_FILE_TYPE_EROFS;
                goto done;
            }
        }
    }
    if (prefix_size >= 8U && !xx_rt_memcmp(prefix, "LBS\1DSK\2", 8U)) {
        xx_ldbs *reader = xx_ldbs_create(device, 0);
        bool valid = reader && xx_format_is_valid(&reader->format, NULL);
        xx_ldbs_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_LDBS;
            goto done;
        }
    }
    if ((prefix_size >= 6U && !xx_rt_memcmp(prefix, "[LDBS]", 6U)) ||
        (prefix_size >= 9U && prefix[0] == 0xefU && prefix[1] == 0xbbU && prefix[2] == 0xbfU && !xx_rt_memcmp(prefix + 3U, "[LDBS]", 6U))) {
        xx_ldbst *reader = xx_ldbst_create(device, 0);
        bool valid = reader && xx_format_is_valid(&reader->format, NULL);
        xx_ldbst_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_LDBST;
            goto done;
        }
    }
    if (xx_apridisk_test_magic(prefix, prefix_size)) {
        xx_apridisk *reader = xx_apridisk_create(device, 0);
        bool valid = reader && xx_apridisk_check_is_valid(&reader->format, NULL);
        xx_apridisk_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_APRIDISK;
            goto done;
        }
    }
    if (prefix_size >= 20U && (size == 92160 || size == 184320 || size == 368640) && !xx_rt_memcmp(prefix + 13U, "DSK", 3U)) {
        xx_ti99_dsk *reader = xx_ti99_dsk_create(device, 0);
        bool valid = reader && xx_ti99_dsk_check_is_valid(&reader->format, NULL);
        xx_ti99_dsk_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_TI99_DSK;
            goto done;
        }
    }
    if (prefix_size >= 16U && prefix[0] == 0x96U && prefix[1] == 0x02U && (size == 92176 || size == 133136 || size == 183952)) {
        xx_atari_dos2 *reader = xx_atari_dos2_create(device, 0);
        bool valid = reader && xx_atari_dos2_check_is_valid(&reader->format, NULL);
        xx_atari_dos2_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_ATARI_DOS2;
            goto done;
        }
    }
    if (prefix_size >= 8U && !xx_rt_memcmp(prefix, "AARUFRMT", 8U)) {
        xx_aaruformat *reader = xx_aaruformat_create(device, 0);
        bool valid = reader && xx_aaruformat_check_is_valid(&reader->format, NULL);
        xx_aaruformat_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_AARUFORMAT;
            goto done;
        }
    }
    if (prefix_size >= 16U && !xx_rt_memcmp(prefix, "PaRtImAgE-VoLuMe", 16U)) {
        xx_partimage *reader = xx_partimage_create(device, 0);
        bool valid = reader && xx_partimage_check_is_valid(&reader->format, NULL);
        xx_partimage_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_PARTIMAGE;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, -28, (const unsigned char *)"FilePackVer", 11)) {
        xx_qlie_pack *reader = xx_qlie_pack_create(device, 0);
        bool valid = reader && xx_qlie_pack_check_is_valid(&reader->format, NULL);
        xx_qlie_pack_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_QLIE_PACK;
            goto done;
        }
    }
    /* Xen XVA is a TAR with ova.xml first; choose its disk reader before the
     * generic TAR fallback, but only after full native structural validation. */
    if (prefix_size >= 8U && !xx_rt_memcmp(prefix, "ova.xml\0", 8U)) {
        xx_xva *reader = xx_xva_create(device, 0);
        bool valid = reader && xx_xva_check_is_valid(&reader->format, NULL);
        xx_xva_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_XVA;
            goto done;
        }
    }
    if (prefix_size >= 32 && (prefix[0] == 1 || prefix[0] == 2) && !xx_rt_memcmp(prefix + 1, "SYSTEME D'ARCHIVAGE PUKALL S.A.P.", 31)) {
        xx_thomson_sap *reader = xx_thomson_sap_create(device, 0);
        bool valid = reader && xx_thomson_sap_check_is_valid(&reader->format, NULL);
        xx_thomson_sap_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_THOMSON_SAP;
            goto done;
        }
    }
    /* The native reader can recover a damaged primary boot region from the
     * backup at sector 12. Probe only the four supported logical sector sizes,
     * then require complete native validation before choosing exFAT. */
    bool exfat_candidate = prefix_size >= 11 && !xx_rt_memcmp(prefix + 3, "EXFAT   ", 8);
    if (!exfat_candidate && size >= INT64_C(1048576)) {
        for (uint32_t sector = 512U; sector <= 4096U; sector *= 2U) {
            if (matches(device, prefix, prefix_size, size, (int64_t)sector * 12 + 3, (const unsigned char *)"EXFAT   ", 8)) {
                exfat_candidate = true;
                break;
            }
        }
    }
    if (exfat_candidate) {
        xx_exfat *reader = xx_exfat_create(device, 0);
        bool valid = reader && xx_exfat_check_is_valid(&reader->format, NULL);
        xx_exfat_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_EXFAT;
            goto done;
        }
    }
    if (prefix_size >= 7 && !xx_rt_memcmp(prefix, "NPA\x01\0\0\0", 7)) {
        xx_nitroplus_npa *reader = xx_nitroplus_npa_create(device, 0);
        bool valid = reader && xx_nitroplus_npa_check_is_valid(&reader->format, NULL);
        xx_nitroplus_npa_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_NITROPLUS_NPA;
            goto done;
        }
    }
    if (prefix_size >= 4 && !xx_rt_memcmp(prefix, "NPK2", 4)) {
        xx_nitroplus_npk2 *reader = xx_nitroplus_npk2_create(device, 0);
        bool valid = reader && xx_nitroplus_npk2_check_is_valid(&reader->format, NULL);
        xx_nitroplus_npk2_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_NITROPLUS_NPK2;
            goto done;
        }
    }
    if (prefix_size >= 4 && !xx_rt_memcmp(prefix, "KIF\0", 4)) {
        xx_catsystem_kif *reader = xx_catsystem_kif_create(device, 0);
        bool valid = reader && xx_catsystem_kif_check_is_valid(&reader->format, NULL);
        xx_catsystem_kif_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_CATSYSTEM_KIF;
            goto done;
        }
    }
    if (prefix_size >= 12 && !xx_rt_memcmp(prefix, "PAC", 3) && prefix[3] != 'K') {
        xx_nexas_pac *reader = xx_nexas_pac_create(device, 0);
        bool valid = reader && xx_nexas_pac_check_is_valid(&reader->format, NULL);
        xx_nexas_pac_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_NEXAS_PAC;
            goto done;
        }
    }
    if (prefix_size >= 4 && (!xx_rt_memcmp(prefix, "LIB\0", 4) || !xx_rt_memcmp(prefix, "LIBU", 4))) {
        xx_malie_lib *reader = xx_malie_lib_create(device, 0);
        bool valid = reader && xx_malie_lib_check_is_valid(&reader->format, NULL);
        xx_malie_lib_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_MALIE_LIB;
            goto done;
        }
    }
    if (prefix_size >= 16 && !xx_rt_memcmp(prefix, "MajiroArcV", 10) && prefix[10] >= '1' && prefix[10] <= '3' && !xx_rt_memcmp(prefix + 11, ".000\0", 5)) {
        xx_majiro *reader = xx_majiro_create(device, 0);
        bool valid = reader && xx_majiro_check_is_valid(&reader->format, NULL);
        xx_majiro_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_MAJIRO;
            goto done;
        }
    }
    if (prefix_size >= 8 && !xx_rt_memcmp(prefix, "WUX0\x2e\xd0\x99\x10", 8)) {
        xx_wux *reader = xx_wux_create(device, 0);
        bool valid = reader && xx_wux_check_is_valid(&reader->format, NULL);
        xx_wux_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_WUX;
            goto done;
        }
    }
    if (prefix_size >= 8 && !xx_rt_memcmp(prefix, "$SDI0001", 8)) {
        xx_sdi *reader = xx_sdi_create(device, 0);
        bool valid = reader && xx_sdi_check_is_valid(&reader->format, NULL);
        xx_sdi_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_SDI;
            goto done;
        }
    }
    if (prefix_size >= 13 && !xx_rt_memcmp(prefix, "T98HDDIMAGE.R0", 13)) {
        xx_nhd *reader = xx_nhd_create(device, 0);
        bool valid = reader && xx_nhd_check_is_valid(&reader->format, NULL);
        xx_nhd_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_NHD;
            goto done;
        }
    }
    if (prefix_size >= 7 && !xx_rt_memcmp(prefix, "VHD1.00", 7)) {
        xx_virtual98 *reader = xx_virtual98_create(device, 0);
        bool valid = reader && xx_virtual98_check_is_valid(&reader->format, NULL);
        xx_virtual98_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_VIRTUAL98;
            goto done;
        }
    }
    if (prefix_size >= 2 && prefix[0] == 'M' && prefix[1] == 'Z') {
        xx_lha *reader = xx_lha_create(device, 0);
        bool valid = reader && xx_lha_check_is_valid(&reader->format, NULL);
        xx_lha_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_LHA;
            goto done;
        }
        {
            xx_starkit *kit = xx_starkit_create(device, 0);
            valid = kit && xx_starkit_check_is_valid(&kit->format, NULL);
            xx_starkit_free(kit);
            if (valid) {
                result = XX_FILE_TYPE_STARKIT;
                goto done;
            }
        }
    }
    /* A native Mach-O launcher can carry the same committed filesystem as
     * a PE starpack. The reader bounds all executable tables and columns. */
    if (prefix_size >= 4 && (!xx_rt_memcmp(prefix, "\xfe\xed\xfa\xce", 4) || !xx_rt_memcmp(prefix, "\xce\xfa\xed\xfe", 4))) {
        xx_starkit *kit = xx_starkit_create(device, 0);
        bool valid = kit && xx_starkit_check_is_valid(&kit->format, NULL);
        xx_starkit_free(kit);
        if (valid) {
            result = XX_FILE_TYPE_STARKIT;
            goto done;
        }
    }
    if (prefix_size >= 4 && !xx_rt_memcmp(prefix, "LPAK", 4)) {
        xx_lpak *reader = xx_lpak_create(device, 0);
        bool valid = reader && xx_lpak_check_is_valid(&reader->format, NULL);
        xx_lpak_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_LPAK;
            goto done;
        }
    }
    if (prefix_size >= 2 && prefix[0] == 0x1f && (prefix[1] == 0x9e || prefix[1] == 0x9f)) {
        xx_freeze *reader = xx_freeze_create(device, 0);
        bool valid = reader && xx_freeze_check_is_valid(&reader->format, NULL);
        xx_freeze_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_FREEZE;
            goto done;
        }
    }
    if (prefix_size >= 4 && prefix[0] == 'B' && prefix[1] == 'Z' && prefix[2] == '0' && prefix[3] >= '1' && prefix[3] <= '9') {
        xx_bzip1 *reader = xx_bzip1_create(device, 0);
        bool valid = reader && xx_bzip1_check_is_valid(&reader->format, NULL);
        xx_bzip1_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_BZIP1;
            goto done;
        }
    }
    if ((prefix_size >= 2 && (prefix[0] & 15) == 8 && (prefix[0] >> 4) <= 7 && (((unsigned)prefix[0] << 8) | prefix[1]) % 31 == 0) ||
        (prefix_size >= 5 &&
         (!xx_rt_memcmp(prefix, "blob ", 5) || !xx_rt_memcmp(prefix, "tree ", 5) || !xx_rt_memcmp(prefix, "commit ", 7) || !xx_rt_memcmp(prefix, "tag ", 4)))) {
        xx_gitobject *reader = xx_gitobject_create(device, 0);
        bool valid = reader && xx_gitobject_check_is_valid(&reader->format, NULL);
        xx_gitobject_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_GIT_OBJECT;
            goto done;
        }
    }
    if (prefix_size >= 11 && !xx_rt_memcmp(prefix, "PM Diskcopy", 11)) {
        xx_pmdiskcopy *reader = xx_pmdiskcopy_create(device, 0);
        bool valid = reader && xx_pmdiskcopy_check_is_valid(&reader->format, NULL);
        xx_pmdiskcopy_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_PMDISKCOPY;
            goto done;
        }
    }
    if (prefix_size >= 4 && !xx_rt_memcmp(prefix, "QRST", 4)) {
        xx_qrst *reader = xx_qrst_create(device, 0);
        bool valid = reader && xx_qrst_check_is_valid(&reader->format, NULL);
        xx_qrst_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_QRST;
            goto done;
        }
    }
    if (prefix_size >= 5 && (!xx_rt_memcmp(prefix, "<?php", 5) || (prefix[0] == '#' && prefix[1] == '!'))) {
        xx_phar *reader = xx_phar_create(device, 0);
        bool valid = reader && xx_phar_check_is_valid(&reader->format, NULL);
        xx_phar_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_PHAR;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x50\x61\x63\x6b\x46\x69\x6c\x65\x20\x20\x20\x20", 12)) {
        xx_bgi *reader = xx_bgi_create(device, 0);
        bool valid = reader && xx_bgi_check_is_valid(&reader->format, NULL);
        xx_bgi_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_BGI;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x42\x55\x52\x49\x4b\x4f\x20\x41\x52\x43\x32\x30", 12)) {
        xx_bgi2 *reader = xx_bgi2_create(device, 0);
        bool valid = reader && xx_bgi2_check_is_valid(&reader->format, NULL);
        xx_bgi2_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_BGI2;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x46\x69\x4c\x65\x53\x74\x41\x72\x54\x66\x49\x6c\x45\x73\x54\x61\x52\x74", 18)) {
        xx_binscii *reader = xx_binscii_create(device, 0);
        bool valid = reader && xx_binscii_check_is_valid(&reader->format, NULL);
        xx_binscii_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_BINSCII;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x42\x57\x54\x35\x20\x53\x54\x52\x45\x41\x4d\x20\x53\x49\x47\x4e", 16)) {
        xx_blindwrite_5_6_image *reader = xx_blindwrite_5_6_image_create(device, 0);
        bool valid = reader && xx_blindwrite_5_6_image_check_is_valid(&reader->format, NULL);
        xx_blindwrite_5_6_image_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_BLINDWRITE_5_6_IMAGE;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x62\x74\x72\x66\x73\x2d\x73\x74\x72\x65\x61\x6d\x00", 13)) {
        xx_btrfs_stream *reader = xx_btrfs_stream_create(device, 0);
        bool valid = reader && xx_btrfs_stream_check_is_valid(&reader->format, NULL);
        xx_btrfs_stream_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_BTRFS_STREAM;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x43\x50\x4b\x20", 4)) {
        xx_cpk *reader = xx_cpk_create(device, 0);
        bool valid = reader && xx_cpk_check_is_valid(&reader->format, NULL);
        xx_cpk_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_CPK;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x43\x36\x34\x20\x43\x41\x52\x54\x52\x49\x44\x47\x45\x20\x20\x20", 16) ||
        matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x43\x31\x32\x38\x20\x43\x41\x52\x54\x52\x49\x44\x47\x45\x20\x20", 16) ||
        matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x43\x42\x4d\x32\x20\x43\x41\x52\x54\x52\x49\x44\x47\x45\x20\x20", 16) ||
        matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x56\x49\x43\x32\x30\x20\x43\x41\x52\x54\x52\x49\x44\x47\x45\x20", 16) ||
        matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x50\x4c\x55\x53\x34\x20\x43\x41\x52\x54\x52\x49\x44\x47\x45\x20", 16)) {
        xx_crt *reader = xx_crt_create(device, 0);
        bool valid = reader && xx_crt_check_is_valid(&reader->format, NULL);
        xx_crt_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_CRT;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 32, (const unsigned char *)"\x21\x03\x08\x20", 4) ||
        matches(device, prefix, prefix_size, size, 32, (const unsigned char *)"\x20\x08\x03\x21", 4)) {
        xx_d_link_alpha_encimg_v2 *reader = xx_d_link_alpha_encimg_v2_create(device, 0);
        bool valid = reader && xx_d_link_alpha_encimg_v2_check_is_valid(&reader->format, NULL);
        xx_d_link_alpha_encimg_v2_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_D_LINK_ALPHA_ENCIMG_V2;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x46\x50\x4b\x47", 4) ||
        matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x43\x50\x4b\x47", 4)) {
        xx_d_link_fpkg_cpkg *reader = xx_d_link_fpkg_cpkg_create(device, 0);
        bool valid = reader && xx_d_link_fpkg_cpkg_check_is_valid(&reader->format, NULL);
        xx_d_link_fpkg_cpkg_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_D_LINK_FPKG_CPKG;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x4d\x45\x44\x49\x41\x20\x44\x45\x53\x43\x52\x49\x50\x54\x4f\x52", 16)) {
        xx_daemon_tools_mdx *reader = xx_daemon_tools_mdx_create(device, 0);
        bool valid = reader && xx_daemon_tools_mdx_check_is_valid(&reader->format, NULL);
        xx_daemon_tools_mdx_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_DAEMON_TOOLS_MDX;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x9d\x89\x64\x6c\x7a", 5) ||
        matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\xb4\x4c\xcd\x21\x9d\x89", 6)) {
        xx_diet_compression *reader = xx_diet_compression_create(device, 0);
        bool valid = reader && xx_diet_compression_check_is_valid(&reader->format, NULL);
        xx_diet_compression_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_DIET_COMPRESSION;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x44\x58", 2)) {
        xx_dxa *reader = xx_dxa_create(device, 0);
        bool valid = reader && xx_dxa_check_is_valid(&reader->format, NULL);
        xx_dxa_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_DXA;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x53\x48\x50\x49", 4) ||
        matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x53\x48\x50\x50", 4) ||
        matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x53\x48\x50\x53", 4) ||
        matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x53\x48\x50\x58", 4)) {
        xx_ea_fsh *reader = xx_ea_fsh_create(device, 0);
        bool valid = reader && xx_ea_fsh_check_is_valid(&reader->format, NULL);
        xx_ea_fsh_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_EA_FSH;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x45\x56\x46\x32\x0d\x0a\x81\x00", 8)) {
        xx_ewf2_ex01 *reader = xx_ewf2_ex01_create(device, 0);
        bool valid = reader && xx_ewf2_ex01_check_is_valid(&reader->format, NULL);
        xx_ewf2_ex01_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_EWF2_EX01;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x4c\x45\x46\x32\x0d\x0a\x81\x00", 8)) {
        xx_ewf2_lx01 *reader = xx_ewf2_lx01_create(device, 0);
        bool valid = reader && xx_ewf2_lx01_check_is_valid(&reader->format, NULL);
        xx_ewf2_lx01_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_EWF2_LX01;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x4c\x56\x46\x09\x0d\x0a\xff\x00", 8)) {
        xx_ewf_l01 *reader = xx_ewf_l01_create(device, 0);
        bool valid = reader && xx_ewf_l01_check_is_valid(&reader->format, NULL);
        xx_ewf_l01_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_EWF_L01;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x46\x53\x42\x31", 4) ||
        matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x46\x53\x42\x32", 4) ||
        matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x46\x53\x42\x33", 4) ||
        matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x46\x53\x42\x34", 4) ||
        matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x46\x53\x42\x35", 4)) {
        xx_fmod_sample_bank *reader = xx_fmod_sample_bank_create(device, 0);
        bool valid = reader && xx_fmod_sample_bank_check_is_valid(&reader->format, NULL);
        xx_fmod_sample_bank_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_FMOD_SAMPLE_BANK;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x47\x42\x49", 3)) {
        xx_gbi *reader = xx_gbi_create(device, 0);
        bool valid = reader && xx_gbi_check_is_valid(&reader->format, NULL);
        xx_gbi_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_GBI;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 32777, (const unsigned char *)"\x43\x44\x52\x4f\x4d", 5)) {
        xx_hsf *reader = xx_hsf_create(device, 0);
        bool valid = reader && xx_hsf_check_is_valid(&reader->format, NULL);
        xx_hsf_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_HSF;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x52\x30\x30\x30\x46\x46\x0a", 7)) {
        xx_htc_nbh_rom_image *reader = xx_htc_nbh_rom_image_create(device, 0);
        bool valid = reader && xx_htc_nbh_rom_image_check_is_valid(&reader->format, NULL);
        xx_htc_nbh_rom_image_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_HTC_NBH_ROM_IMAGE;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x48\x58\x43\x50\x49\x43\x46\x45\x01", 9)) {
        xx_hxc_hfe_extended *reader = xx_hxc_hfe_extended_create(device, 0);
        bool valid = reader && xx_hxc_hfe_extended_check_is_valid(&reader->format, NULL);
        xx_hxc_hfe_extended_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_HXC_HFE_EXTENDED;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x48\x58\x43\x50\x49\x43\x46\x45\x00", 9)) {
        xx_hxc_hfe_hddd_a2_variant *reader = xx_hxc_hfe_hddd_a2_variant_create(device, 0);
        bool valid = reader && xx_hxc_hfe_hddd_a2_variant_check_is_valid(&reader->format, NULL);
        xx_hxc_hfe_hddd_a2_variant_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_HXC_HFE_HDDD_A2_VARIANT;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x48\x58\x43\x48\x46\x45\x56\x33", 8)) {
        xx_hxc_hfe_v3 *reader = xx_hxc_hfe_v3_create(device, 0);
        bool valid = reader && xx_hxc_hfe_v3_check_is_valid(&reader->format, NULL);
        xx_hxc_hfe_v3_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_HXC_HFE_V3;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x49\x54\x4f\x4c\x49\x54\x4c\x53", 8)) {
        xx_hxs *reader = xx_hxs_create(device, 0);
        bool valid = reader && xx_hxs_check_is_valid(&reader->format, NULL);
        xx_hxs_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_HXS;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x84\x19", 2) ||
        matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x19\x84", 2)) {
        xx_jffs2_old *reader = xx_jffs2_old_create(device, 0);
        bool valid = reader && xx_jffs2_old_check_is_valid(&reader->format, NULL);
        xx_jffs2_old_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_JFFS2_OLD;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x4b\x00\x47\x00\x42\x00\x32\x00", 8)) {
        xx_kgb_archiver *reader = xx_kgb_archiver_create(device, 0);
        bool valid = reader && xx_kgb_archiver_check_is_valid(&reader->format, NULL);
        xx_kgb_archiver_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_KGB_ARCHIVER;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x76\x66\x66\x00", 4)) {
        xx_livemaker *reader = xx_livemaker_create(device, 0);
        bool valid = reader && xx_livemaker_check_is_valid(&reader->format, NULL);
        xx_livemaker_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_LIVEMAKER;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x46\x41\x52\x21\x62\x79\x41\x5a", 8)) {
        xx_maxis_far_archive *reader = xx_maxis_far_archive_create(device, 0);
        bool valid = reader && xx_maxis_far_archive_check_is_valid(&reader->format, NULL);
        xx_maxis_far_archive_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_MAXIS_FAR_ARCHIVE;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 1040, (const unsigned char *)"\x7f\x13", 2) ||
        matches(device, prefix, prefix_size, size, 1040, (const unsigned char *)"\x13\x7f", 2) ||
        matches(device, prefix, prefix_size, size, 1040, (const unsigned char *)"\x8f\x13", 2) ||
        matches(device, prefix, prefix_size, size, 1040, (const unsigned char *)"\x13\x8f", 2) ||
        matches(device, prefix, prefix_size, size, 1040, (const unsigned char *)"\x68\x24", 2) ||
        matches(device, prefix, prefix_size, size, 1040, (const unsigned char *)"\x24\x68", 2) ||
        matches(device, prefix, prefix_size, size, 1040, (const unsigned char *)"\x78\x24", 2) ||
        matches(device, prefix, prefix_size, size, 1040, (const unsigned char *)"\x24\x78", 2) ||
        matches(device, prefix, prefix_size, size, 1048, (const unsigned char *)"\x5a\x4d", 2) ||
        matches(device, prefix, prefix_size, size, 1048, (const unsigned char *)"\x4d\x5a", 2)) {
        xx_minix *reader = xx_minix_create(device, 0);
        bool valid = reader && xx_minix_check_is_valid(&reader->format, NULL);
        xx_minix_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_MINIX;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x4d\x4f\x4f\x46\xff\x0a\x0d\x0a", 8)) {
        xx_moof *reader = xx_moof_create(device, 0);
        bool valid = reader && xx_moof_check_is_valid(&reader->format, NULL);
        xx_moof_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_MOOF;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 1, (const unsigned char *)"\x42\x41\x43\x4b\x55\x50\x20\x20", 8)) {
        xx_ms_dos_backup2 *reader = xx_ms_dos_backup2_create(device, 0);
        bool valid = reader && xx_ms_dos_backup2_check_is_valid(&reader->format, NULL);
        xx_ms_dos_backup2_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_MS_DOS_BACKUP2;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x45\x6e\x74\x69\x73\x1a\x00\x00", 8) ||
        matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x56\x49\x53\x54\x1a\x00\x00\x00", 8)) {
        xx_noa *reader = xx_noa_create(device, 0);
        bool valid = reader && xx_noa_check_is_valid(&reader->format, NULL);
        xx_noa_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_NOA;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\xcf\xad\x12\xfe", 4)) {
        xx_outlook_express_dbx_mailbox *reader = xx_outlook_express_dbx_mailbox_create(device, 0);
        bool valid = reader && xx_outlook_express_dbx_mailbox_check_is_valid(&reader->format, NULL);
        xx_outlook_express_dbx_mailbox_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_OUTLOOK_EXPRESS_DBX_MAILBOX;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x70\x61\x72\x74\x63\x6c\x6f\x6e\x65\x2d\x69\x6d\x61\x67\x65", 15)) {
        xx_partclone_image *reader = xx_partclone_image_create(device, 0);
        bool valid = reader && xx_partclone_image_check_is_valid(&reader->format, NULL);
        xx_partclone_image_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_PARTCLONE_IMAGE;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x8f\xaf\xac\x84", 4)) {
        xx_ppmd *reader = xx_ppmd_create(device, 0);
        bool valid = reader && xx_ppmd_check_is_valid(&reader->format, NULL);
        xx_ppmd_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_PPMD;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x52\x50\x41\x2d\x32\x2e\x30\x20", 8) ||
        matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x52\x50\x41\x2d\x33\x2e\x30\x20", 8) ||
        matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x52\x50\x41\x2d\x33\x2e\x32\x20", 8) ||
        matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x52\x50\x41\x2d\x34\x2e\x30\x20", 8) ||
        matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x41\x4c\x54\x2d\x31\x2e\x30\x20", 8)) {
        xx_rpa *reader = xx_rpa_create(device, 0);
        bool valid = reader && xx_rpa_check_is_valid(&reader->format, NULL);
        xx_rpa_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_RPA;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x52\x47\x53\x53\x41\x44\x00", 7)) {
        xx_rpg_maker_rgssad *reader = xx_rpg_maker_rgssad_create(device, 0);
        bool valid = reader && xx_rpg_maker_rgssad_check_is_valid(&reader->format, NULL);
        xx_rpg_maker_rgssad_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_RPG_MAKER_RGSSAD;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 26, (const unsigned char *)"\x73\x66\x41\x72\x6b", 5)) {
        xx_sfark_compressed_soundfont *reader = xx_sfark_compressed_soundfont_create(device, 0);
        bool valid = reader && xx_sfark_compressed_soundfont_check_is_valid(&reader->format, NULL);
        xx_sfark_compressed_soundfont_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_SFARK_COMPRESSED_SOUNDFONT;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x7a\x1a\x20\x10", 4) ||
        matches(device, prefix, prefix_size, size, 4, (const unsigned char *)"\x6d\x00\x00\x10", 4) ||
        matches(device, prefix, prefix_size, size, 4, (const unsigned char *)"\x12\x3a\x00\x10", 4)) {
        xx_sis *reader = xx_sis_create(device, 0);
        bool valid = reader && xx_sis_check_is_valid(&reader->format, NULL);
        xx_sis_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_SIS;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x55\x44\x49\x21", 4)) {
        xx_spectrum_udi *reader = xx_spectrum_udi_create(device, 0);
        bool valid = reader && xx_spectrum_udi_check_is_valid(&reader->format, NULL);
        xx_spectrum_udi_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_SPECTRUM_UDI;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x73\x71\x6c\x7a", 4) ||
        matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x7a\x6c\x71\x73", 4)) {
        xx_squashfs_sqlz *reader = xx_squashfs_sqlz_create(device, 0);
        bool valid = reader && xx_squashfs_sqlz_check_is_valid(&reader->format, NULL);
        xx_squashfs_sqlz_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_SQUASHFS_SQLZ;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x4c\x69\x6f\x6e\x70\x6f\x75\x62\x6e\x6b", 10)) {
        xx_stos_memory_bank *reader = xx_stos_memory_bank_create(device, 0);
        bool valid = reader && xx_stos_memory_bank_check_is_valid(&reader->format, NULL);
        xx_stos_memory_bank_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_STOS_MEMORY_BANK;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x53\x74\x75\x66\x66\x49\x74\x21", 8)) {
        xx_stuffitx *reader = xx_stuffitx_create(device, 0);
        bool valid = reader && xx_stuffitx_check_is_valid(&reader->format, NULL);
        xx_stuffitx_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_STUFFITX;
            goto done;
        }
    }
    if (size >= 119 && prefix_size >= 17U && matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"Solitaire Deluxe.", 17)) {
        xx_solitaire_deluxe *reader = xx_solitaire_deluxe_create(device, 0);
        bool valid = reader && xx_solitaire_deluxe_check_is_valid(&reader->format, NULL);
        xx_solitaire_deluxe_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_SOLITAIRE_DELUXE;
            goto done;
        }
    }
    if (size >= 144 && size <= 1024 * 1024 * 1024 && matches(device, prefix, prefix_size, size, 136, (const unsigned char *)"SZDD\x88\xf0\x27\x33", 8)) {
        xx_oberon *reader = xx_oberon_create(device, 0);
        bool valid = reader && xx_oberon_check_is_valid(&reader->format, NULL);
        xx_oberon_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_OBERON;
            goto done;
        }
    }
    if (size >= 128 && size <= 128 * 1024 * 1024 && prefix_size >= 8U &&
        (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"OpenVMS DCX FTSV Compressed File", 32) ||
         (prefix[0] == 0xb0U && prefix[1] == 0U && prefix[2] == 0x30U && prefix[3] == 0U && prefix[4] == 0x44U && prefix[5] == 0U && prefix[6] == 0x60U &&
          prefix[7] == 0U) ||
         (prefix[0] == 3U && prefix[1] == 0U && prefix[2] == 0U && prefix[3] == 0U && prefix[4] == 0U && prefix[5] == 0U && prefix[6] == 0U && prefix[7] == 0U &&
          has_vms_dcx_ftsv_banner(device, size)))) {
        xx_sfx_vms_dcx *reader = xx_sfx_vms_dcx_create(device, 0);
        bool valid = reader && xx_sfx_vms_dcx_check_is_valid(&reader->format, NULL);
        xx_sfx_vms_dcx_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_SFX_VMS_DCX;
            goto done;
        }
    }
    if (size >= 558 && prefix_size >= 6U && prefix[0] == 0U && prefix[1] == 0U && prefix[2] == 0U && prefix[3] >= 1U && prefix[3] <= 16U && prefix[4] == 2U &&
        prefix[5] == 0U) {
        xx_nextstep_diskimage *reader = xx_nextstep_diskimage_create(device, 0);
        bool valid = reader && xx_nextstep_diskimage_check_is_valid(&reader->format, NULL);
        xx_nextstep_diskimage_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_NEXTSTEP_DISKIMAGE;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 9564, (const unsigned char *)"\x54\x19\x01\x00", 4) ||
        matches(device, prefix, prefix_size, size, 9564, (const unsigned char *)"\x00\x01\x19\x54", 4)) {
        xx_sufs *reader = xx_sufs_create(device, 0);
        bool valid = reader && xx_sufs_check_is_valid(&reader->format, NULL);
        xx_sufs_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_SUFS;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 508, (const unsigned char *)"\xda\xbe", 2) ||
        matches(device, prefix, prefix_size, size, 1020, (const unsigned char *)"\xbe\xda", 2)) {
        xx_sunvtoc *reader = xx_sunvtoc_create(device, 0);
        bool valid = reader && xx_sunvtoc_check_is_valid(&reader->format, NULL);
        xx_sunvtoc_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_SUNVTOC;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x34\x41\x54\x54", 4) ||
        matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x33\x41\x54\x54", 4) ||
        matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x4e\x43\x54\x54", 4) ||
        matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x5a\x43\x54\x54", 4) ||
        matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x45\x43\x54\x54", 4)) {
        xx_telltale_ttarch *reader = xx_telltale_ttarch_create(device, 0);
        bool valid = reader && xx_telltale_ttarch_check_is_valid(&reader->format, NULL);
        xx_telltale_ttarch_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_TELLTALE_TTARCH;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 66908, (const unsigned char *)"\x19\x01\x54\x19", 4) ||
        matches(device, prefix, prefix_size, size, 66908, (const unsigned char *)"\x19\x54\x01\x19", 4) ||
        matches(device, prefix, prefix_size, size, 66908, (const unsigned char *)"\x38\x20\x01\x19", 4) ||
        matches(device, prefix, prefix_size, size, 66908, (const unsigned char *)"\x19\x01\x20\x38", 4) ||
        matches(device, prefix, prefix_size, size, 263516, (const unsigned char *)"\x19\x01\x54\x19", 4) ||
        matches(device, prefix, prefix_size, size, 263516, (const unsigned char *)"\x19\x54\x01\x19", 4) ||
        matches(device, prefix, prefix_size, size, 263516, (const unsigned char *)"\x38\x20\x01\x19", 4) ||
        matches(device, prefix, prefix_size, size, 263516, (const unsigned char *)"\x19\x01\x20\x38", 4)) {
        xx_ufs2 *reader = xx_ufs2_create(device, 0);
        bool valid = reader && xx_ufs2_check_is_valid(&reader->format, NULL);
        xx_ufs2_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_UFS2;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, -64, (const unsigned char *)"\x62\x62\x69\x73", 4)) {
        xx_uif *reader = xx_uif_create(device, 0);
        bool valid = reader && xx_uif_check_is_valid(&reader->format, NULL);
        xx_uif_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_UIF;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x01\x00\x00\x00\x01\x00\x00\x00", 8)) {
        xx_valve_gcf_cache *reader = xx_valve_gcf_cache_create(device, 0);
        bool valid = reader && xx_valve_gcf_cache_check_is_valid(&reader->format, NULL);
        xx_valve_gcf_cache_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_VALVE_GCF_CACHE;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x70\x69\x5a\x78", 4)) {
        xx_valve_xzp *reader = xx_valve_xzp_create(device, 0);
        bool valid = reader && xx_valve_xzp_check_is_valid(&reader->format, NULL);
        xx_valve_xzp_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_VALVE_XZP;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x43\x4f\x57\x44", 4)) {
        xx_vmdk_cowd_sparse *reader = xx_vmdk_cowd_sparse_create(device, 0);
        bool valid = reader && xx_vmdk_cowd_sparse_check_is_valid(&reader->format, NULL);
        xx_vmdk_cowd_sparse_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_VMDK_COWD_SPARSE;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\xbe\xba\xfe\xca\x00\x00\x00\x00", 8)) {
        xx_vmdk_sesparse *reader = xx_vmdk_sesparse_create(device, 0);
        bool valid = reader && xx_vmdk_sesparse_check_is_valid(&reader->format, NULL);
        xx_vmdk_sesparse_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_VMDK_SESPARSE;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x48\x44\x52\x31", 4)) {
        xx_xiaomi_hdr1 *reader = xx_xiaomi_hdr1_create(device, 0);
        bool valid = reader && xx_xiaomi_hdr1_check_is_valid(&reader->format, NULL);
        xx_xiaomi_hdr1_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_XIAOMI_HDR1;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x48\x44\x52\x32", 4)) {
        xx_xiaomi_hdr2 *reader = xx_xiaomi_hdr2_create(device, 0);
        bool valid = reader && xx_xiaomi_hdr2_check_is_valid(&reader->format, NULL);
        xx_xiaomi_hdr2_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_XIAOMI_HDR2;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x58\x50\x33\x0d\x0a\x20\x0a\x1a\x8b\x67\x01", 11)) {
        xx_xp3 *reader = xx_xp3_create(device, 0);
        bool valid = reader && xx_xp3_check_is_valid(&reader->format, NULL);
        xx_xp3_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_XP3;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x58\x50\x4b\x46", 4)) {
        xx_xpk_compressed_file *reader = xx_xpk_compressed_file_create(device, 0);
        bool valid = reader && xx_xpk_compressed_file_check_is_valid(&reader->format, NULL);
        xx_xpk_compressed_file_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_XPK_COMPRESSED_FILE;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x3d\x79\x62\x65\x67\x69\x6e\x20", 8)) {
        xx_yenc_encoded_file *reader = xx_yenc_encoded_file_create(device, 0);
        bool valid = reader && xx_yenc_encoded_file_check_is_valid(&reader->format, NULL);
        xx_yenc_encoded_file_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_YENC_ENCODED_FILE;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x59\x50\x46\x00", 4)) {
        xx_ypf *reader = xx_ypf_create(device, 0);
        bool valid = reader && xx_ypf_check_is_valid(&reader->format, NULL);
        xx_ypf_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_YPF;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 4, (const unsigned char *)"\x47\x5a\x49\x50", 4) ||
        matches(device, prefix, prefix_size, size, 4, (const unsigned char *)"\x42\x5a\x32\x00", 4)) {
        xx_bga *reader = xx_bga_create(device, 0);
        bool valid = reader && xx_bga_check_is_valid(&reader->format, NULL);
        xx_bga_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_BGA;
            goto done;
        }
    }
    if (size == 116480 && matches(device, prefix, prefix_size, size, 17 * 13 * 256 + 3, (const unsigned char *)"\x02", 1)) {
        xx_apple_dos32 *reader = xx_apple_dos32_create(device, 0);
        bool valid = reader && xx_apple_dos32_check_is_valid(&reader->format, NULL);
        xx_apple_dos32_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_APPLE_DOS32;
            goto done;
        }
    }
    if (size == 409600 && matches(device, prefix, prefix_size, size, 17 * 32 * 256 + 3, (const unsigned char *)"\x03", 1)) {
        xx_apple_dos33_32 *reader = xx_apple_dos33_32_create(device, 0);
        bool valid = reader && xx_apple_dos33_32_check_is_valid(&reader->format, NULL);
        xx_apple_dos33_32_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_APPLE_DOS33_32;
            goto done;
        }
    }
    if (size >= 73728 && matches(device, prefix, prefix_size, size, 69635, (const unsigned char *)"\x03", 1) &&
        matches(device, prefix, prefix_size, size, 69671, (const unsigned char *)"\x7a", 1) &&
        matches(device, prefix, prefix_size, size, 69685, (const unsigned char *)"\x10\x00\x01", 3)) {
        xx_apple_dos33 *reader = xx_apple_dos33_create(device, 0);
        bool valid = reader && xx_apple_dos33_check_is_valid(&reader->format, NULL);
        xx_apple_dos33_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_APPLE_DOS33;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 1024, (const unsigned char *)"\xd2\xd7", 2)) {
        xx_mfs *reader = xx_mfs_create(device, 0);
        bool valid = reader && xx_mfs_check_is_valid(&reader->format, NULL);
        xx_mfs_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_MFS;
            goto done;
        }
    }
    if (size >= 1536 && matches(device, prefix, prefix_size, size, 1024, (const unsigned char *)"BD", 2)) {
        xx_hfs *reader = xx_hfs_create(device, 0);
        bool valid = reader && xx_hfs_check_is_valid(&reader->format, NULL);
        xx_hfs_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_HFS;
            goto done;
        }
    }
    if (size >= 1536 && (matches(device, prefix, prefix_size, size, 1024, (const unsigned char *)"H+", 2) ||
                         matches(device, prefix, prefix_size, size, 1024, (const unsigned char *)"HX", 2))) {
        xx_hfsplus *reader = xx_hfsplus_create(device, 0);
        bool valid = reader && xx_hfsplus_check_is_valid(&reader->format, NULL);
        xx_hfsplus_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_HFSPLUS;
            goto done;
        }
    }
    if (matches(device, prefix, prefix_size, size, 9564, (const unsigned char *)"\x54\x19\x01\0", 4) ||
        matches(device, prefix, prefix_size, size, 9564, (const unsigned char *)"\0\x01\x19\x54", 4)) {
        xx_ufs1 *reader = xx_ufs1_create(device, 0);
        bool valid = reader && xx_ufs1_check_is_valid(&reader->format, NULL);
        xx_ufs1_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_UFS1;
            goto done;
        }
    }
    /* DMK has no magic. Only probe its constrained header, then validate
     * every track, sector ID, geometry and CRC before selecting this type. */
    if (prefix_size >= 16 && (prefix[0] == 0 || prefix[0] == 0xff) && prefix[1] && !(prefix[4] & 0xaf) && (unsigned)(prefix[2] | ((unsigned)prefix[3] << 8)) > 128 &&
        (unsigned)(prefix[2] | ((unsigned)prefix[3] << 8)) < 16384 && !xx_rt_memcmp(prefix + 5, "\0\0\0\0\0\0\0\0\0\0\0", 11)) {
        xx_dmk *reader = xx_dmk_create(device, 0);
        bool valid = reader && xx_dmk_check_is_valid(&reader->format, NULL);
        xx_dmk_free(reader);
        if (valid) {
            result = XX_FILE_TYPE_DMK;
            goto done;
        }
    }
    /* A Pascal volume has a fixed directory header in either supported
     * sector order. Require its structural validation after fixed signatures. */
    if (matches(device, prefix, prefix_size, size, 1024, (const unsigned char *)"\0\0\x06\0\0\0", 6) ||
        (size >= 143360 && matches(device, prefix, prefix_size, size, 2816, (const unsigned char *)"\0\0\x06\0\0\0", 6))) {
        xx_apple_pascal *reader = xx_apple_pascal_create(device, 0);
        bool valid = reader && xx_apple_pascal_check_is_valid(&reader->format, NULL);
        xx_apple_pascal_free(reader);
        if (valid) result = XX_FILE_TYPE_APPLE_PASCAL;
    }
    /* Old-map ADFS has no magic. The exact S/M/L geometry and map's sector
     * count only gate a complete map/directory/ownership validation. L's
     * alternate physical order needs explicit reader selection. */
    if (result == XX_FILE_TYPE_UNKNOWN && ((size == 163840 && matches(device, prefix, prefix_size, size, 252, (const unsigned char *)"\x80\x02\0", 3)) ||
                                           (size == 327680 && matches(device, prefix, prefix_size, size, 252, (const unsigned char *)"\0\x05\0", 3)) ||
                                           (size == 655360 && matches(device, prefix, prefix_size, size, 252, (const unsigned char *)"\0\x0a\0", 3)))) {
        xx_acorn_adfs *reader = xx_acorn_adfs_create(device, 0);
        bool valid = reader && xx_acorn_adfs_check_is_valid(&reader->format, NULL);
        xx_acorn_adfs_free(reader);
        if (valid) result = XX_FILE_TYPE_ADFS;
    }
    if (result == XX_FILE_TYPE_UNKNOWN && size <= 65536 && xx_gdi_test_magic(prefix, prefix_size)) {
        xx_gdi *reader = xx_gdi_create(device, 0);
        bool valid = reader && xx_gdi_check_is_valid(&reader->format, NULL);
        xx_gdi_free(reader);
        if (valid) result = XX_FILE_TYPE_GDI;
    }
    if (result == XX_FILE_TYPE_UNKNOWN && size <= 131072 && xx_ccd_test_magic(prefix, prefix_size)) {
        xx_ccd *reader = xx_ccd_create(device, 0);
        bool valid = reader && xx_ccd_check_is_valid(&reader->format, NULL);
        xx_ccd_free(reader);
        if (valid) result = XX_FILE_TYPE_CCD;
    }
    if (result == XX_FILE_TYPE_UNKNOWN && size <= 65536 && prefix_size >= 2U &&
        (prefix[0] == '/' || prefix[0] == 'C' || prefix[0] == ' ' || prefix[0] == '\t' || prefix[0] == '\r' || prefix[0] == '\n')) {
        bool candidate = xx_cdrdao_toc_test_magic(prefix, prefix_size);
        if (!candidate && size > (int64_t)prefix_size) {
            uint8_t *sheet = (uint8_t *)xx_mem_alloc((size_t)size);
            if (sheet) {
                candidate = xx_io_seek64(device, 0, SEEK_SET) == 0 && probe_read_exact(device, sheet, (size_t)size) && xx_cdrdao_toc_test_magic(sheet, (size_t)size);
                xx_mem_free(sheet);
            }
        }
        if (candidate) {
            xx_cdrdao_toc *reader = xx_cdrdao_toc_create(device, 0);
            bool valid = reader && xx_cdrdao_toc_check_is_valid(&reader->format, NULL);
            xx_cdrdao_toc_free(reader);
            if (valid) result = XX_FILE_TYPE_CDRDAO_TOC;
        }
    }
    if (result == XX_FILE_TYPE_UNKNOWN && prefix_size >= 18U && !xx_rt_memcmp(prefix, "MEDIA DESCRIPTOR", 16U)) {
        xx_mds *reader = xx_mds_create(device, 0);
        bool valid = reader && xx_mds_check_is_valid(&reader->format, NULL);
        xx_mds_free(reader);
        if (valid) result = XX_FILE_TYPE_MDS;
    }
    if (result == XX_FILE_TYPE_UNKNOWN && size >= 84 + 409600 && size <= 84 + 1474560) {
        uint8_t header[84];
        if (xx_io_seek64(device, 0, SEEK_SET) == 0 && probe_read_exact(device, header, sizeof(header)) && xx_diskcopy42_test_magic(header, sizeof(header))) {
            xx_diskcopy42 *reader = xx_diskcopy42_create(device, 0);
            bool valid = reader && xx_diskcopy42_check_is_valid(&reader->format, NULL);
            xx_diskcopy42_free(reader);
            if (valid) result = XX_FILE_TYPE_DISKCOPY42;
        }
    }
    if (result == XX_FILE_TYPE_UNKNOWN && size >= 102400 && size <= 4194304) {
        uint8_t catalog[8];
        if (xx_io_seek64(device, 256, SEEK_SET) == 0 && probe_read_exact(device, catalog, sizeof(catalog)) && catalog[5] <= 248U && (catalog[5] & 7U) == 0U &&
            ((((unsigned)catalog[6] & 3U) << 8U) | catalog[7]) >= 400U && ((((unsigned)catalog[6] & 3U) << 8U) | catalog[7]) <= 800U) {
            xx_acorn_dfs *reader = xx_acorn_dfs_create(device, 0);
            bool valid = reader && xx_acorn_dfs_check_is_valid(&reader->format, NULL);
            xx_acorn_dfs_free(reader);
            if (valid) result = XX_FILE_TYPE_ACORN_DFS;
        }
    }
    if (result == XX_FILE_TYPE_UNKNOWN && (size == 7520256 || size == 5013504) &&
        matches(device, prefix, prefix_size, size, 0, (const unsigned char *)"\x00\x01\x00\xFF\x4C\x0A\x4C\x14\x01\x00", 10)) {
        xx_cbm_d90 *reader = xx_cbm_d90_create_ex(device, 0, size == 5013504 ? XX_CBM_D90_9060 : XX_CBM_D90_9090);
        bool valid = reader && xx_cbm_d90_check_is_valid(&reader->format, NULL);
        xx_cbm_d90_free(reader);
        if (valid) result = XX_FILE_TYPE_CBM_D90;
    }
    if (result == XX_FILE_TYPE_UNKNOWN && size == 176640 && matches(device, prefix, prefix_size, size, 91394, (const unsigned char *)"\x01", 1)) {
        xx_cbm_d67 *reader = xx_cbm_d67_create(device, 0);
        bool valid = reader && xx_cbm_d67_check_is_valid(&reader->format, NULL);
        xx_cbm_d67_free(reader);
        if (valid) result = XX_FILE_TYPE_CBM_D67;
    }
    if (result == XX_FILE_TYPE_UNKNOWN && (size == 533248 || size == 535331 || size == 1066496 || size == 1070662)) {
        xx_cbm_d8x *reader = xx_cbm_d8x_create(device, 0);
        bool valid = false;
        if (reader) {
            if (size >= 1066496) {
                xx_cbm_d8x_destroy(reader);
                xx_cbm_d8x_init_ex(reader, device, 0, XX_CBM_D8X_8250);
            }
            valid = xx_cbm_d8x_check_is_valid(&reader->format, NULL);
        }
        xx_cbm_d8x_free(reader);
        if (valid) result = XX_FILE_TYPE_CBM_D8X;
    }
    if (result == XX_FILE_TYPE_UNKNOWN && (size == 349696 || size == 351062) && matches(device, prefix, prefix_size, size, 91394, (const unsigned char *)"A\x80", 2)) {
        xx_cbm_d71 *reader = xx_cbm_d71_create(device, 0);
        bool valid = reader && xx_cbm_d71_check_is_valid(&reader->format, NULL);
        xx_cbm_d71_free(reader);
        if (valid) result = XX_FILE_TYPE_CBM_D71;
    }
    if (result == XX_FILE_TYPE_UNKNOWN && (size == 819200 || size == 822400) &&
        matches(device, prefix, prefix_size, size, 399360, (const unsigned char *)"\x28\x03\x44\0", 4)) {
        xx_cbm_d81 *reader = xx_cbm_d81_create(device, 0);
        bool valid = reader && xx_cbm_d81_check_is_valid(&reader->format, NULL);
        xx_cbm_d81_free(reader);
        if (valid) result = XX_FILE_TYPE_CBM_D81;
    }
    if (result == XX_FILE_TYPE_UNKNOWN && (size == 174848 || size == 175531 || size == 196608 || size == 197376) &&
        matches(device, prefix, prefix_size, size, 91394, (const unsigned char *)"A\0", 2)) {
        xx_cbm_d64 *reader = xx_cbm_d64_create(device, 0);
        bool valid = reader && xx_cbm_d64_check_is_valid(&reader->format, NULL);
        if (!valid && reader && size >= 196608) {
            xx_cbm_d64_destroy(reader);
            xx_cbm_d64_init_ex(reader, device, 0, XX_CBM_D64_SPEED40);
            valid = xx_cbm_d64_check_is_valid(&reader->format, NULL);
        }
        if (!valid && reader && size >= 196608) {
            xx_cbm_d64_destroy(reader);
            xx_cbm_d64_init_ex(reader, device, 0, XX_CBM_D64_DOLPHIN40);
            valid = xx_cbm_d64_check_is_valid(&reader->format, NULL);
        }
        xx_cbm_d64_free(reader);
        if (valid) result = XX_FILE_TYPE_CBM_D64;
    }
    if (result == XX_FILE_TYPE_UNKNOWN && size >= 12 && size <= 16777232 && prefix_size >= 4U) {
        uint32_t packed = ((uint32_t)prefix[0] << 24U) | ((uint32_t)prefix[1] << 16U) | ((uint32_t)prefix[2] << 8U) | prefix[3];
        bool candidate = (packed <= (uint32_t)size && (packed + 12U == (uint32_t)size || packed + 16U == (uint32_t)size)) || !xx_rt_memcmp(prefix, "ACE!", 4U) ||
                         !xx_rt_memcmp(prefix, "FVL0", 4U) || !xx_rt_memcmp(prefix, "GR20", 4U) || !xx_rt_memcmp(prefix, "MD10", 4U) ||
                         !xx_rt_memcmp(prefix, "MD11", 4U) || matches(device, prefix, prefix_size, size, -4, (const unsigned char *)"JEK!", 4U);
        if (candidate) {
            xx_bytekiller *reader = xx_bytekiller_create(device, 0);
            bool valid = reader && xx_bytekiller_check_is_valid(&reader->format, NULL);
            xx_bytekiller_free(reader);
            if (valid) result = XX_FILE_TYPE_BYTEKILLER;
        }
    }
    if (result == XX_FILE_TYPE_UNKNOWN && size >= 61 && size <= 64 * 1024 * 1024 && matches(device, prefix, prefix_size, size, -3, (const unsigned char *)"DWC", 3U)) {
        xx_dwc *reader = xx_dwc_create(device, 0);
        bool valid = reader && xx_dwc_check_is_valid(&reader->format, NULL);
        xx_dwc_free(reader);
        if (valid) result = XX_FILE_TYPE_DWC;
    }
    /* AnaDisk has no magic. Only try it after all anchored probes, and ask
     * its conservative parser to validate the complete stream: at least two
     * nonempty sectors, plausible per-sector geometry, and no trailing bytes.
     * The native reader separately bounds the file, record count and sizes. */
    if (result == XX_FILE_TYPE_UNKNOWN && size >= 18 && size <= 64 * 1024 * 1024 && prefix_size >= 8U && prefix[0] <= 99U && prefix[1] <= 3U && prefix[2] <= 99U &&
        prefix[3] <= 3U && prefix[4] <= 63U && prefix[5] <= 7U && ((unsigned)prefix[6] | ((unsigned)prefix[7] << 8U)) <= 16384U) {
        xx_pce_anadisk *reader = xx_pce_anadisk_create(device, 0);
        bool valid = false;
        if (reader) {
            xx_pce_anadisk_set_conservative_probe(reader, true);
            valid = xx_format_is_valid(&reader->format, NULL);
        }
        xx_pce_anadisk_free(reader);
        if (valid) result = XX_FILE_TYPE_PCE_ANADISK;
    }
    if (result == XX_FILE_TYPE_UNKNOWN && prefix_size >= 4U && !xx_rt_memcmp(prefix, "Img3", 4U)) {
        xx_dsl1 *reader = xx_dsl1_create(device, 0);
        bool valid = reader && xx_dsl1_check_is_valid(&reader->format, NULL);
        xx_dsl1_free(reader);
        if (valid) result = XX_FILE_TYPE_DSL1;
    }
    if (result == XX_FILE_TYPE_UNKNOWN && prefix_size >= 28U && !xx_rt_memcmp(prefix, "Delphi Package Collection\r\n\x1a", 28U)) {
        xx_dpc *reader = xx_dpc_create(device, 0);
        bool valid = reader && xx_dpc_check_is_valid(&reader->format, NULL);
        xx_dpc_free(reader);
        if (valid) result = XX_FILE_TYPE_DPC;
    }
    if (result == XX_FILE_TYPE_UNKNOWN && prefix_size >= 8U && !xx_rt_memcmp(prefix, "DJcomp\0\0", 8U)) {
        xx_djcomp *reader = xx_djcomp_create(device, 0);
        bool valid = reader && xx_djcomp_check_is_valid(&reader->format, NULL);
        xx_djcomp_free(reader);
        if (valid) result = XX_FILE_TYPE_DJCOMP;
    }
    if (result == XX_FILE_TYPE_UNKNOWN && prefix_size >= 4U && !xx_rt_memcmp(prefix, "DH\x09\x02", 4U)) {
        xx_dh *reader = xx_dh_create(device, 0);
        bool valid = reader && xx_dh_check_is_valid(&reader->format, NULL);
        xx_dh_free(reader);
        if (valid) result = XX_FILE_TYPE_DH;
    }
    if (result == XX_FILE_TYPE_UNKNOWN && prefix_size >= 16U && !xx_rt_memcmp(prefix, "DFSeeImageFile #", 16U)) {
        xx_dfsee_imz *reader = xx_dfsee_imz_create(device, 0);
        bool valid = reader && xx_dfsee_imz_check_is_valid(&reader->format, NULL);
        xx_dfsee_imz_free(reader);
        if (valid) result = XX_FILE_TYPE_DFSEE_IMZ;
    }
done:
    (void)xx_io_seek64(device, saved, SEEK_SET);
    return result;
}
