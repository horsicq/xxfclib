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

/* js_lex.c - tokeniser. The whole source is converted into a token array up
 * front; regular-expression literals are disambiguated from division using
 * the classic "previous significant token" heuristic.                       */

#include "xx_js_lex.h"
#include "../regex/xx_regex_js_lex.h"

/* A short list per initial avoids searching every keyword. */
static JSTokType keyword(const char *p, size_t nSize)
{
#define KEYWORD(word, type) if (nSize == sizeof(word) - 1 && !xx_rt_memcmp(p, word, nSize)) return type
    switch (*p) {
        case 'b':
            KEYWORD("break", T_BREAK);
            break;
        case 'c':
            KEYWORD("case", T_CASE);
            KEYWORD("catch", T_CATCH);
            KEYWORD("const", T_VAR);
            KEYWORD("continue", T_CONTINUE);
            break;
        case 'd':
            KEYWORD("debugger", T_DEBUGGER);
            KEYWORD("default", T_DEFAULT);
            KEYWORD("delete", T_DELETE);
            KEYWORD("do", T_DO);
            break;
        case 'e':
            KEYWORD("else", T_ELSE);
            break;
        case 'f':
            KEYWORD("false", T_FALSE);
            KEYWORD("finally", T_FINALLY);
            KEYWORD("for", T_FOR);
            KEYWORD("function", T_FUNCTION);
            break;
        case 'i':
            KEYWORD("if", T_IF);
            KEYWORD("in", T_IN);
            KEYWORD("instanceof", T_INSTANCEOF);
            break;
        case 'l':
            KEYWORD("let", T_VAR);
            break;
        case 'n':
            KEYWORD("new", T_NEW);
            KEYWORD("null", T_NULL);
            break;
        case 'r':
            KEYWORD("return", T_RETURN);
            break;
        case 's':
            KEYWORD("switch", T_SWITCH);
            break;
        case 't':
            KEYWORD("this", T_THIS);
            KEYWORD("throw", T_THROW);
            KEYWORD("true", T_TRUE);
            KEYWORD("try", T_TRY);
            KEYWORD("typeof", T_TYPEOF);
            break;
        case 'v':
            KEYWORD("var", T_VAR);
            KEYWORD("void", T_VOID);
            break;
        case 'w':
            KEYWORD("while", T_WHILE);
            KEYWORD("with", T_WITH);
            break;
    }
#undef KEYWORD
    return T_IDENT;
}

/* Longest match, including at the terminating NUL. Exponentiation stays
 * two tokens to preserve the parser's SyntaxError. */
static JSTokType punctuator(const char *p, size_t *pSize)
{
    *pSize = 1;
    switch (*p) {
        case '{': return T_LBRACE;
        case '}': return T_RBRACE;
        case '(': return T_LPAREN;
        case ')': return T_RPAREN;
        case '[': return T_LBRACKET;
        case ']': return T_RBRACKET;
        case ';': return T_SEMI;
        case ',': return T_COMMA;
        case '~': return T_BNOT;
        case '?': return T_QUESTION;
        case ':': return T_COLON;
        case '.':
            if (p[1] != '.' || p[2] != '.') return T_DOT;
            *pSize = 3;
            return T_ELLIPSIS;
        case '=':
            if (p[1] == '>') {
                *pSize = 2;
                return T_ARROW;
            }
            if (p[1] != '=') return T_ASSIGN;
            *pSize = p[2] == '=' ? 3 : 2;
            return p[2] == '=' ? T_SEQ : T_EQ;
        case '!':
            if (p[1] != '=') return T_NOT;
            *pSize = p[2] == '=' ? 3 : 2;
            return p[2] == '=' ? T_SNE : T_NE;
        case '<':
        case '>':
            if (p[1] == '=') {
                *pSize = 2;
                return *p == '<' ? T_LE : T_GE;
            }
            if (p[1] != *p) return *p == '<' ? T_LT : T_GT;
            if (*p == '>' && p[2] == '>') {
                *pSize = p[3] == '=' ? 4 : 3;
                return p[3] == '=' ? T_USHR_ASSIGN : T_USHR;
            }
            *pSize = p[2] == '=' ? 3 : 2;
            if (*p == '<') return p[2] == '=' ? T_SHL_ASSIGN : T_SHL;
            return p[2] == '=' ? T_SHR_ASSIGN : T_SHR;
        case '+':
            if (p[1] != '=' && p[1] != '+') return T_ADD;
            *pSize = 2;
            return p[1] == '=' ? T_ADD_ASSIGN : T_INC;
        case '-':
            if (p[1] != '=' && p[1] != '-') return T_SUB;
            *pSize = 2;
            return p[1] == '=' ? T_SUB_ASSIGN : T_DEC;
        case '&':
            if (p[1] != '=' && p[1] != '&') return T_AND;
            *pSize = 2;
            return p[1] == '=' ? T_AND_ASSIGN : T_LAND;
        case '|':
            if (p[1] != '=' && p[1] != '|') return T_OR;
            *pSize = 2;
            return p[1] == '=' ? T_OR_ASSIGN : T_LOR;
        case '*':
            if (p[1] != '=') return T_MUL;
            *pSize = 2;
            return T_MUL_ASSIGN;
        case '/':
            if (p[1] != '=') return T_DIV;
            *pSize = 2;
            return T_DIV_ASSIGN;
        case '%':
            if (p[1] != '=') return T_MOD;
            *pSize = 2;
            return T_MOD_ASSIGN;
        case '^':
            if (p[1] != '=') return T_XOR;
            *pSize = 2;
            return T_XOR_ASSIGN;
        default: return T_EOF;
    }
}

