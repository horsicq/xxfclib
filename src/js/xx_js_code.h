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

/* xx_js_code.h - executable code of one function or program.
 *
 * The code addresses its operands directly: temporaries, the entries of the
 * activation's scope record, constants and `this`. Temporaries follow a stack
 * discipline that is known at compile time, so an instruction names them by
 * index and every point of the code has one height: everything below it is
 * initialised and owned, everything above is free.
 *
 * d is the height left once the instruction has consumed its temporaries. The
 * results go to T[d]..., and when it throws, exactly T[0..d) is released. */

#ifndef XX_JS_CODE_H
#define XX_JS_CODE_H

#include "xx_js_ast.h"
#include "xxfclib/buf/xx_buf.h"

/* Operand modes. JM_REL: a temporary the instruction consumes. */
#define JM_T 0u
#define JM_L 1u /* scope record entry */
#define JM_K 2u /* constant (never a reference) */
#define JM_THIS 3u
#define JM_MASK 3u
#define JM_REL 4u

#define JI_A 0x01u   /* a is an operand, mode ma */
#define JI_B 0x02u   /* b is an operand, mode mb */
#define JI_C 0x04u   /* c is an operand, mode x >> 4 */
#define JI_J 0x08u   /* c is a jump target */
#define JI_N 0x10u   /* n names a node */
#define JI_KEEP 0x20u /* pushes one more result when x & 1 */
#define JI_END 0x40u /* control never reaches the next instruction */
#define JI_NB 0x80u  /* pops b temporaries more */

