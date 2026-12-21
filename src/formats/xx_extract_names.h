/* Names that a reader judges while it reads an archive and writes later.
 *
 * On Windows xx_io_extract_map_names() has '_' written for a character that no
 * file name can hold there, but it is switched on around a member's extraction
 * only, not while the archive is read. So a reader does not count these
 * characters when it reads a name (xx_extract_maps_names), and refuses the
 * member where it is about to write it if the switch is off
 * (xx_extract_name_refused). Elsewhere each reader keeps its own rule. */
#ifndef XX_EXTRACT_NAMES_H
#define XX_EXTRACT_NAMES_H

#include "xxfclib/io/xx_io.h"

/* '_' can be written for a character that no file name can hold here. */
static inline bool xx_extract_maps_names(void)
{
#if defined(_WIN32)
    return true;
#else
    return false;
#endif
}

/* Windows allows the character in no file name. */
static inline bool xx_extract_char_forbidden(unsigned char c)
{
    return c < 0x20U || c == '<' || c == '>' || c == ':' || c == '"' || c == '|' || c == '?' || c == '*';
}

static inline bool xx_extract_name_forbidden(const char *name)
{
    for (; name && *name; ++name)
        if (xx_extract_char_forbidden((unsigned char)*name)) return true;
    return false;
}

/* The member must not be written: its name holds such a character and '_' is
 * not written for it now. */
static inline bool xx_extract_name_refused(const char *name)
{
    return xx_extract_maps_names() && !xx_io_extract_names_mapped() && xx_extract_name_forbidden(name);
}

#endif /* XX_EXTRACT_NAMES_H */
