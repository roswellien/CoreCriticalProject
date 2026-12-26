# mech3ax-gamez.wasm

mech3ax's own `gamez.zbd` reader and writer (`read_gamez` and `write_gamez`, the code `unzbd` and `rezbd` run), and its
`mechlib.zbd` ones (the archive with `read_model`/`write_model`, as `unzbd mw mechlib` and `rezbd mw mechlib`), compiled to
WebAssembly so the edit page (`web/gamez-edit.js`) can take a world's `gamez.zbd` and give one back, in the browser, with
nothing uploaded. `web/mech3ax-gamez.wasm` is served beside the page; `web/gamez-zbd.js` loads it.

- **Source:** the mech3ax fork `https://github.com/telltaleatheist/mech3ax`, branch `free-chain`, commit `5ea564c` ("rezbd mw
  gamez: rebuild the node free chain when packing", 0.7.0-rc3-fix4), on top of mech3ax 0.7.0-rc3 from
  `https://github.com/TerranMechworks/mech3ax`. License: European Union Public Licence 1.2
  (`https://joinup.ec.europa.eu/collection/eupl/eupl-text-eupl-12`), which applies to the .wasm too.
- **License:** the wrapper (`mech3ax-wasm/`) links mech3ax into one work, so it and `web/mech3ax-gamez.wasm` are under the EUPL 1.2; the rest of the page is under this repository's license. mech3ax's license text, copied from the fork at `5ea564c`, is `web/mech3ax-LICENSE.txt`, and goes wherever the .wasm goes.
- **The wrapper:** `mech3ax-wasm/` (a C interface over those two functions, no wasm-bindgen; `alloc`, `gamez_unpack`,
  `gamez_pack`, `mechlib_unpack`, `mechlib_pack`, `out_ptr`/`out_len`, `err_ptr`/`err_len`). `build.sh` copies it into `crates/` of a checkout of the fork, builds
  it for `wasm32-unknown-unknown` (size-optimized, LTO) and copies the result to `web/mech3ax-gamez.wasm` (about 740 KB):

      MECH3AX_SRC=<checkout at 5ea564c or later> RUSTUP_HOME=... CARGO_HOME=... PATH=<cargo bin>:$PATH wasm/build.sh

  It needs the Rust of the fork's `rust-toolchain.toml` with `rustup target add wasm32-unknown-unknown`. The build took
  about half a minute and needed no change to mech3ax.
- **Check:** `test_gamez_zbd.py` (game files, the matching `unzbd` and `rezbd`): for each stock world the wasm's unpack is
  byte for byte what `unzbd` writes, unpack then pack is byte for byte the game's `gamez.zbd`, and each of the four edits made
  on the page's path (unpack, `web/gamez-edit.js`, pack) gives the bytes `rezbd` writes for `edit_gamez.py`'s edit.
