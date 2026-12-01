# Explicit APK/DEX reader dependency closure; no registry or unrelated codecs.
list(APPEND XXFC_EMUL_DEFINITIONS XXFC_PROFILE_APK_EMUL)
list(APPEND XXFC_EMUL_FORMAT_SOURCES
    src/algo/store/xx_store.c
    src/algo/deflate/xx_deflate.c src/algo/deflate/xx_deflate_dec.c
    src/algo/deflate/xx_deflate_enc.c
    src/algo/deflate/platforms/xx_deflate_sse2.c
    src/algo/deflate/platforms/xx_deflate_avx2.c
    src/algo/deflate/platforms/xx_deflate_neon.c
    src/formats/archive/zip/xx_zip.c src/formats/archive/zip/xx_zip_inspect.c
    src/formats/installer/apk/xx_apk.c src/formats/installer/apk/xx_apk_inspect.c
    src/formats/executable/dex/xx_dex.c src/formats/executable/dex/xx_dex_inspect.c)
