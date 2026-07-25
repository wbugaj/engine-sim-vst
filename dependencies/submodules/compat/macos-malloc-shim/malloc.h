#pragma once

// macOS's SDK does not provide a top-level <malloc.h> (malloc/free/calloc/
// realloc are declared via <cstdlib>, with malloc-implementation-specific
// extras under <malloc/malloc.h> instead). The piranha submodule (vendored,
// pinned commit) has src/standard_allocator.cpp do `#include <malloc.h>`
// but does not reference any symbol from it in that translation unit --
// piranha::NodeAllocator::allocate()/free() (the actual malloc()/free()
// call sites, in node_allocator.cpp) already compile without it, getting
// the declarations transitively via <cstdlib>.
//
// This empty header lets that #include resolve on macOS without editing
// the pinned submodule source; see the target_include_directories() call
// for the `piranha` target (guarded by `if (APPLE)`) in
// dependencies/submodules/CMakeLists.txt, which puts this directory ahead
// of the system include path only for that target.