/* One lookup per byte. Digits (2) may continue an identifier, and the
 * lexer accepts all high bytes at either position. */
static const uint8_t g_ident[256] = {
    /* 00 */ 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    /* 10 */ 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    /* 20 */ 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    /* 30 */ 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 0, 0, 0, 0, 0, 0,
    /* 40 */ 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    /* 50 */ 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 1,
    /* 60 */ 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    /* 70 */ 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0,
    /* 80 */ 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    /* 90 */ 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    /* a0 */ 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    /* b0 */ 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    /* c0 */ 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    /* d0 */ 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    /* e0 */ 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    /* f0 */ 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
};

static int is_digit(int nChar)
{
    return ((nChar >= '0') && (nChar <= '9')) ? 1 : 0;
}

static int is_hex(int nChar)
{
    return (is_digit(nChar) || ((nChar >= 'a') && (nChar <= 'f')) || ((nChar >= 'A') && (nChar <= 'F'))) ? 1 : 0;
}

static int hex_value(int nChar)
{
    if (is_digit(nChar)) {
        return nChar - '0';
    }

    if ((nChar >= 'a') && (nChar <= 'f')) {
        return nChar - 'a' + 10;
    }

    return nChar - 'A' + 10;
}

static void tok_push(JSLexer *pLexer, JSToken token)
{
    if (pLexer->nCount + 1 > pLexer->nCapacity) {
        size_t nNew = pLexer->nCapacity ? pLexer->nCapacity * 2 : 256;

        /* Saturate an unrepresentable request to take the normal OOM path. */
        size_t nBytes = nNew > SIZE_MAX / sizeof(JSToken) ? SIZE_MAX : nNew * sizeof(JSToken);
        pLexer->pTokens = (JSToken *)xx_js_realloc(pLexer->pTokens, nBytes);
        pLexer->nCapacity = nNew;
    }

    pLexer->pTokens[pLexer->nCount++] = token;
}

/* Appends a UTF-8 encoding of a code point (used for \uXXXX escapes). */
static void append_code_point(xx_buf_t *pBuf, unsigned int nCode)
{
    if (nCode < 0x80) {
        xx_buf_append_char(pBuf, (char)nCode);
    } else if (nCode < 0x800) {
        xx_buf_append_char(pBuf, (char)(0xC0 | (nCode >> 6)));
        xx_buf_append_char(pBuf, (char)(0x80 | (nCode & 0x3F)));
    } else if (nCode < 0x10000) {
        xx_buf_append_char(pBuf, (char)(0xE0 | (nCode >> 12)));
        xx_buf_append_char(pBuf, (char)(0x80 | ((nCode >> 6) & 0x3F)));
        xx_buf_append_char(pBuf, (char)(0x80 | (nCode & 0x3F)));
    } else {
        xx_buf_append_char(pBuf, (char)(0xF0 | (nCode >> 18)));
        xx_buf_append_char(pBuf, (char)(0x80 | ((nCode >> 12) & 0x3F)));
        xx_buf_append_char(pBuf, (char)(0x80 | ((nCode >> 6) & 0x3F)));
        xx_buf_append_char(pBuf, (char)(0x80 | (nCode & 0x3F)));
    }
}

