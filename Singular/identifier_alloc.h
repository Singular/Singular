#ifndef SINGULAR_IDENTIFIER_ALLOC_H
#define SINGULAR_IDENTIFIER_ALLOC_H
/****************************************
*  Computer Algebra System SINGULAR     *
****************************************/
/* Private allocation helpers for identifier strings. */

#include <stddef.h>
#include <string.h>

#include "kernel/mod2.h"
#include "omalloc/omalloc.h"
#include "Singular/idrec.h"

/* Identifier names are normally small omalloc-bin objects.  A name larger
   than OM_MAX_BLOCK_SIZE must still be allocated from a bin because several
   established parser paths release temporary names with omFreeBinAddr(). */
#if defined(__GNUC__) || defined(__clang__)
/* Preserve the established shared out-of-line section name.  Giving these
   helpers a separate section changes alignment and hot-code layout. */
#if defined(__APPLE__) && defined(__MACH__)
#define II_IDENTIFIER_SECTION "__TEXT,__lambda_text"
#else
#define II_IDENTIFIER_SECTION ".lambda_text"
#endif
char *iiDupLongIdentifier(const char *s, size_t length)
  __attribute__((visibility("hidden"), noinline, section(II_IDENTIFIER_SECTION)));
char *iiNormalizeIdentifier(char *s)
  __attribute__((visibility("hidden"), noinline, section(II_IDENTIFIER_SECTION)));
#undef II_IDENTIFIER_SECTION
void iiCopyIdentifier(char *destination, const char *source, size_t length)
  __attribute__((visibility("hidden"), noinline));
#else
char *iiDupLongIdentifier(const char *s, size_t length);
char *iiNormalizeIdentifier(char *s);
void iiCopyIdentifier(char *destination, const char *source, size_t length);
#endif

/* Keep ordinary identifier duplication equivalent to omStrDup's hot path,
   while sending only oversized names to reusable special bins. */
static inline char *iiDupIdentifier(const char *s)
{
  size_t length=0;
  while (s[length]!='\0') length++;
  length++;
#ifdef HAVE_OMALLOC
  if (UNLIKELY(length>OM_MAX_BLOCK_SIZE))
    return iiDupLongIdentifier(s,length);
#endif
  char *copy=(char *)omAlloc(length);
  iiCopyIdentifier(copy,s,length);
  return copy;
}

/* Procedure-info names are freed with omFreeBinAddr. */
static inline char *iiDupProcinfoName(const char *s)
{
  size_t length=0;
  while (s[length]!='\0') length++;
  length++;
#ifdef HAVE_OMALLOC
  if (UNLIKELY(length>OM_MAX_BLOCK_SIZE))
    return iiDupLongIdentifier(s,length);
#endif
  char *copy=(char *)omAlloc(length);
  memcpy(copy,s,length);
  return copy;
}

/* Consume a scanner-owned identifier string. */
idhdl enteridOwned(char *s, int lev, int t, idhdl *root,
                   BOOLEAN init=TRUE, BOOLEAN search=TRUE);

#endif
