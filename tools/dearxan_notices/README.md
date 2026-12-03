# dearxan third-party notices

These scripts make `third_party/dearxan/THIRD-PARTY.txt`, which the Remastered zip ships as `dearxan-THIRD-PARTY.txt`
(`package_release_dsr.bat`). dearxan's release library (`dearxan.lib`, fetched by `tools/fetch_dearxan.ps1`) is a Rust
static library. Besides dearxan's own code, it holds the compiled code of the crates dearxan uses and of the Rust
standard library, and their licences ask for their notices to go with the binary. Rerun the scripts whenever
`fetch_dearxan.ps1` moves to a new dearxan release.

They need Python 3.11, git and network access. No Rust toolchain is needed. They download from github.com,
static.crates.io and raw.githubusercontent.com.

## A fresh, empty folder outside the repository

All downloads go into a work folder that you create new and empty, outside the repository (for example under
`%TEMP%`). Delete it when you are done. Downloaded files are untrusted data, so the scripts treat them that way:

- Every crate is checked against the checksum in `Cargo.lock` before anything is taken from it.
- From each crate, only `Cargo.toml` and the licence files are written, as plain files.
- Nothing downloaded is ever built or run.

Run the scripts by their path in this folder, with `py -3.11 -I`, from the work folder.

Below, `<work>` is the work folder and `<tools>` is this folder (`<repo>\tools\dearxan_notices`).

## Steps

0. Update `notices.toml` for the new release:
   - `[dearxan]`: `version`, `tag`, `commit` and `copyright`. Keep `features` as dearxan's release workflow builds
     the library (`-F ffi`).
   - `[rust]`: fill it in after step 5, from what the library says about its compiler.
1. In `<work>`, clone the tag, then list the candidate crates. This is an upper bound: `Cargo.lock` covers every
   feature, target and dev-dependency of dearxan's workspace.

   ```
   git clone --depth 1 --branch <tag> https://github.com/tremwil/dearxan.git dearxan
   py -3.11 -I <tools>\lock_closure.py dearxan\Cargo.lock dearxan\Cargo.toml > candidates.txt
   ```

2. Fetch the candidates' manifests and licence files:

   ```
   py -3.11 -I <tools>\fetch_crates.py dearxan\Cargo.lock crates --list candidates.txt
   ```

3. Resolve what the release library holds. The script targets x86_64-pc-windows-msvc with `notices.toml`'s
   features plus dearxan's defaults. It leaves out procedural macros and build dependencies, because they run in
   the compiler.

   ```
   py -3.11 -I <tools>\resolve.py <tools>\notices.toml dearxan\Cargo.lock dearxan\Cargo.toml crates resolved.json
   ```

4. Fetch the Rust repository's licence files at the compiler's commit (step 5 prints it). Also fetch the licence of
   any crate that ships none (an `[override]` with `raw` in `notices.toml`). `src/version` gives the Rust version,
   and `library/Cargo.lock` gives compiler_builtins' version and the standard library's crates.io crates. Then fetch
   those crates, checked against that lock:

   ```
   py -3.11 -I <tools>\fetch_raw.py raw rust-lang/rust/<commit>/src/version rust-lang/rust/<commit>/COPYRIGHT ^
       rust-lang/rust/<commit>/LICENSE-MIT rust-lang/rust/<commit>/library/compiler-builtins/LICENSE.txt ^
       rust-lang/rust/<commit>/library/compiler-builtins/libm/LICENSE.txt rust-lang/rust/<commit>/library/Cargo.lock ^
       rust-lang/rust/<commit>/library/std/Cargo.toml icedland/iced/v1.22.0/LICENSE.txt
   py -3.11 -I <tools>\fetch_crates.py raw\rust-lang__rust__<commit>__library__Cargo.lock crates "cfg-if 1.0.4" ^
       "hashbrown 0.17.1" "rustc-demangle 0.1.28"
   ```

5. Check the result against the library itself:

   ```
   py -3.11 -I <tools>\lib_crates.py <repo>\build\third_party\dearxan-<version>\dearxan.lib
   ```

   - The library must name every crate that appears in its source paths or symbol names. Each one must be in
     `resolved.json` or in `notices.toml`'s `std_crates`. The standard library's own crates (core, alloc, std,
     compiler_builtins and the rest) are covered by the notice for the Rust standard library.
   - A crate in the list that the library never names may still be compiled in, through inlined generic code or
     macros. It stays in the list.
   - Put the compiler commit, `std_crates` (the `/rust/deps/` lines) and compiler_builtins' version into `[rust]`.
6. Write the file and compare it with the one in the repository:

   ```
   py -3.11 -I <tools>\make_notices.py <tools>\notices.toml dearxan\Cargo.toml resolved.json crates raw THIRD-PARTY.txt
   ```

   - Each crate gets a notice as follows:
     - offered under a choice that includes MIT: used under MIT, with its LICENSE-MIT;
     - under one licence: its one licence file;
     - shipping no licence file: it needs an `[override]` (`mit_copyright` for MIT text under the copyright line its
       source carries, or `raw` for a licence file fetched in step 4). The script stops and names the crate.
   - A licence that is not a choice including MIT (`atomic-wait` is BSD-2-Clause) is used as published. The script
     stops on a combined licence (`AND`) so that you write that notice by hand.

Copy `THIRD-PARTY.txt` to `third_party/dearxan/THIRD-PARTY.txt`. If the kinds of licence change, update dearxan's
entry in `NOTICE.md`. Commit the file and `notices.toml` together.
