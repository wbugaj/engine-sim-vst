# Submodule patches

These patches fix build breaks in vendored submodules against toolchains
newer than what was available when the submodule commit was pinned. The
submodule pin itself is never bumped, so after any fresh checkout/reset of
`dependencies/submodules/piranha` the patch would need to be re-applied
before building with `-DPIRANHA_ENABLED=ON` on a machine with a modern
Boost — but `dependencies/submodules/CMakeLists.txt` applies it
**automatically** at CMake configure time, including after any `git
submodule update` that resets the submodule's working tree, so in the
normal case you do not need to do anything by hand.

## piranha-boost-modern.patch

Why: the pinned `piranha` commit calls the deprecated
`boost::filesystem::path::is_complete()`, which Boost documented as a pure
synonym for `is_absolute()` and removed outright in Boost 1.71 (2019).
Homebrew (and most current package managers) only ship post-1.71 Boost, so
building `piranha` against them fails with "no member named 'is_complete'".
This isn't macOS-specific: the project's Windows CI
(`.github/workflows/cmake.yml`) already pins `BOOST_VERSION: 1.78.0`, so the
patch applies — and is needed — on Windows too.

Applied automatically: `dependencies/submodules/CMakeLists.txt` checks
whether the patch is already applied (`git apply --reverse --check`) and, if
not, applies it before `add_subdirectory(piranha)`. This is a harmless
no-op on Boost < 1.71, since `is_absolute()` exists in every
Boost.Filesystem v3, so the patched code compiles identically to the
unpatched code there.

Manual fallback: if `git` isn't found on `PATH`, CMake configure emits a
warning instead of failing, and you need to apply the patch by hand from the
repo root before building with `-DPIRANHA_ENABLED=ON`:
```bash
git -C dependencies/submodules/piranha apply ../../patches/piranha-boost-modern.patch
```