/* Reports a lexical error in the same shape the parser uses. */
static void lex_error(char **ppError, const char *pMessage, int nLine)
{
    if (ppError) {
        char sBuf[128];

        xx_rt_snprintf(sBuf, sizeof(sBuf), "SyntaxError: %s at line %d", pMessage, nLine);
        *ppError = xx_js_strdup(sBuf);
    }
}

/* CRLF is one line terminator; standalone CR and LF also end a line. */
static const char *lex_after_line_end(const char *p)
{
    return p + ((*p == '\r' && p[1] == '\n') ? 2 : 1);
}

int js_lex_run(JSLexer *pLexer, const char *pSource, char **ppError)
{
    const char *p = pSource;
    const char *pLineStart = pSource;
    int nLine = 1;
    int bNewLineBefore = 0;

    xx_rt_memset(pLexer, 0, sizeof(*pLexer));
    pLexer->pSource = pSource;

    /* ECMAScript treats U+FEFF as whitespace; skipping it here keeps the
     * first identifier of a BOM-prefixed script from absorbing it.      */
    if (((unsigned char)p[0] == 0xEF) && ((unsigned char)p[1] == 0xBB) && ((unsigned char)p[2] == 0xBF)) {
        p += 3;
        pLineStart = p;
    }

    for (;;) {
        JSToken token = {0};

        /* Skip whitespace and comments. */
        for (;;) {
            if (*p == 0) {
                break;
            }

            if (*p == '\n' || *p == '\r') {
                p = lex_after_line_end(p);
                nLine++;
                pLineStart = p;
                bNewLineBefore = 1;
            } else if ((*p == ' ') || (*p == '\t') || (*p == '\f') || (*p == '\v')) {
                p++;
            } else if ((p[0] == '/') && (p[1] == '/')) {
                while (*p && (*p != '\n') && (*p != '\r')) {
                    p++;
                }
            } else if ((p[0] == '/') && (p[1] == '*')) {
                p += 2;

                while (*p && !((p[0] == '*') && (p[1] == '/'))) {
                    if (*p == '\n' || *p == '\r') {
                        p = lex_after_line_end(p);
                        nLine++;
                        pLineStart = p;
                        bNewLineBefore = 1;
                    } else p++;
                }

                if (*p) {
                    p += 2;
                } else {
                    lex_error(ppError, "unterminated comment", nLine);

                    return 0;
                }
            } else {
                break;
            }
        }

        token.nLine = nLine;
        token.nColumn = (int)(p - pLineStart) + 1;
        token.bNewLineBefore = bNewLineBefore;
        bNewLineBefore = 0;

        if (*p == 0) {
            token.type = T_EOF;
            tok_push(pLexer, token);
            break;
        }

        /* Identifier or keyword. */
        if (g_ident[(unsigned char)*p] == 1) {
            const char *pStart = p;
            size_t nSize;

            do {
                p++;
            } while (g_ident[(unsigned char)*p]);

            nSize = (size_t)(p - pStart);
            token.type = keyword(pStart, nSize);
            /* Property names retain the spelling even for let and const. */
            token.pText = (char *)pStart;
            token.value.nTextSize = nSize;
            tok_push(pLexer, token);
            continue;
        }

        /* Number. */
        if (is_digit((unsigned char)*p) || ((*p == '.') && is_digit((unsigned char)p[1]))) {
            const char *pStart = p;

            if ((p[0] == '0') && ((p[1] == 'x') || (p[1] == 'X'))) {
                double nValue = 0;
                int nDigits = 0;

                p += 2;

                while (is_hex((unsigned char)*p)) {
                    nValue = nValue * 16 + hex_value((unsigned char)*p);
                    nDigits++;
                    p++;
                }

                if (nDigits == 0) {
                    lex_error(ppError, "invalid numeric literal", nLine);

                    return 0;
                }

                token.type = T_NUMBER;
                token.value.nNum = nValue;
                tok_push(pLexer, token);
                continue;
            }

            if ((p[0] == '0') && ((p[1] == 'b') || (p[1] == 'B'))) {
                double nValue = 0;
                int nDigits = 0;

                p += 2;

                while ((*p == '0') || (*p == '1')) {
                    nValue = nValue * 2 + (*p - '0');
                    nDigits++;
                    p++;
                }

                if (nDigits == 0) {
                    lex_error(ppError, "invalid numeric literal", nLine);

                    return 0;
                }

                token.type = T_NUMBER;
                token.value.nNum = nValue;
                tok_push(pLexer, token);
                continue;
            }

            if ((p[0] == '0') && ((p[1] == 'o') || (p[1] == 'O'))) {
                double nValue = 0;
                int nDigits = 0;

                p += 2;

                while ((*p >= '0') && (*p <= '7')) {
                    nValue = nValue * 8 + (*p - '0');
                    nDigits++;
                    p++;
                }

                if (nDigits == 0) {
                    lex_error(ppError, "invalid numeric literal", nLine);

                    return 0;
                }

                token.type = T_NUMBER;
                token.value.nNum = nValue;
                tok_push(pLexer, token);
                continue;
            }

            while (is_digit((unsigned char)*p)) {
                p++;
            }

            if (*p == '.') {
                p++;

                while (is_digit((unsigned char)*p)) {
                    p++;
                }
            }

            if ((*p == 'e') || (*p == 'E')) {
                const char *pSave = p;

                p++;

                if ((*p == '+') || (*p == '-')) {
                    p++;
                }

                if (is_digit((unsigned char)*p)) {
                    while (is_digit((unsigned char)*p)) {
                        p++;
                    }
                } else {
                    p = pSave;
                }
            }

            {
                size_t nLength = (size_t)(p - pStart);
                size_t i = 0;
                double nValue = 0;
                /* Every integer with at most 15 decimal digits is exact in
                 * binary64. Keep fractional / exponent / larger literals on
                 * strtod so its rounding and range behavior is preserved. */
                if (nLength <= 15) {
                    for (; i < nLength && is_digit((unsigned char)pStart[i]); i++) nValue = nValue * 10 + (pStart[i] - '0');
                }
                token.type = T_NUMBER;
                if (i == nLength) token.value.nNum = nValue;
                else {
                    char *pCopy = xx_js_strndup(pStart, nLength);
                    token.value.nNum = xx_rt_strtod(pCopy, NULL);
                    xx_js_free(pCopy);
                }
            }

            tok_push(pLexer, token);
            continue;
        }

        /* String literal. */
        if ((*p == '"') || (*p == '\'')) {
            char nQuote = *p;
            int nStartLine = nLine;
            xx_buf_t buf;

            xx_buf_init(&buf);
            p++;

            while (*p && (*p != nQuote)) {
                if (*p == '\\') {
                    p++;

                    switch (*p) {
                        case 'n':
                            xx_buf_append_char(&buf, '\n');
                            p++;
                            break;
                        case 't':
                            xx_buf_append_char(&buf, '\t');
                            p++;
                            break;
                        case 'r':
                            xx_buf_append_char(&buf, '\r');
                            p++;
                            break;
                        case 'b':
                            xx_buf_append_char(&buf, '\b');
                            p++;
                            break;
                        case 'f':
                            xx_buf_append_char(&buf, '\f');
                            p++;
                            break;
                        case 'v':
                            xx_buf_append_char(&buf, '\v');
                            p++;
                            break;
                        case '0':
                            if (!is_digit((unsigned char)p[1])) {
                                xx_buf_append_char(&buf, '\0');
                                p++;
                            } else {
                                xx_buf_append_char(&buf, *p);
                                p++;
                            }
                            break;
                        case 'x':
                            if (is_hex((unsigned char)p[1]) && is_hex((unsigned char)p[2])) {
                                xx_buf_append_char(&buf, (char)((hex_value((unsigned char)p[1]) << 4) | hex_value((unsigned char)p[2])));
                                p += 3;
                            } else {
                                xx_buf_append_char(&buf, 'x');
                                p++;
                            }
                            break;
                        case 'u':
                            if (is_hex((unsigned char)p[1]) && is_hex((unsigned char)p[2]) && is_hex((unsigned char)p[3]) && is_hex((unsigned char)p[4])) {
                                unsigned int nCode = (unsigned int)((hex_value((unsigned char)p[1]) << 12) | (hex_value((unsigned char)p[2]) << 8) |
                                                                    (hex_value((unsigned char)p[3]) << 4) | hex_value((unsigned char)p[4]));

                                /* A high surrogate followed by \uDC00-\uDFFF is one code
                                 * point; encoding the halves apart would give CESU-8.   */
                                if ((nCode >= 0xD800) && (nCode <= 0xDBFF) && (p[5] == '\\') && (p[6] == 'u') && is_hex((unsigned char)p[7]) &&
                                    is_hex((unsigned char)p[8]) && is_hex((unsigned char)p[9]) && is_hex((unsigned char)p[10])) {
                                    unsigned int nLow = (unsigned int)((hex_value((unsigned char)p[7]) << 12) | (hex_value((unsigned char)p[8]) << 8) |
                                                                       (hex_value((unsigned char)p[9]) << 4) | hex_value((unsigned char)p[10]));

                                    if ((nLow >= 0xDC00) && (nLow <= 0xDFFF)) {
                                        nCode = 0x10000 + ((nCode - 0xD800) << 10) + (nLow - 0xDC00);
                                        p += 6;
                                    }
                                }

                                append_code_point(&buf, nCode);
                                p += 5;
                            } else {
                                xx_buf_append_char(&buf, 'u');
                                p++;
                            }
                            break;
                        case '\n':
                        case '\r':
                            p = lex_after_line_end(p);
                            nLine++;
                            pLineStart = p;
                            break;
                        case 0: break;
                        default:
                            xx_buf_append_char(&buf, *p);
                            p++;
                            break;
                    }
                } else {
                    if (*p == '\n' || *p == '\r') {
                        const char *pEnd = lex_after_line_end(p);
                        /* Preserve the existing accepted raw-string bytes. */
                        xx_buf_append(&buf, p, (size_t)(pEnd - p));
                        p = pEnd;
                        nLine++;
                        pLineStart = p;
                    } else {
                        const char *pStart = p;
                        do {
                            p++;
                        } while (*p && *p != nQuote && *p != '\\' && *p != '\n' && *p != '\r');
                        xx_buf_append(&buf, pStart, (size_t)(p - pStart));
                    }
                }
            }

            if (*p == nQuote) {
                p++;
            } else {
                xx_buf_free(&buf);
                lex_error(ppError, "unterminated string literal", nStartLine);

                return 0;
            }

            token.type = T_STRING;
            token.value.nTextSize = buf.size;
            token.pText = xx_buf_detach(&buf, NULL);
            if (!token.pText) {
                /* The buffer's own allocation failed: no token without text. */
                lex_error(ppError, "out of memory", nStartLine);

                return 0;
            }
            tok_push(pLexer, token);
            continue;
        }

        if (*p == '/') {
            const char *pEnd;

            if (js_regex_lex_literal(pLexer, p, &token, &pEnd)) {
                tok_push(pLexer, token);
                p = pEnd;
                continue;
            }
        }

        {
            size_t nSize;
            token.type = punctuator(p, &nSize);
            if (token.type != T_EOF) {
                tok_push(pLexer, token);
                p += nSize;
                continue;
            }
        }

        if (ppError) {
            char sBuf[128];

            xx_rt_snprintf(sBuf, sizeof(sBuf), "SyntaxError: unexpected character '%c' at line %d", *p, nLine);
            *ppError = xx_js_strdup(sBuf);
        }

        return 0;
    }

    return 1;
}

void js_lex_free(JSLexer *pLexer)
{
    size_t i = 0;

    for (i = 0; i < pLexer->nCount; i++) {
        /* Identifier and keyword spans are borrowed. */
        JSToken *pToken = &pLexer->pTokens[i];
        if (pToken->type == T_REGEXP) xx_js_free(pToken->value.pFlags);
        if (pToken->type == T_STRING || pToken->type == T_REGEXP) xx_js_free(pToken->pText);
    }

    xx_js_free(pLexer->pTokens);
    xx_rt_memset(pLexer, 0, sizeof(*pLexer));
}
