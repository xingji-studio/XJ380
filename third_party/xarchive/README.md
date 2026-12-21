# XArchive codec sources

The following files are selected, unmodified sources from the release archives.
The SHA-256 values identify the original release downloads. The matching
notices are in `resources/licenses/xarchive/NOTICE`.

| Directory | Upstream release | SHA-256 |
| --- | --- | --- |
| archive | [libarchive-3.8.11.tar.xz](https://github.com/libarchive/libarchive/releases/download/v3.8.11/libarchive-3.8.11.tar.xz) | `a3dc0872b1b39da34dc18ef1b944f0f11ffd37425d70ae04be679279f1cf43d2` |
| bzip2 | [bzip2-1.0.8.tar.gz](https://sourceware.org/pub/bzip2/bzip2-1.0.8.tar.gz) | `ab5a03176ee106d3f0fa90e381da478ddae405918153cca248e682cd0c4a2269` |
| xz | [xz-5.8.2.tar.xz](https://tukaani.org/xz/xz-5.8.2.tar.xz) | `890966ec3f5d5cc151077879e157c0593500a522f413ac50ba26d22a9a145214` |
| zlib | [zlib-1.3.1.tar.gz](https://zlib.net/fossils/zlib-1.3.1.tar.gz) | `9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23` |
| zstd | [zstd-1.5.7.tar.gz](https://github.com/facebook/zstd/releases/download/v1.5.7/zstd-1.5.7.tar.gz) | `eb33e51f49a15e023950cd7825ca74a4a2b43db8354825ac24fc1b7ee09e6fa3` |

`archive` comes from libarchive's library directory. `xz` contains liblzma
and selected common headers in `port`. `zstd` comes from the library's
common, compress and decompress directories. The other two libraries use
sources from their distribution roots. See `tools/xarchive_codecs.py` for
build flags and the Mbed TLS file list. No command-line tools are built.

Keep upstream trees unmodified. Changes for XAPI, 7z encryption, RAR5 data
verification and gzip trailer validation live in `user/xarchive/port`.
The build applies patches to temporary copies. Review individual licenses
and regenerate the installed notice when updating the imported subset.
