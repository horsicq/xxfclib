/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 */
#include "xxfclib/rt/xx_rt.h"
#include "xxfclib/codepages/xx_codepage_names.h"
#include "xx_codepage_internal.h"
#include "xxfclib/data/xx_pd.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "../formats/common/xx_utf8_validation.h"

/* Named here, not looked up: a build with CP437 only (XXFC_CODEPAGE_ALL off)
 * has these tables too. */
extern const xx_codepage xx_codepage_cp1251, xx_codepage_koi8_u, xx_codepage_cp866, xx_codepage_iso8859_5;
extern const xx_codepage xx_codepage_cp1252, xx_codepage_cp850, xx_codepage_cp437;

#define CYRILLIC 4U
static const xx_codepage *const cyrillic[CYRILLIC] = {&xx_codepage_cp1251, &xx_codepage_koi8_u, &xx_codepage_cp866, &xx_codepage_iso8859_5};

/* What a letter costs after the one before it, 'A' (common) to 'P' (never):
 * the logarithm of how often Russian words have the pair. Rows: the letter
 * before, none first; columns: none (the word ends), then U+0430..U+044F. */
static const char pair_cost[33][34] = {
    "PJJGKHMNHHPHLIGGEIFIIJNLLLPPPPKPN", /* word start */
    "EPJHJIJKHOJIGIFPIHIFONMJJOPPPPPLH", /* U+0430 */
    "KFPPPPGPMIPIFMGFPFMPFPJLPPIGHPPPN", /* U+0431 */
    "HEPMPNEPOGPIHNHELKJKIPOPPPNPGPPPK", /* U+0432 */
    "HGPPNMIPPGPPGNHCPEPPGPPPPPPPMPPPP", /* U+0433 */
    "IEPJOJEKOFPIJOGEKJKOHPNLLNPPKNPPM", /* U+0434 */
    "EPMIKGKMKMJHHHEKLFHGPNNNKMLPPPPPP", /* U+0435 */
    "OGKPPHCPPDPIPMEMPPPPLPPPPPPPPPPPP", /* U+0436 */
    "JCLFPHINOIPILGGEPKPPIPPPPPPPJLPPM", /* U+0437 */
    "FLJIKJGMHIHHIGHLKHGFPJMJIMPPPPPLG", /* U+0438 */
    "BPPMPKPPPPPJHPKPPPGGPPPPPPPPPPPPP", /* U+0439 */
    "GDPLPPIPPGPPGPJDPGHHHPPKPPPPPPPPP", /* U+043A */
    "HGMPPPEJPFPKMPJEPPOPJPPPNPPPKEPHH", /* U+043B */
    "EFPKPPDPPGPMMJJFHPOPHPPPPPPPHPPPJ", /* U+043C */
    "HEPPPLFPOEPLPPGEPPKHJNPNNPPPFMPNL", /* U+043D */
    "FPHFHGIIJKHHHHHLHGGGPNMPKMPPPPPPN", /* U+043E */
    "KGPPPPFPPHPLJPMDLDMLGPPMPPPPLPPPN", /* U+043F */
    "HEPJNPEJPFPLPJIEPKKIHPLPPKPPIPPPL", /* U+0440 */
    "IINJPPHPPHPGGKLGHMIDJPKMPMPOKJPPH", /* U+0441 */
    "GFPHPPFPPFPJLMIFMGIPJOPPNPPPIEPPP", /* U+0442 */
    "ENKLJHHHIPLHHHIPHHFFPNNPJNIPPPPGP", /* U+0443 */
    "KEPPPPIPPCPPIPPEPGPHIKPPPPPPNPPPP", /* U+0444 */
    "CILIPLHPPJPPNKHDPGNPKPPPPNPPPPNPP", /* U+0445 */
    "HFPIPPEPPBPPPPPMPPPPJPPPPPPPHPPNP", /* U+0446 */
    "KEPPPPCPPEPIOPFLPPLIOPPPPOPPPLPPP", /* U+0447 */
    "KFPPPPDPPDPILPGJPHPJMPPPPPPPPPPPP", /* U+0448 */
    "MFPPPPBPPDPPPPLPPPPPJPPPPPPPPKPPP", /* U+0449 */
    "NNNNNNBNNNNNNNNNNNNNNNNNNNNNNNNND", /* U+044A */
    "DPJHPIFPLPDJIGPPKJLHPPGPMKNPPPPPO", /* U+044B */
    "BPNPPPMPGPPKPJEPPPHJPNPLPJPPPPPKO", /* U+044C */
    "OOOOKOOOOOJFCKIOOGODOJOOOHOOOOOOO", /* U+044D */
    "DPKPNMPPPPNKPPPPPPMFPPPPDPDPPPPJP", /* U+044E */
    "BPPIPLHOIPNPOJJPPJPHPPMLNPLPPPPJK", /* U+044F */
};

