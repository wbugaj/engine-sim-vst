#ifndef ATG_ENGINE_SIM_PORTABILITY_H
#define ATG_ENGINE_SIM_PORTABILITY_H

#if !defined(_MSC_VER) && !defined(__forceinline)
#define __forceinline inline __attribute__((always_inline))
#endif

#endif /* ATG_ENGINE_SIM_PORTABILITY_H */