/* name, flags, implicit pops, pushes */
#define JS_CODE_OPS(X)                                                                                   \
    X(LOAD, JI_A, 0, 1)            /* d = A */                                                           \
    X(STR, JI_N, 0, 1)             /* d = string literal */                                              \
    X(GETVAR, JI_N, 0, 1)          /* d = binding found by name */                                       \
    X(GETMEM, JI_A | JI_N, 0, 1)   /* d = A.name */                                                      \
    X(GETIDX, JI_A | JI_B, 0, 1)   /* d = A[B] */                                                        \
    X(BIN, JI_A | JI_B, 0, 1)      /* d = A <x> B */                                                     \
    X(ADD, JI_A | JI_B, 0, 1)                                                                            \
    X(SUB, JI_A | JI_B, 0, 1)                                                                            \
    X(MUL, JI_A | JI_B, 0, 1)                                                                            \
    X(AND, JI_A | JI_B, 0, 1)                                                                            \
    X(OR, JI_A | JI_B, 0, 1)                                                                             \
    X(XOR, JI_A | JI_B, 0, 1)                                                                            \
    X(SHL, JI_A | JI_B, 0, 1)                                                                            \
    X(SHR, JI_A | JI_B, 0, 1)                                                                            \
    X(USHR, JI_A | JI_B, 0, 1)                                                                           \
    X(NOT, JI_A, 0, 1)                                                                                   \
    X(UNARY, JI_A, 0, 1)           /* d = <x> A */                                                       \
    X(JMP, JI_J | JI_END, 0, 0)                                                                          \
    X(JT, JI_A | JI_J, 0, 0)                                                                             \
    X(JF, JI_A | JI_J, 0, 0)                                                                             \
    X(JTK, JI_A | JI_J, 0, 0)      /* A true: d = A and jump; else drop A */                             \
    X(JFK, JI_A | JI_J, 0, 0)                                                                            \
    X(JLT, JI_A | JI_B | JI_J, 0, 0) /* jump when (A < B) == x */                                        \
    X(JGT, JI_A | JI_B | JI_J, 0, 0)                                                                     \
    X(JLE, JI_A | JI_B | JI_J, 0, 0)                                                                     \
    X(JGE, JI_A | JI_B | JI_J, 0, 0)                                                                     \
    X(JEQ, JI_A | JI_B | JI_J, 0, 0)                                                                     \
    X(JNE, JI_A | JI_B | JI_J, 0, 0)                                                                     \
    X(JSEQ, JI_A | JI_B | JI_J, 0, 0)                                                                    \
    X(JSNE, JI_A | JI_B | JI_J, 0, 0)                                                                    \
    X(METHOD, JI_A | JI_N, 0, 2)   /* d = A, d+1 = its method; n = the call */                           \
    X(METHODV, JI_N, 0, 2)         /* same, the receiver is a binding found by name */                   \
    X(METHODI, JI_N, 2, 2)         /* receiver and key are on top */                                     \
    X(FNVAR, JI_N, 0, 2)           /* d = undefined, d+1 = function found by name */                     \
    X(FNVAL, JI_A | JI_N, 0, 2)    /* d = undefined, d+1 = A */                                          \
    X(CALL, JI_KEEP | JI_NB, 2, 0) /* receiver, function, b arguments */                                 \
    X(CALLCAT, JI_N, 3, 1)         /* x = x.concat(argument); n = the assignment */                      \
    X(NEW, JI_NB, 1, 1)            /* constructor, b arguments */                                        \
    X(ARRAY, JI_N, 0, 1)                                                                                 \
    X(ELEM, JI_A, 0, 0)            /* T[d-1][b] = A */                                                   \
    X(ARREND, 0, 0, 0)             /* T[d-1].length = b */                                               \
    X(OBJECT, 0, 0, 1)                                                                                   \
    X(PROP, JI_A | JI_N, 0, 0)     /* T[d-1].name = A */                                                 \
    X(STL, JI_A | JI_B, 0, 0)      /* local B = A */                                                     \
    X(STV, JI_A | JI_N | JI_KEEP, 0, 0)                                                                  \
    X(SETMEM, JI_A | JI_B | JI_N | JI_KEEP, 0, 0)  /* A.name = B */                                      \
    X(SETIDX, JI_A | JI_B | JI_C | JI_KEEP, 0, 0)  /* A[B] = C */                                        \
    X(OPL, JI_A | JI_B, 0, 0)      /* local B <x>= A */                                                  \
    X(OPL2, JI_A | JI_B, 1, 0)     /* same; the value read earlier is on top */                          \
    X(OPREF, JI_N, 0, 1)           /* compound assignment to a target held on top; see js_ref_pops */    \
    X(INCL, JI_B | JI_KEEP, 0, 0)  /* local B +-= 1; x: 1 keep, 2 decrement, 4 prefix */                 \
    X(UPDVAR, JI_N | JI_KEEP, 0, 0)                                                                      \
    X(UPDREF, JI_A | JI_B | JI_N | JI_KEEP, 0, 0)  /* A[B] or A.name (B unused) */                       \
    X(CASE, JI_A | JI_J, 0, 0)     /* T[d-1] === A: drop T[d-1] and jump */                              \
    X(DROP, JI_NB, 0, 0)                                                                                 \
    X(FORIN, JI_A, 0, 4)           /* object, keys, index, count */                                      \
    X(FORNEXT, JI_J, 0, 1)         /* d = next key, or jump */                                           \
    X(KEYMEM, JI_A | JI_B | JI_N, 0, 0)     /* B.name = key A */                                         \
    X(KEYIDX, JI_A | JI_B | JI_C, 0, 0)     /* B[C] = key A */                                           \
    X(RET, JI_A | JI_END, 0, 0)                                                                          \
    X(RETU, JI_END, 0, 0)                                                                                \
    X(THROW, JI_A | JI_END, 0, 0)                                                                        \
    X(TRY, JI_N, 0, 0)             /* a = catch, b = finally (0: none), c = continuation */              \
    X(ENDTRY, JI_END, 0, 0)        /* end of a protected, catch or finally range */                      \
    X(LEAVE, JI_END, 0, 0)         /* leave the innermost range and go on at c */                        \
    X(VAR, JI_N, 0, 0)             /* var without a value */                                             \
    X(EVAL, JI_N, 0, 1)            /* d = tree evaluation of the rare node kinds */

typedef enum {
#define X(name, flags, pops, pushes) JC_##name,
    JS_CODE_OPS(X)
#undef X
    JC_COUNT
} JSCodeOp;

