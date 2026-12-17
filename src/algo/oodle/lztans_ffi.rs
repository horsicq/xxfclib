// Copyright (c) 2026 hors<horsicq@gmail.com>
// SPDX-License-Identifier: MIT

use std::panic::{catch_unwind, AssertUnwindSafe};
use std::slice::{from_raw_parts, from_raw_parts_mut};

#[no_mangle]
pub extern "C" fn xx_oodle_decode_exact(
    input: *const u8,
    input_size: usize,
    output: *mut u8,
    output_size: usize,
) -> i32 {
    if input_size == 0 || output_size == 0 {
        return (input_size == 0 && output_size == 0) as i32;
    }
    if input.is_null() || output.is_null() ||
        input_size > isize::MAX as usize || output_size > isize::MAX as usize
    {
        return 0;
    }
    let first = input as usize;
    let second = output as usize;
    let (Some(first_end), Some(second_end)) =
        (first.checked_add(input_size), second.checked_add(output_size))
    else {
        return 0;
    };
    if first < second_end && second < first_end {
        return 0;
    }
    match catch_unwind(AssertUnwindSafe(|| {
        // The C caller supplies distinct initialized readable and writable
        // allocations for the entire call. Lengths and overlap are checked above.
        let src = unsafe { from_raw_parts(input, input_size) };
        let dst = unsafe { from_raw_parts_mut(output, output_size) };
        lztans::decode(src, dst) == Ok(input_size)
    })) {
        Ok(true) => 1,
        _ => 0,
    }
}