typedef struct names_votes {
    uint64_t together; /* neighbours that both are bytes from 0x80 */
    uint64_t mixed;    /* neighbours of which one is an ASCII letter */
    uint64_t cost[CYRILLIC];
    uint64_t windows, dos; /* what speaks for Windows-1252 and for CP850 */
} names_votes;

static bool high(char value)
{
    return ((unsigned char)value & 0x80U) != 0U;
}

static bool ascii_name(const char *name)
{
    while (*name && !high(*name)) ++name;
    return !*name;
}

static bool ascii_letter(char value)
{
    return (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z');
}

static bool names_valid(const char *name, size_t length)
{
    return bounded_utf8((const uint8_t *)name, length, NULL);
}

/* The length without the bytes of a last character that is cut, or 0: the
 * name field of a TAR header holds 100 bytes, and old writers cut there. The
 * rest must have a whole character of UTF-8, or any long name that ends in a
 * letter of a codepage would do. */
static size_t names_cut_utf8(const char *name, size_t length)
{
    size_t tail, whole;
    if (length < 97U) return 0U;
    for (tail = 1U; tail <= 3U; ++tail) {
        unsigned char lead = (unsigned char)name[length - tail];
        if ((lead & 0xC0U) == 0x80U) continue;
        if (lead < 0xC2U || lead > 0xF4U || tail >= (lead < 0xE0U ? 2U : lead < 0xF0U ? 3U : 4U)) return 0U;
        for (whole = 0U; whole < length - tail && !high(name[whole]); ++whole) {}
        return whole < length - tail && names_valid(name, length - tail) ? length - tail : 0U;
    }
    return 0U;
}

/* 1..32 for a Cyrillic letter, by its lower case one; 0 for the rest. */
static unsigned names_letter(uint32_t scalar, bool *upper)
{
    *upper = scalar < 0x0430U;
    if (scalar >= 0x0410U && scalar <= 0x044FU) return (scalar - 0x0410U) % 32U + 1U;
    if (scalar >= 0x0490U && scalar <= 0x0491U) { /* the Ukrainian g */
        *upper = scalar == 0x0490U;
        return 4U;
    }
    switch (scalar) {
        case 0x0401U: /* io, and Ukrainian ie, i, yi, as letters near them */
        case 0x0451U:
        case 0x0404U:
        case 0x0454U: return 6U;
        case 0x0406U:
        case 0x0456U:
        case 0x0407U:
        case 0x0457U: return 9U;
        default: return 0U;
    }
}

/* How little the name looks like Russian in the codepage. *pairs is the
 * number of letter pairs, or 0 when a byte from 0x80 is no letter or a letter
 * has not the case it has in a word. */
static uint64_t names_cost(const xx_codepage *page, const char *name, size_t *pairs)
{
    uint64_t cost = 0U;
    size_t capitals = 0U, small = 0U;
    unsigned before = 0U;
    bool other = false; /* the byte before is from 0x80 and no letter */
    bool words = true;
    *pairs = 0U;
    for (;; ++name) {
        uint32_t scalar = high(*name) ? xx_codepage_decode_byte(page, (unsigned char)*name, 0U) : 0U;
        bool upper = false;
        unsigned letter = scalar ? names_letter(scalar, &upper) : 0U;
        if (before || letter) {
            cost += (unsigned)(pair_cost[before][letter] - 'A');
            ++*pairs;
        }
        if (!letter) {
            capitals = small = 0U;
            if (high(*name)) {
                /* Quotes, dashes, the numero sign and the like do occur, but
                 * hardly one after another. */
                bool sign = scalar == 0xA0U || scalar == 0xA9U || scalar == 0xABU || scalar == 0xAEU || scalar == 0xB0U || scalar == 0xBBU ||
                            (scalar >= 0x2013U && scalar <= 0x201EU) || scalar == 0x2116U;
                cost += sign && !other ? 6U : 14U;
                words = false;
            }
        } else if (upper ? small != 0U : capitals > 1U) {
            cost += 10U;
            words = false;
            if (upper) ++capitals;
            else ++small;
        } else if (upper) {
            if (capitals++) ++cost;
        } else ++small;
        before = letter;
        other = high(*name) && !letter;
        if (!*name) break;
    }
    if (!words) *pairs = 0U;
    return cost;
}

/* Whether a UTF-8 name is likely a CP866 one: three small letters there can
 * be a character of UTF-8 (U+182C is the Russian for "myself"). Such words
 * have about 6 a pair, Chinese characters read as CP866 about 10. */
static bool names_by_chance(const char *name)
{
    const char *cursor;
    size_t pairs;
    uint64_t cost = names_cost(&xx_codepage_cp866, name, &pairs);
    for (cursor = name; *cursor; ++cursor)
        if ((unsigned char)*cursor >= 0xF0U) return false; /* emoji: capitals */
    return pairs && cost <= (uint64_t)pairs * 8U;
}

/* What a byte from 0x80 says for CP850: 2 for a letter there that is a sign
 * in Windows-1252, 1 for one that both could have, 0 for none. Names made on
 * Windows do hold quotes, dashes, the ellipsis and the like; they are told
 * from the letters by where they stand in a word. */
static unsigned names_dos_letter(char previous, unsigned char byte, char next)
{
    bool left = ascii_letter(previous) || high(previous), right = ascii_letter(next) || high(next);
    switch (byte) {
        case 0x92U: return 0U;
        case 0x91U:
        case 0x93U: return left && right ? 2U : 0U;
        case 0x84U: return left ? 2U : 0U;
        case 0x80U:
        case 0x85U:
        case 0x94U:
        case 0x95U:
        case 0x96U:
        case 0x97U:
        case 0x99U: return right ? 2U : 0U;
        case 0x8AU:
        case 0x8CU:
        case 0x8EU:
        case 0x9AU: return 1U;
        case 0x9CU: return 0U;
        default: return byte <= 0x9DU ? 2U : byte >= 0xA0U && byte <= 0xA5U ? 1U : 0U;
    }
}

static void names_vote(names_votes *votes, const char *name)
{
    size_t i, pairs;
    for (i = 0U; i < CYRILLIC; ++i) votes->cost[i] += names_cost(cyrillic[i], name, &pairs);
    for (i = 0U; name[i]; ++i) {
        unsigned char byte = (unsigned char)name[i];
        if (high(name[i]) && high(name[i + 1U])) ++votes->together;
        else if ((high(name[i]) && ascii_letter(name[i + 1U])) || (ascii_letter(name[i]) && high(name[i + 1U]))) ++votes->mixed;
        if (byte >= 0xC0U && byte != 0xD7U && byte != 0xF7U) ++votes->windows;
        if (high(name[i])) votes->dos += names_dos_letter(i ? name[i - 1U] : '\0', byte, name[i + 1U]);
    }
}

static const xx_codepage *names_page(const names_votes *votes)
{
    size_t i, best = 0U;
    if (votes->together <= votes->mixed) return votes->dos > votes->windows ? &xx_codepage_cp850 : &xx_codepage_cp1252;
    for (i = 1U; i < CYRILLIC; ++i)
        if (votes->cost[i] < votes->cost[best]) best = i;
    return cyrillic[best];
}

/* The bytes from start on in the codepage; an undefined byte is U+0080..9F,
 * as Windows has it, so that no two bytes are one character. */
static char *names_convert(const xx_codepage *page, const char *name, size_t length, size_t start)
{
    size_t i, out = start;
    char *result;
    if (length > (SIZE_MAX - 1U) / 3U || !(result = (char *)xx_mem_alloc(length * 3U + 1U))) return NULL;
    if (start) xx_mem_copy(result, name, start);
    for (i = start; i < length; ++i) {
        unsigned char byte = (unsigned char)name[i];
        uint32_t scalar = byte < 0x80U ? byte : xx_codepage_decode_byte(page, byte, byte);
        if (scalar < 0x80U) result[out++] = (char)scalar;
        else if (scalar < 0x800U) {
            result[out++] = (char)(0xC0U | (scalar >> 6U));
            result[out++] = (char)(0x80U | (scalar & 0x3FU));
        } else {
            result[out++] = (char)(0xE0U | (scalar >> 12U));
            result[out++] = (char)(0x80U | ((scalar >> 6U) & 0x3FU));
            result[out++] = (char)(0x80U | (scalar & 0x3FU));
        }
    }
    result[out] = '\0';
    return result;
}

/* The names of other than ASCII as they will be, each with what it was. */
#define NAMES_PROBES 64U
typedef struct names_slot {
    uint64_t hash;
    const char *name, *raw;
} names_slot;

typedef struct names_table {
    names_slot *slots; /* at least four for a name, so a long search is rare */
    size_t mask;
} names_table;

/* Enters a name; false when a different one has become the same, or when the
 * search gets too long, which only made-up names cause. */
static bool names_enter(names_table *table, const char *name, const char *raw)
{
    uint64_t hash = UINT64_C(0xCBF29CE484222325);
    const char *cursor;
    unsigned probe;
    size_t at;
    for (cursor = name; *cursor; ++cursor) hash = (hash ^ (unsigned char)*cursor) * UINT64_C(0x100000001B3);
    at = (size_t)(hash ^ (hash >> 32U)) & table->mask;
    for (probe = 0U; probe < NAMES_PROBES; ++probe, at = (at + 1U) & table->mask) {
        names_slot *slot = &table->slots[at];
        if (!slot->name) {
            slot->hash = hash;
            slot->name = name;
            slot->raw = raw;
            return true;
        }
        if (slot->hash == hash && xx_rt_strcmp(slot->name, name) == 0) return xx_rt_strcmp(slot->raw, raw) == 0;
    }
    return false;
}

/* Reads each converted name that is equal to another one, but was not, in the
 * first codepage that makes it a name of its own. One codepage never makes
 * two names equal; only UTF-8 names beside the converted ones do. */
static bool names_separate(char **const *names, char **changed, size_t count, size_t total)
{
    static const xx_codepage *const others[] = {&xx_codepage_cp437,  &xx_codepage_cp1252, &xx_codepage_cp850,    &xx_codepage_cp1251,
                                                &xx_codepage_koi8_u, &xx_codepage_cp866,  &xx_codepage_iso8859_5};
    names_table table = {0};
    size_t i, k, capacity = 4U;
    bool success = false;
    while (capacity / 4U < total) {
        if (capacity > SIZE_MAX / sizeof(*table.slots) / 2U) return false;
        capacity *= 2U;
    }
    if (!(table.slots = (names_slot *)xx_mem_calloc(capacity, sizeof(*table.slots)))) return false;
    table.mask = capacity - 1U;
    for (i = 0U; i < count; ++i)
        if (!changed[i] && names[i] && *names[i] && !ascii_name(*names[i])) names_enter(&table, *names[i], *names[i]);
    /* First all names that fit, so that one that does not takes none of them. */
    for (i = 0U; i < count; ++i)
        if (changed[i]) names_enter(&table, changed[i], *names[i]);
    for (i = 0U; i < count; ++i) {
        if (!changed[i]) continue;
        for (k = 0U; k < sizeof(others) / sizeof(others[0]) && !names_enter(&table, changed[i], *names[i]); ++k) {
            char *other = names_convert(others[k], *names[i], xx_str_len(*names[i]), 0U);
            if (!other) goto cleanup;
            xx_mem_free(changed[i]);
            changed[i] = other;
        }
    }
    success = true;
cleanup:
    xx_mem_free(table.slots);
    return success;
}

bool xx_codepage_names_to_utf8(char **const *names, size_t count)
{
    names_votes votes = {0};
    const xx_codepage *page;
    char **changed;
    size_t i, others = 0U, kept = 0U, cuts = 0U;
    bool chance, success = false;
    for (i = 0U; i < count; ++i) {
        const char *name = names[i] ? *names[i] : NULL;
        size_t length;
        if (!name) continue;
        length = xx_str_len(name);
        if (names_valid(name, length)) continue;
        ++others;
        if (names_cut_utf8(name, length)) ++cuts;
        else names_vote(&votes, name);
    }
    if (!others) return true;
    page = names_page(&votes);
    /* Beside one name that can only be UTF-8 the others are UTF-8 too. */
    chance = page == &xx_codepage_cp866;
    for (i = 0U; chance && i < count; ++i) {
        const char *name = names[i] ? *names[i] : NULL;
        if (name && !ascii_name(name) && names_valid(name, xx_str_len(name)) && !names_by_chance(name)) chance = false;
    }
    if (count > SIZE_MAX / sizeof(*changed) || !(changed = (char **)xx_mem_calloc(count, sizeof(*changed)))) return false;
    for (i = 0U; i < count; ++i) {
        const char *name = names[i] ? *names[i] : NULL;
        size_t length, cut;
        if (!name || ascii_name(name)) continue;
        length = xx_str_len(name);
        if (!chance && names_valid(name, length)) {
            ++kept;
            continue;
        }
        cut = names_cut_utf8(name, length);
        if (!(changed[i] = names_convert(cut ? &xx_codepage_cp1252 : page, name, length, cut))) goto cleanup;
    }
    if ((kept || cuts) && !names_separate(names, changed, count, kept + others)) goto cleanup;
    for (i = 0U; i < count; ++i) {
        if (!changed[i]) continue;
        xx_mem_free(*names[i]);
        *names[i] = changed[i];
        changed[i] = NULL;
    }
    success = true;
cleanup:
    for (i = 0U; i < count; ++i)
        if (changed[i]) xx_mem_free(changed[i]);
    xx_mem_free(changed);
    return success;
}
