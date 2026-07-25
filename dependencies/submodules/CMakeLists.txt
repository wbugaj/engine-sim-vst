if (BUILD_APP)
    add_subdirectory(delta-studio)

    set_property(TARGET delta-basic PROPERTY FOLDER "delta")
    set_property(TARGET delta-basic-demo PROPERTY FOLDER "delta")
    set_property(TARGET delta-core PROPERTY FOLDER "delta")
    set_property(TARGET delta-physics PROPERTY FOLDER "delta")
endif (BUILD_APP)

add_subdirectory(simple-2d-constraint-solver)

set_property(TARGET simple-2d-constraint-solver PROPERTY FOLDER "scs")
set_property(TARGET simple-2d-constraint-solver-test PROPERTY FOLDER "scs")

if (NOT MSVC)
    # simple-2d-constraint-solver (vendored submodule, pinned commit) uses
    # the MSVC __forceinline extension in its own headers without a
    # portability guard. Force-include the shared portability shim ahead of
    # the submodule's translation units so __forceinline resolves to a
    # forced-inline hint identical in effect on non-MSVC compilers, without
    # editing the pinned submodule's vendored sources.
    #
    # Separately, include/sparse_matrix.h only forward-declares
    # atg_scs::Matrix but calls full Matrix members in in-class template
    # method bodies; every consumer except src/sparse_matrix.cpp itself
    # happens to include matrix.h before sparse_matrix.h, so this only
    # surfaces there. Force-including matrix.h keeps that already-working
    # convention true for every submodule translation unit instead of
    # patching the vendored .cpp's include order.
    target_compile_options(simple-2d-constraint-solver PRIVATE
        "SHELL:-include ${CMAKE_SOURCE_DIR}/include/portability.h"
        "SHELL:-include ${CMAKE_CURRENT_SOURCE_DIR}/simple-2d-constraint-solver/include/matrix.h")
endif ()

add_subdirectory(csv-io)

set_property(TARGET csv-io PROPERTY FOLDER "csv-io")
set_property(TARGET csv-io-main PROPERTY FOLDER "csv-io")
set_property(TARGET csv-io-test PROPERTY FOLDER "csv-io")

if (DTV)
    add_subdirectory(direct-to-video)

    set_property(TARGET direct-to-video PROPERTY FOLDER "dtv")
    set_property(TARGET direct-to-video PROPERTY FOLDER "dtv")
endif (DTV)

if (PIRANHA_ENABLED)
    add_subdirectory(piranha)

    set_property(TARGET piranha PROPERTY FOLDER "piranha")
    set_property(TARGET piranha_test PROPERTY FOLDER "piranha")
    set_property(TARGET piranha_reference_compiler PROPERTY FOLDER "piranha")

    if (APPLE)
        # piranha (vendored submodule, pinned commit) has
        # src/standard_allocator.cpp include the Linux/Windows-only header
        # <malloc.h>, which the macOS SDK does not provide. That translation
        # unit does not use any symbol from it (malloc()/free() call sites
        # elsewhere in piranha already compile fine, getting the
        # declarations transitively via <cstdlib>), so satisfy the
        # #include with an empty PATH-shimmed compatibility header placed
        # ahead of the system include path, instead of editing the pinned
        # submodule source. See compat/macos-malloc-shim/malloc.h.
        target_include_directories(piranha BEFORE PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/compat/macos-malloc-shim)
    endif (APPLE)

    if (NOT MSVC)
        # piranha (vendored submodule, pinned commit) uses the MSVC-only
        # `__int64` extended integer type in include/memory_management.h
        # (a public header, transitively included by every consumer of
        # piranha.h, including engine-sim-script-interpreter) without a
        # portability guard. `__int64` is not a language keyword -- just an
        # MSVC-specific spelling for a 64-bit integer -- so defining it as a
        # compiler macro equal to `long long` (64-bit on every platform this
        # build targets, identical width/semantics to MSVC's __int64) lets
        # the existing `typedef unsigned __int64 mem_size;` and the
        # CHECK_ALIGNMENT macro's `(unsigned __int64)` cast compile
        # unchanged, without editing the pinned submodule source. PUBLIC so
        # it propagates to engine-sim-script-interpreter, which links
        # against piranha and re-includes the same header.
        target_compile_definitions(piranha PUBLIC "__int64=long long")
    endif (NOT MSVC)
endif (PIRANHA_ENABLED)
