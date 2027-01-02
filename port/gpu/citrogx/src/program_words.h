#ifndef CITROGX_PROGRAM_WORDS_H
#define CITROGX_PROGRAM_WORDS_H

#include <3ds.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Use a trusted, assembled DVLB file. The caller must have exclusive access to GPUCMD.
 * Return the word count or zero on failure. Set the entry register value only on success. */
unsigned citrogxProgramWords(const void* file, unsigned size, unsigned number, u32* out, unsigned room,
                             u32* entry);

#ifdef __cplusplus
}
#endif

#endif
