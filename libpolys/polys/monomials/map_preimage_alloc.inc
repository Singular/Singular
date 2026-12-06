/* Private bin-backed allocation for map preimage names. */

#ifdef HAVE_OMALLOC
struct maLongPreimageBin
{
  omBin bin;
  maLongPreimageBin *next;
};

static maLongPreimageBin *maLongPreimageBins=NULL;

#if defined(__GNUC__) || defined(__clang__)
__attribute__((cold,noinline))
#endif
static char *maDupLongPreimage(const char *s, const size_t length)
{
  omBin bin=omGetSpecBin(length);
  maLongPreimageBin *entry=maLongPreimageBins;
  while ((entry!=NULL) && (entry->bin!=bin)) entry=entry->next;
  if (entry==NULL)
  {
    entry=(maLongPreimageBin *)omAlloc(sizeof(maLongPreimageBin));
    entry->bin=bin;
    entry->next=maLongPreimageBins;
    maLongPreimageBins=entry;
  }
  else
  {
    omUnGetSpecBin(&bin);
    bin=entry->bin;
  }
  char *copy=(char *)omAllocBin(bin);
  memcpy(copy,s,length);
  return copy;
}
#endif

#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
static void maCopyPreimageBytes(char *destination, const char *source,
                                const size_t length)
{
  memcpy(destination,source,length);
}

static inline char *maDupPreimage(const char *s)
{
  size_t length=0;
  while (s[length]!='\0') length++;
  length++;
#ifdef HAVE_OMALLOC
  if (UNLIKELY(length>OM_MAX_BLOCK_SIZE))
    return maDupLongPreimage(s,length);
#endif
  char *copy=(char *)omAlloc(length);
  maCopyPreimageBytes(copy,s,length);
  return copy;
}
