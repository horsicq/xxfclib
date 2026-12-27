//! Entropy-coded byte arrays (section 3 of the format description).

pub(crate) mod huffman;
mod rle;
mod sliced;
mod tans;

use crate::error::{corrupt, Error, Result};
use std::borrow::Cow;

pub(crate) use sliced::read_sliced;

/// Maximum nesting of arrays inside arrays (RLE, concatenated, sliced container).
// SPEC-QUESTION: the spec gives no nesting bound (QUESTIONS.md, item 8).
const MAX_DEPTH: u32 = 24;

/// Largest decoded size any array header can express (2^18 bytes). Used as the
/// call-site limit for an array nested in an RLE body, whose work may be longer
/// than the RLE's own output because fill changes consume work without emitting.
pub(crate) const MAX_ARRAY: usize = 1 << 18;

/// Bytes that the coded arrays of one sub-chunk may still decode to, all nesting
/// levels together. An array can expand its input again on every level, so the
/// limits of the single arrays do not bound the sum.
pub(crate) struct Work(usize);

impl Work {
    /// The arrays of a sub-chunk need a few times its size. The constant leaves
    /// room for RLE work that is longer than its output. It is small because a
    /// file can hold any number of streams that decode to a few bytes.
    pub(crate) fn new(sub_len: usize) -> Self {
        Work(16 * sub_len + 4096)
    }

    fn take(&mut self, size: usize) -> Result<()> {
        match self.0.checked_sub(size) {
            Some(left) => {
                self.0 = left;
                Ok(())
            }
            None => corrupt("arrays expand to too many bytes"),
        }
    }
}

/// Decode one array from the start of `src`. `limit` is the largest decoded size
/// the caller accepts. Returns the bytes and the number of input bytes used.
pub(crate) fn read_array<'a>(
    src: &'a [u8],
    limit: usize,
    depth: u32,
    work: &mut Work,
) -> Result<(Cow<'a, [u8]>, usize)> {
    if depth > MAX_DEPTH {
        return corrupt("arrays nested too deeply");
    }
    let h0 = *src.first().ok_or(Error::Truncated)?;
    let ty = (h0 >> 4) & 7;
    if ty == 0 {
        let (size, off) = if h0 >= 0x80 {
            if src.len() < 2 {
                return Err(Error::Truncated);
            }
            ((usize::from(h0) << 8 | usize::from(src[1])) & 0x0FFF, 2)
        } else {
            if src.len() < 3 {
                return Err(Error::Truncated);
            }
            let v = usize::from(h0) << 16 | usize::from(src[1]) << 8 | usize::from(src[2]);
            if v >> 18 != 0 {
                return corrupt("stored array: size field has high bits");
            }
            (v, 3)
        };
        if size > limit {
            return corrupt("array larger than its limit");
        }
        let body = src.get(off..off + size).ok_or(Error::Truncated)?;
        return Ok((Cow::Borrowed(body), off + size));
    }
    if ty > 5 {
        return corrupt("invalid array type");
    }
    let (body_len, out_len, hdr) = if h0 >= 0x80 {
        if src.len() < 3 {
            return Err(Error::Truncated);
        }
        let b = usize::from(h0) << 16 | usize::from(src[1]) << 8 | usize::from(src[2]);
        let s = b & 0x3FF;
        (s, s + ((b >> 10) & 0x3FF) + 1, 3)
    } else {
        if src.len() < 5 {
            return Err(Error::Truncated);
        }
        let c = usize::from(src[1]) << 24
            | usize::from(src[2]) << 16
            | usize::from(src[3]) << 8
            | usize::from(src[4]);
        let s = c & 0x3FFFF;
        let d = (((usize::from(h0) & 0x0F) << 14) | (c >> 18)) + 1;
        if s >= d {
            return corrupt("array: source size not below decoded size");
        }
        (s, d, 5)
    };
    if out_len > limit {
        return corrupt("array larger than its limit");
    }
    let body = src.get(hdr..hdr + body_len).ok_or(Error::Truncated)?;
    work.take(out_len)?;
    let data = match ty {
        1 => tans::decode(body, out_len)?,
        2 => huffman::decode(body, out_len, false)?,
        3 => rle::decode(body, out_len, depth, work)?,
        4 => huffman::decode(body, out_len, true)?,
        _ => read_concat(body, out_len, depth, work)?,
    };
    Ok((Cow::Owned(data), hdr + body_len))
}

/// Type-5 arrays: a list of concatenated arrays, or a sliced container.
fn read_concat(body: &[u8], out_len: usize, depth: u32, work: &mut Work) -> Result<Vec<u8>> {
    let b = *body.first().ok_or(Error::Truncated)?;
    let n = usize::from(b & 0x7F);
    if n < 2 || body.len() < 6 {
        return corrupt("concatenated array: count or size too small");
    }
    if b & 0x80 == 0 {
        let mut out: Vec<u8> = Vec::with_capacity(out_len);
        let mut pos = 1usize;
        for _ in 0..n {
            let (a, used) = read_array(&body[pos..], out_len - out.len(), depth + 1, work)?;
            out.extend_from_slice(&a);
            pos += used;
        }
        if out.len() != out_len || pos != body.len() {
            return corrupt("concatenated array: size mismatch");
        }
        Ok(out)
    } else {
        let (mut outs, used) = read_sliced(body, 1, out_len, depth, work)?;
        let out = outs.pop().unwrap_or_default();
        if out.len() != out_len || used != body.len() {
            return corrupt("sliced container: size mismatch");
        }
        Ok(out)
    }
}