typedef struct {
    uint8_t op;
    uint8_t x;
    uint8_t ma;
    uint8_t mb;
    uint16_t d;
    uint16_t depth; /* nesting the tree evaluator has here, relative to the entry */
    uint32_t a;     /* an operand index; a byte offset once linked */
    uint32_t b;
    int32_t c;
    uint32_t n;
} JSIns;

struct JSCode {
    struct JSCode *pNext; /* owner's list */
    JSIns *pIns;
    JSVal *pConst;
    JSNode **ppNodes;
    uint32_t nIns;
    uint32_t nConst;
    uint32_t nNodes;
    uint32_t nTemps;
    uint32_t nMaxDepth;
    uint32_t nLocals; /* scope record entries addressed; 0 = none */
    uint8_t bBlock;   /* the tables follow in the same allocation */
};

/* Keeps what follows a JSCode aligned for a JSVal. */
typedef union {
    JSCode code;
    JSVal value;
} JSCodeBlock;

/* The nodes of a file in the order they are stored: the root, then pNodes. */
typedef struct {
    JSNode *pRoot;
    JSNode *pNodes;
    uint32_t nCount, nCapacity;
} JSCodeNodes;

static inline JSNode *js_code_node(const JSCodeNodes *pList, uint32_t n)
{
    return n ? &pList->pNodes[n - 1] : pList->pRoot;
}

/* Numbers of a file: seven bits a byte, the lowest first, since nearly all are
 * small; signed ones and differences with the sign in the lowest bit. */
typedef struct {
    const uint8_t *p;
    size_t nLeft;
    int bBad; /* sticky; everything read from then on is 0 */
} JSCodeReader;

static inline uint32_t js_code_zigzag(uint32_t n)
{
    return (n << 1) ^ (0u - (n >> 31));
}

static inline uint32_t js_code_unzigzag(uint32_t n)
{
    return (n >> 1) ^ (0u - (n & 1u));
}

static inline uint32_t js_code_get_byte(JSCodeReader *r)
{
    if (!r->nLeft) {
        r->bBad = 1;
        return 0;
    }
    r->nLeft--;
    return *r->p++;
}

static inline uint32_t js_code_get_u32(JSCodeReader *r)
{
    uint32_t c = js_code_get_byte(r), n = c & 0x7Fu;
    unsigned nShift = 7;
    while (c & 0x80u) {
        if (nShift > 28) {
            r->bBad = 1;
            return 0;
        }
        c = js_code_get_byte(r);
        n |= (c & 0x7Fu) << nShift;
        nShift += 7;
    }
    return n;
}

void js_code_put_u32(xx_buf_t *pBuf, uint32_t n);
/* A number constant or literal: a whole number as such, else a double. */
#define JS_CODE_NUM_INT 1u
#define JS_CODE_NUM_DOUBLE 2u
unsigned js_code_num_kind(double n);
void js_code_put_num(xx_buf_t *pBuf, unsigned nKind, double n);
double js_code_get_num(JSCodeReader *r, unsigned nKind);


extern const uint8_t js_code_flags[JC_COUNT];
extern const uint8_t js_code_pops[JC_COUNT];
extern const uint8_t js_code_pushes[JC_COUNT];

/* Temporaries that hold a compound assignment's target, current value and
 * operand: name 2, member 3, element 4. 0: not such an assignment. */
uint32_t js_ref_pops(const JSNode *pAssign);

/* The code of an N_FUNCTION or N_PROGRAM, made on first use; programs are
 * shared between threads. NULL: only the tree evaluator can run it. */
const JSCode *js_code_get(JSNode *pNode);
void js_code_free(JSCode *pCode);
/* Attaches the list a source program frees with its blocks. */
void js_code_own(JSNode *pRoot, JSCode *pCode);

void js_code_write_program(xx_buf_t *pBuf, JSNode *pProgram);
int js_code_read_program(JSNode *pProgram, const JSCodeNodes *pNodes, JSCodeReader *r);

#endif /* XX_JS_CODE_H */
