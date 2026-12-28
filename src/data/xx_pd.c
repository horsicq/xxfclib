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
 * @file xx_pd.c
 * @brief Progress, cancellation, and error reporting implementation.
 */

#include "xxfclib/data/xx_pd.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/strings/xx_string.h"
#include "../global/xx_tls.h"

#if defined(_MSC_VER)
#include <intrin.h>
#elif !defined(__GNUC__) && !defined(__clang__)
#include <stdatomic.h>
static atomic_flag pd_stop_lock = ATOMIC_FLAG_INIT;
#endif

/* Keep the public struct's layout while synchronizing its one shared field.
 * Progress records and errors remain owned by the operation's worker. */
static bool pd_stop_load(const xx_pd_struct *pd)
{
#if defined(_MSC_VER)
    return _InterlockedCompareExchange8((volatile char *)&pd->is_stop, 0, 0) != 0;
#elif defined(__GNUC__) || defined(__clang__)
    return __atomic_load_n(&pd->is_stop, __ATOMIC_ACQUIRE);
#else
    bool stopped;
    while (atomic_flag_test_and_set_explicit(&pd_stop_lock, memory_order_acquire)) {
    }
    stopped = pd->is_stop;
    atomic_flag_clear_explicit(&pd_stop_lock, memory_order_release);
    return stopped;
#endif
}

static void pd_stop_store(xx_pd_struct *pd)
{
#if defined(_MSC_VER)
    _InterlockedExchange8((volatile char *)&pd->is_stop, 1);
#elif defined(__GNUC__) || defined(__clang__)
    __atomic_store_n(&pd->is_stop, true, __ATOMIC_RELEASE);
#else
    while (atomic_flag_test_and_set_explicit(&pd_stop_lock, memory_order_acquire)) {
    }
    pd->is_stop = true;
    atomic_flag_clear_explicit(&pd_stop_lock, memory_order_release);
#endif
}

/* The observer is per thread. It lives in a small block reached through a
 * thread slot rather than in thread-local variables (see xx_tls.h); the
 * block exists only while an observer is set. */
typedef struct pd_observer_state {
    xx_pd_observer observer;
    bool active;
} pd_observer_state;

static xx_tls_key pd_observer_key;

static void pd_observer_release(pd_observer_state *state)
{
    xx_tls_set(&pd_observer_key, NULL);
    xx_mem_free(state);
}

xx_pd_observer xx_pd_set_observer(const xx_pd_struct *pd, xx_pd_observer_fn callback, void *user_data)
{
    pd_observer_state *state = (pd_observer_state *)xx_tls_get(&pd_observer_key);
    xx_pd_observer previous;

    xx_mem_zero(&previous, sizeof(previous));
    if (state) previous = state->observer;

    if (pd && callback) {
        if (!state) {
            state = (pd_observer_state *)xx_mem_calloc(1U, sizeof(*state));
            if (!state || !xx_tls_set(&pd_observer_key, state)) {
                xx_mem_free(state);
                return previous;
            }
        }
        state->observer.progress = pd;
        state->observer.callback = callback;
        state->observer.user_data = user_data;
    } else if (state) {
        if (state->active) {
            /* Cleared from inside the callback: poll_observer frees it. */
            xx_mem_zero(&state->observer, sizeof(state->observer));
        } else {
            pd_observer_release(state);
        }
    }
    return previous;
}

static bool poll_observer(const xx_pd_struct *pd)
{
    pd_observer_state *state = (pd_observer_state *)xx_tls_get(&pd_observer_key);
    bool stopped;
    if (!pd || !state || pd != state->observer.progress || !state->observer.callback || state->active) return false;
    state->active = true;
    stopped = state->observer.callback(pd, state->observer.user_data);
    state->active = false;
    if (!state->observer.callback) pd_observer_release(state);
    return stopped;
}

static void notify_observer(xx_pd_struct *pd)
{
    if (poll_observer(pd)) pd_stop_store(pd);
}

xx_pd_struct xx_pd_init(void)
{
    xx_pd_struct pd;
    xx_mem_zero(&pd, sizeof(pd));
    return pd;
}

int xx_pd_enter_level(xx_pd_struct *pd, uint64_t total, const char *status)
{
    if (!pd) {
        return -1;
    }

    for (int i = 0; i < XX_PD_LEVELS; ++i) {
        if (!pd->records[i].is_busy) {
            pd->records[i].is_busy = true;
            pd->records[i].current = 0;
            pd->records[i].total = total;
            pd->records[i].status[0] = '\0';

            if (status) {
                size_t len = xx_str_len(status);
                size_t max_copy = sizeof(pd->records[i].status) - 1;
                if (len > max_copy) {
                    len = max_copy;
                }
                if (len > 0) {
                    xx_mem_copy(pd->records[i].status, status, len);
                }
                pd->records[i].status[len] = '\0';
            }
            notify_observer(pd);
            return i;
        }
    }

    return -1;
}

void xx_pd_set_current(xx_pd_struct *pd, int level, uint64_t current)
{
    if (!pd || level < 0 || level >= XX_PD_LEVELS) {
        return;
    }
    pd->records[level].current = current;
    notify_observer(pd);
}

void xx_pd_increment_current(xx_pd_struct *pd, int level, uint64_t delta)
{
    if (!pd || level < 0 || level >= XX_PD_LEVELS) {
        return;
    }
    pd->records[level].current += delta;
    notify_observer(pd);
}

void xx_pd_leave_level(xx_pd_struct *pd, int level)
{
    if (!pd || level < 0 || level >= XX_PD_LEVELS) {
        return;
    }
    pd->records[level].is_busy = false;
    pd->records[level].current = 0;
    pd->records[level].total = 0;
    pd->records[level].status[0] = '\0';
    notify_observer(pd);
}

void xx_pd_stop(xx_pd_struct *pd)
{
    if (pd) {
        pd_stop_store(pd);
        notify_observer(pd);
    }
}

bool xx_pd_is_stopped(const xx_pd_struct *pd)
{
    return pd ? pd_stop_load(pd) || poll_observer(pd) : false;
}

void xx_pd_set_error(xx_pd_struct *pd, int error_code, const char *error_str)
{
    if (!pd) {
        return;
    }
    pd->last_error = error_code;
    pd->error_string[0] = '\0';

    if (error_str) {
        size_t len = xx_str_len(error_str);
        size_t max_copy = sizeof(pd->error_string) - 1;
        if (len > max_copy) {
            len = max_copy;
            /* The first excluded byte identifies a split UTF-8 character.
             * Keep the complete prefix before its leading byte. */
            while (len > 0 && ((unsigned char)error_str[len] & 0xC0u) == 0x80u) {
                --len;
            }
        }
        if (len > 0) {
            xx_mem_copy(pd->error_string, error_str, len);
        }
        pd->error_string[len] = '\0';
    }
    notify_observer(pd);
}

void xx_pd_clear_error(xx_pd_struct *pd)
{
    if (!pd) {
        return;
    }
    pd->last_error = 0;
    pd->error_string[0] = '\0';
    notify_observer(pd);
}
