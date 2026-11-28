/* safecopy.h -- bounded string copies for fixed char arrays.
   FBN_CPY(dst, src) and FBN_CAT(dst, src) take the size from the array `dst` itself (sizeof), so the text is cut off at the end of the array instead of
   running past it. The compiler refuses them for a pointer (whose sizeof is the size of the pointer, not of the buffer) and for an array shorter than 8
   bytes, so a call where the size is not really known cannot be built by mistake. */
#ifndef FBN_SAFECOPY_H
#define FBN_SAFECOPY_H

#include <windows.h>
#include <string.h>

#define FBN_ARRSZ(d) (sizeof(d) + 0 * sizeof(struct { int fbn_not_an_array : (__builtin_types_compatible_p(__typeof__(d), __typeof__(&(d)[0])) || sizeof(d) < 8) ? -1 : 1; }))

#define FBN_CPY(d, s) lstrcpynA((d), (s), (int)FBN_ARRSZ(d))

static __inline void fbn_cat_(char *d, size_t n, const char *s)
{
  size_t l = strlen(d);
  if (l + 1 < n) lstrcpynA(d + l, s, (int)(n - l));
}
#define FBN_CAT(d, s) fbn_cat_((d), FBN_ARRSZ(d), (s))

/* FBN_SNPRINTF(dst, fmt, ...): like wsprintfA (the formats %s %d %lu %08lX), but into the array dst and never past its end (wsprintfA writes up to 1024
   characters whatever the buffer is). Needs gui.h (gui_snprintf). The compiler refuses a pointer or a short array, as for FBN_CPY. */
#define FBN_SNPRINTF(d, ...) gui_snprintf((d), (int)FBN_ARRSZ(d), __VA_ARGS__)

#endif
