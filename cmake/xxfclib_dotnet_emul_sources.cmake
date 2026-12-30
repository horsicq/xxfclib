# Explicit PE/CLI reader sources for managed assembly consumers.
list(APPEND XXFC_EMUL_DEFINITIONS XXFC_PROFILE_DOTNET_EMUL)
list(APPEND XXFC_EMUL_FORMAT_SOURCES
    src/strings/xx_string_uppercase.c
    src/xml/xx_xml.c
    src/formats/executable/pe/xx_pe.c
    src/formats/executable/pe/xx_pe_inspect.c
    src/formats/executable/pe/xx_pe_make.c
    src/formats/executable/pe/xx_pe_stream_common.c src/formats/executable/pe/xx_pe_export.c
    src/formats/executable/pe/xx_pe_metadata.c src/formats/executable/pe/xx_pe_import.c
    src/formats/executable/pe/xx_pe_yx.c    src/formats/executable/pe/xx_pe_yx_authenticode.c
    src/formats/executable/dotnet/xx_dotnet.c
    src/formats/executable/dotnet/platforms/xx_dotnet_us_simd.h
    src/formats/executable/dotnet/platforms/xx_dotnet_us_sse2.c
    src/formats/executable/dotnet/platforms/xx_dotnet_us_avx2.c
    src/formats/executable/dotnet/xx_dotnet_inspect.c src/formats/executable/dotnet/xx_dotnet_reader.c
    src/formats/executable/dotnet/xx_dotnet_cil.c src/formats/executable/dotnet/xx_dotnet_edit.c
    src/formats/executable/dotnet/xx_dotnet_resource_reader.c
    src/formats/executable/dotnet/xx_dotnet_yx.c src/formats/executable/dotnet/xx_dotnet_yx_method.c
    src/algo/sha/xx_sha.c src/algo/sha/xx_sha_simd.c
    src/algo/sha/platforms/xx_sha_neon.c src/algo/sha/platforms/xx_sha_arm_crypto.c
    src/algo/adler32/xx_adler32.c
    src/algo/adler32/platforms/xx_adler32_sse2.c src/algo/adler32/platforms/xx_adler32_avx2.c
    src/algo/adler32/platforms/xx_adler32_neon.c src/algo/adler32/platforms/xx_adler32_arm_dotprod.c
    src/algo/deflate/xx_deflate.c src/algo/deflate/xx_zlib_stream.c
    src/algo/deflate/xx_deflate_dec.c src/algo/deflate/xx_deflate_enc.c
    src/algo/deflate/platforms/xx_deflate_sse2.c
    src/algo/deflate/platforms/xx_deflate_avx2.c
    src/algo/deflate/platforms/xx_deflate_neon.c)
