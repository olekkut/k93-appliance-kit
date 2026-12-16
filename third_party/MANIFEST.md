# K93ApplianceKit Third-Party Library Manifest

All vendored libraries under `third_party/` are pure C99, permissively licensed (MIT), require zero external build generators (no `cmake`, `autoconf`, `perl`, or `libtool` at build time), and are verified to compile cleanly for both Linux x86_64 (`clang` and `gcc` `-std=c99`) and `armv7-apple-ios8.0` (`build/libK93ThirdParty.a`).

## Vendored Libraries Summary

| Library | Version / Tag | License | Upstream Source | Upstream Archive SHA-256 |
| --- | --- | --- | --- | --- |
| `miniz` | `3.0.0` | MIT | `https://github.com/richgel999/miniz` (synced from local `K93Reader` verified copy; LICENSE from tag `3.0.0`) | N/A (amalgamation copied from verified local `miniz` 3.0.0) |
| `yyjson` | `0.13.0` | MIT | `https://github.com/ibireme/yyjson/archive/refs/tags/0.13.0.tar.gz` | `34e0f62a2bc11ab20d601e8ca1cc2b2079503aa45119a19133d89d19b94a0fae` |
| `md4c` | `v0.6.0` | MIT | `https://github.com/mity/md4c/archive/refs/tags/v0.6.0.tar.gz` | `4d151298125a81da3b2efa2e0eed8bdb7a9318569804e4fa4d7a2375ab83ef70` |
| `libvterm` | `0.3.3` | MIT | `https://www.leonerd.org.uk/code/libvterm/libvterm-0.3.3.tar.gz` | `09156f43dd2128bd347cbeebe50d9a571d32c64e0cf18d211197946aff7226e0` |

## Pre-Generated Tables (`libvterm`)

The official `libvterm-0.3.3.tar.gz` release tarball ships pre-generated C include tables (`src/fullwidth.inc`, `src/encoding/DECdrawing.inc`, and `src/encoding/uk.inc`). They are vendored verbatim so `libvterm` compiles directly with `clang -std=c99 -Ithird_party/libvterm/include -Ithird_party/libvterm/src` without invoking `perl` or `libtool`.

## Per-File SHA-256 Inventory

```text
07f78f27bc043e3791ede1fb61891400f06fd64c5c7cf38a92a02712fb18fe6b  libvterm/include/vterm.h
2a8a667b8f820d9c824b79e7bc4add4acab79b9712fd5b162715f59e11e15fc6  libvterm/include/vterm_keycodes.h
66c627cf44f0c59daf81ba442e62e9b3d3cd1091a41e116de5ea9058a57bbba7  libvterm/LICENSE
f5a91b627ee06c3c3cd8ba0abef7258e889d0ed6a484728a0dc51c7e99a7cf99  libvterm/src/encoding.c
d8c25047d5f4b6cea81904fb9efb640307298dbe945d1b71623fcb741a6449ee  libvterm/src/encoding/DECdrawing.inc
9dad74b7ced668b4ed495791c59d3006d858593e4b5fe5e01cb5bfa7a5e24ebb  libvterm/src/encoding/uk.inc
41c4b4a0722cd8d269e66225c04e922454039405903fefb2c8b07c9de0cf57f1  libvterm/src/fullwidth.inc
3d0f3ac0c46af4d9463dedf8fd28dfad07dd11a851f22f60cba5ea70a6133cde  libvterm/src/keyboard.c
2824a884d4ac64ee147febe8c4a470679351d0c040c0171d7ac8f4f4165b0f7e  libvterm/src/mouse.c
237220e912ab95795f78c013d6734b88080b00595010dab87d11980c24d025af  libvterm/src/parser.c
f97dde69a6e7e7f9c3a6fdb7575e965ef9a17077bf196609759f9f181982ca2b  libvterm/src/pen.c
8ac51df5e5c7e092b5c3feedc930a5238327f204da50febd3ae635788ba1de06  libvterm/src/rect.h
d37cc2977595c9766dd85d20ce86e3a7838271a7df9c28f9ff1ac4a8ff1bb59a  libvterm/src/screen.c
8f6504f091a91194fa4e972a142d586fb96bd8e7a15b6d26747323f1fe48ff38  libvterm/src/state.c
a3905a313d8825aa95b4e26a8cb72a06c5c88a80c665cdf093ebaa8b874d7026  libvterm/src/unicode.c
2a1c6ffd176d2750e077debbd8bc43f9d7b8bd451eb37b7bbe7e7b60ed29a974  libvterm/src/utf8.h
f8620e99da940d9c49c8d58dccd161aeaad45c5c6c3950f5289e6e4f77be85ac  libvterm/src/vterm.c
d283425a4bc343d351f858dfd32840320f25701fbbca06eb44d0d2040bf6e7e9  libvterm/src/vterm_internal.h
e547c9a66c120b19f9838a1f7c2f51137f5c71ba27b70c3611b673f2cdb4e02e  md4c/LICENSE
b9102e0ddfdfd494fdda903f79c554ffaab7e87b4eeb85b4c113057dee3e0728  md4c/md4c.c
d0c14762f1eac3cd9d1c08c3a287b61d93ee2382e5a22ee48f5a6f3ad2c2349d  md4c/md4c.h
6f20fa7672b00e2e975c291df737cf227addf3ad32e36fef3fe0f416e4664d3d  miniz/LICENSE
0fcdc9888cb3a29ca8f176bac087e5fe6c7258a6ab06b1c271c1e109a11d3740  miniz/miniz.c
295d1a0041aea09609598c0f1f35c1977ca05ad662acbadcfdaac44c140af37b  miniz/miniz.h
45e384d3d52c73cba3a64d6e6c25d47cd738cd8a55c30629e3201046eda62947  yyjson/LICENSE
d2d58ef0a3b2267862dc363832c4f3185fd375aea933d5d3419d1a940d6ece2e  yyjson/yyjson.c
ef803cda5c06b8962face6dfa39c3284b3bcf3e73f4d7317664690cc779679ca  yyjson/yyjson.h
```

## External Prebuilt Sysroot Library (Not Vendored in Git)

- **Mbed TLS 3.6.8** (`Apache-2.0 OR GPL-2.0-or-later`): prebuilt static `armv7-apple-ios8.0` libraries (`libmbedtls.a`, `libmbedx509.a`, `libmbedcrypto.a`) located at `$(HOME)/k93a-private/tools/ios-libs/mbedtls` (verified by `sysroot/scripts/verify_sysroot.sh`).
