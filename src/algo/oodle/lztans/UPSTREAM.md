# lztans 0.1.1

The upstream README and license texts are unmodified. The public release also includes synthetic test vectors and examples.

The Rust source files have one local change: `entropy::Work` limits the bytes that all coded arrays of a sub-chunk decode to, nested ones included, to 16 times the size of the sub-chunk plus 4,096. Upstream limits each array but not their sum, so ten input bytes could cost a quarter megabyte of work.

- [Source repository at commit 18939f7](https://github.com/patodois/lztans/tree/18939f7b643b6909adf2940f3fa187deb9edbfe2)
- [Published release archive](https://static.crates.io/crates/lztans/lztans-0.1.1.crate)
- SHA-256 `4bad6ebd0a522f78e2889049a78d31ec62cd646a37524215fa00ea548b20bed0`
- License `MIT OR Apache-2.0`
