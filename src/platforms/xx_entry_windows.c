/* Copyright (c) 2026 hors<horsicq@gmail.com>
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

/**
 * @file xx_entry_windows.c
 * @brief Windows DLL entry point and compiler support routines for CRT-free build.
 */

#if defined(_WIN32)

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stddef.h>

/* DLL entry point. The CRT-free shared build names this as /ENTRY, so it has
 * to exist there -- but only there. Defined unconditionally it also lands in
 * the static archive, and then any consumer that links xxfclib into a DLL of
 * its own and defines no DllMain silently inherits this one, handing xxfclib
 * that DLL's load-time behaviour. XXFC_BUILD_SHARED is set on the shared
 * target and nowhere else. */
#if defined(XXFC_BUILD_SHARED)
#include "xxfclib/global/xx_global.h"
#if defined(XXFC_NO_CRT)
#include "../crt/platforms/xx_crt_windows_internal.h"
#endif

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpvReserved)
{
    (void)hinstDLL;

    /* Unloaded with FreeLibrary rather than at process exit: give the
     * process-wide per-thread slots back (xx_tls.h). */
    if ((fdwReason == DLL_PROCESS_DETACH) && (lpvReserved == NULL)) {
#if defined(XXFC_NO_CRT)
        xx_crt_stdio_shutdown();
        xx_crt_env_shutdown();
#endif
        xx_global_release_thread_slots();
    }

    return TRUE;
}
#endif

/* A hosted CRT supplies its own floating-point marker. The freestanding
 * DLL owns the marker here; its standard memory names come from our CRT core. */
#if defined(_MSC_VER) && defined(XXFC_NO_CRT)

/* Standard memory names come from src/crt/platforms/xx_crt_windows.c.
 * Keep only the compiler's floating-point marker here. */
int _fltused = 0x9875;

#endif /* _MSC_VER && XXFC_NO_CRT */

#endif /* _WIN32 */
