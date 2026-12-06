/* Private identifier-allocation implementation, included by ipid.cc at the
   implementation's established translation-unit position. */

#ifdef HAVE_OMALLOC
struct iiLongIdentifierBin
{
  omBin bin;
  iiLongIdentifierBin *next;
};

static iiLongIdentifierBin *iiLongIdentifierBins=NULL;
#endif

char *iiDupLongIdentifier(const char *s, size_t length)
{
#ifndef HAVE_OMALLOC
  return omStrDup(s);
#else
  omBin bin=omGetSpecBin(length);
  iiLongIdentifierBin *entry=iiLongIdentifierBins;
  while ((entry!=NULL) && (entry->bin!=bin)) entry=entry->next;
  if (entry==NULL)
  {
    entry=(iiLongIdentifierBin *)omAlloc(sizeof(iiLongIdentifierBin));
    entry->bin=bin;
    entry->next=iiLongIdentifierBins;
    iiLongIdentifierBins=entry;
  }
  else
  {
    omUnGetSpecBin(&bin);
    bin=entry->bin;
  }
  char *copy=(char *)omAllocBin(bin);
  memcpy(copy,s,length);
  return copy;
#endif
}

void iiCopyIdentifier(char *destination, const char *source,
                      const size_t length)
{
  memcpy(destination,source,length);
}

char *iiNormalizeIdentifier(char *s)
{
#ifndef HAVE_OMALLOC
  return s;
#else
  if (LIKELY(omIsBinPageAddr(s))) return s;
  const size_t length=strlen(s)+1;
  char *copy=iiDupLongIdentifier(s,length);
  omFree((ADDRESS)s);
  return copy;
#endif
}
