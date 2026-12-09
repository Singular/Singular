#ifndef SINGULAR_IPID_HASH_H
#define SINGULAR_IPID_HASH_H

#include "kernel/mod2.h"

class idrec;
typedef idrec *idhdl;

#ifdef HAVE_IDENTIFIER_LOOKUP_CACHE

#if defined(__GNUC__) || defined(__clang__)
#define IPID_HASH_HIDDEN __attribute__((visibility("hidden")))
#else
#define IPID_HASH_HIDDEN
#endif

// Return TRUE when the Top index answered the lookup, including a not-found
// answer. Return FALSE when the caller must use the authoritative list scan.
BOOLEAN idHashTopLookup(idhdl head, const char *name, int level,
                        BOOLEAN exact_only, idhdl *result) IPID_HASH_HIDDEN;

// Ordinary head insertion/deletion are maintained incrementally. Call
// idHashTopInvalidate before unusual relinking or an in-place level change.
void idHashTopInserted(idhdl *root, idhdl new_head) IPID_HASH_HIDDEN;
void idHashTopErasing(idhdl *root, idhdl identifier) IPID_HASH_HIDDEN;
void idHashTopInvalidate() IPID_HASH_HIDDEN;

#undef IPID_HASH_HIDDEN

#else

static inline BOOLEAN idHashTopLookup(idhdl head, const char *name, int level,
                                      BOOLEAN exact_only, idhdl *result)
{
  (void)head;
  (void)name;
  (void)level;
  (void)exact_only;
  (void)result;
  return FALSE;
}

static inline void idHashTopInserted(idhdl *root, idhdl new_head)
{
  (void)root;
  (void)new_head;
}

static inline void idHashTopErasing(idhdl *root, idhdl identifier)
{
  (void)root;
  (void)identifier;
}

static inline void idHashTopInvalidate() {}

#endif

#endif
