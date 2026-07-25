# Submodule patches

These patches fix build breaks in vendored submodules against toolchains
newer than what was available when the submodule commit was pinned. They are
**not** applied automatically; the submodule pin itself is never bumped, so
after any fresh checkout/reset of `dependencies/submodules/piranha` the patch
must be re-applied by hand before building with `-DPIRANHA_ENABLED=ON` on a
machine with a modern Boost.

## piranha-boost-modern.patch

Why: the pinned `piranha` commit calls the deprecated
`boost::filesystem::path::is_complete()`, which Boost documented as a pure
synonym for `is_absolute()` and removed outright in Boost 1.71 (2019).
Homebrew (and most current package managers) only ship post-1.71 Boost, so
building `piranha` against them fails with "no member named 'is_complete'".

How to apply, from the repo root:
```bash
git -C dependencies/submodules/piranha apply ../../patches/piranha-boost-modern.patch
```

This only matters when building against modern Boost (≥1.71); it is a no-op
requirement on Windows too, if/when Windows builds also move to a Boost
≥1.71. Older Boost still has `is_complete()`, so the patch is unnecessary
there (and `git apply` would simply have nothing useful to do since the
unpatched code already compiles).
