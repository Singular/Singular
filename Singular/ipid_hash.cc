/****************************************
*  Computer Algebra System SINGULAR     *
****************************************/

// Private, optional acceleration for basePack->idroot. The linked list remains
// authoritative and is still used for enumeration, mutation, and fallback.

#include "kernel/mod2.h"
#include "resources/hash_me.h"
#include "polys/monomials/ring.h"
#include "Singular/ipid.h"
#include "Singular/ipid_hash.h"

#include <string.h>

namespace
{
struct TopOccurrence
{
  idhdl identifier;
  TopOccurrence *next;
};

// hash==0 is empty and hash==1 is a tombstone. Real hashes are normalized to
// be at least 2. Occurrences retain list order so duplicate identifiers have
// exactly the semantics of idrec::get: first exact, last level-zero fallback.
struct TopBucket
{
  uint32_t hash;
  int level;
  TopOccurrence *first;
  TopOccurrence *last;
};

struct TopHashState
{
  package owner;
  idhdl head;
  TopBucket *buckets;
  size_t capacity;
  size_t keys;
  size_t tombstones;
  BOOLEAN ready;
};

static THREAD_VAR TopHashState *top_state = NULL;

static uint32_t top_hash(const char *name, int level)
{
  uint32_t hash=hashlittle(name,strlen(name));
  hash^=(uint32_t)level+0x9e3779b9U+(hash<<6)+(hash>>2);
  if (hash<2) hash+=2;
  return hash;
}

static void free_occurrences(TopOccurrence *occurrence)
{
  while (occurrence!=NULL)
  {
    TopOccurrence *next=occurrence->next;
    omFreeSize(occurrence,sizeof(TopOccurrence));
    occurrence=next;
  }
}

static void clear_table(TopHashState *state)
{
  if (state==NULL) return;
  if (state->buckets!=NULL)
  {
    for (size_t i=0;i<state->capacity;i++)
      if (state->buckets[i].hash>=2)
        free_occurrences(state->buckets[i].first);
    omFreeSize(state->buckets,state->capacity*sizeof(TopBucket));
  }
  state->head=NULL;
  state->buckets=NULL;
  state->capacity=0;
  state->keys=0;
  state->tombstones=0;
  state->ready=FALSE;
}

static TopHashState *state_for_owner()
{
  if (top_state==NULL)
    top_state=(TopHashState *)omAlloc0(sizeof(TopHashState));
  if (top_state->owner!=basePack)
  {
    clear_table(top_state);
    top_state->owner=basePack;
  }
  return top_state;
}

static BOOLEAN same_key(const TopBucket *bucket, uint32_t hash,
                        const char *name, int level)
{
  if (bucket->hash!=hash || bucket->level!=level || bucket->first==NULL)
    return FALSE;
  const char *stored=IDID(bucket->first->identifier);
  return stored!=NULL && strcmp(stored,name)==0;
}

static TopBucket *find_slot(TopBucket *buckets, size_t capacity,
                            uint32_t hash, const char *name, int level,
                            BOOLEAN inserting)
{
  if (buckets==NULL || capacity==0) return NULL;
  const size_t mask=capacity-1;
  size_t position=((size_t)hash)&mask;
  TopBucket *tombstone=NULL;
  for (size_t probe=0;probe<capacity;probe++)
  {
    TopBucket *bucket=&buckets[position];
    if (bucket->hash==0)
      return inserting && tombstone!=NULL ? tombstone : bucket;
    if (bucket->hash==1)
    {
      if (tombstone==NULL) tombstone=bucket;
    }
    else if (same_key(bucket,hash,name,level)) return bucket;
    position=(position+1)&mask;
  }
  return inserting ? tombstone : NULL;
}

static BOOLEAN allocate_buckets(TopHashState *state, size_t capacity)
{
  TopBucket *buckets=(TopBucket *)omAlloc0(capacity*sizeof(TopBucket));
  if (buckets==NULL) return TRUE;
  state->buckets=buckets;
  state->capacity=capacity;
  return FALSE;
}

static BOOLEAN rehash(TopHashState *state, size_t capacity)
{
  TopBucket *old=state->buckets;
  const size_t old_capacity=state->capacity;
  TopBucket *fresh=(TopBucket *)omAlloc0(capacity*sizeof(TopBucket));
  if (fresh==NULL) return TRUE;
  for (size_t i=0;i<old_capacity;i++)
  {
    TopBucket *source=&old[i];
    if (source->hash<2) continue;
    const char *name=IDID(source->first->identifier);
    if (name==NULL)
    {
      omFreeSize(fresh,capacity*sizeof(TopBucket));
      return TRUE;
    }
    TopBucket *target=find_slot(fresh,capacity,source->hash,name,
                                source->level,TRUE);
    assume(target!=NULL && target->hash==0);
    *target=*source;
  }
  omFreeSize(old,old_capacity*sizeof(TopBucket));
  state->buckets=fresh;
  state->capacity=capacity;
  state->tombstones=0;
  return FALSE;
}

static BOOLEAN ensure_insert_capacity(TopHashState *state)
{
  if ((state->keys+state->tombstones+1)*4<state->capacity*3)
    return FALSE;
  return rehash(state,state->capacity*2);
}

static TopOccurrence *new_occurrence(idhdl identifier)
{
  TopOccurrence *occurrence=(TopOccurrence *)omAlloc(sizeof(TopOccurrence));
  if (occurrence==NULL) return NULL;
  occurrence->identifier=identifier;
  occurrence->next=NULL;
  return occurrence;
}

static BOOLEAN append_occurrence(TopHashState *state, idhdl identifier)
{
  const char *name=IDID(identifier);
  if (name==NULL) return TRUE;
  const int level=IDLEV(identifier);
  const uint32_t hash=top_hash(name,level);
  TopBucket *bucket=find_slot(state->buckets,state->capacity,hash,name,
                              level,TRUE);
  if (bucket==NULL) return TRUE;
  TopOccurrence *occurrence=new_occurrence(identifier);
  if (occurrence==NULL) return TRUE;
  if (bucket->hash<2)
  {
    if (bucket->hash==1) state->tombstones--;
    bucket->hash=hash;
    bucket->level=level;
    bucket->first=occurrence;
    bucket->last=occurrence;
    state->keys++;
  }
  else
  {
    bucket->last->next=occurrence;
    bucket->last=occurrence;
  }
  return FALSE;
}

static BOOLEAN prepend_occurrence(TopHashState *state, idhdl identifier)
{
  const char *name=IDID(identifier);
  if (name==NULL) return TRUE;
  if (ensure_insert_capacity(state)) return TRUE;
  const int level=IDLEV(identifier);
  const uint32_t hash=top_hash(name,level);
  TopBucket *bucket=find_slot(state->buckets,state->capacity,hash,name,
                              level,TRUE);
  if (bucket==NULL) return TRUE;
  TopOccurrence *occurrence=new_occurrence(identifier);
  if (occurrence==NULL) return TRUE;
  if (bucket->hash<2)
  {
    if (bucket->hash==1) state->tombstones--;
    bucket->hash=hash;
    bucket->level=level;
    bucket->first=occurrence;
    bucket->last=occurrence;
    state->keys++;
  }
  else
  {
    occurrence->next=bucket->first;
    bucket->first=occurrence;
  }
  return FALSE;
}

static BOOLEAN rebuild(TopHashState *state, idhdl head)
{
  clear_table(state);
  state->owner=basePack;
  size_t identifiers=0;
  for (idhdl h=head;h!=NULL;h=IDNEXT(h)) identifiers++;
  size_t capacity=16;
  while (capacity<identifiers*2+1) capacity*=2;
  if (allocate_buckets(state,capacity)) return TRUE;
  for (idhdl h=head;h!=NULL;h=IDNEXT(h))
    if (append_occurrence(state,h))
    {
      clear_table(state);
      return TRUE;
    }
  state->head=head;
  state->ready=TRUE;
  return FALSE;
}

static idhdl indexed_exact(TopHashState *state, const char *name, int level,
                           BOOLEAN last)
{
  const uint32_t hash=top_hash(name,level);
  TopBucket *bucket=find_slot(state->buckets,state->capacity,hash,name,
                              level,FALSE);
  if (bucket==NULL || bucket->hash<2) return NULL;
  return last ? bucket->last->identifier : bucket->first->identifier;
}

#ifndef SING_NDEBUG
static idhdl linear_lookup(idhdl head, const char *name, int level,
                           BOOLEAN exact_only)
{
  idhdl fallback=NULL;
  for (idhdl h=head;h!=NULL;h=IDNEXT(h))
  {
    const int candidate_level=IDLEV(h);
    if (candidate_level!=level &&
        (exact_only || candidate_level!=0)) continue;
    const char *candidate=IDID(h);
    if (candidate==NULL || strcmp(candidate,name)!=0) continue;
    if (candidate_level==level) return h;
    fallback=h;
  }
  return fallback;
}
#endif
}

BOOLEAN idHashTopLookup(idhdl head, const char *name, int level,
                        BOOLEAN exact_only, idhdl *result)
{
  if (result==NULL || name==NULL || basePack==NULL ||
      head!=basePack->idroot) return FALSE;
  TopHashState *state=state_for_owner();
  if (!state->ready || state->head!=head)
    if (rebuild(state,head)) return FALSE;

  idhdl found=indexed_exact(state,name,level,FALSE);
  if (found==NULL && !exact_only && level!=0)
    found=indexed_exact(state,name,0,TRUE);
  *result=found;
#ifndef SING_NDEBUG
  assume(found==linear_lookup(head,name,level,exact_only));
#endif
  return TRUE;
}

void idHashTopInserted(idhdl *root, idhdl new_head)
{
  if (basePack==NULL || root!=&(basePack->idroot) || top_state==NULL)
    return;
  TopHashState *state=state_for_owner();
  if (!state->ready) return;
  if (new_head==NULL || *root!=new_head || IDNEXT(new_head)!=state->head ||
      prepend_occurrence(state,new_head))
  {
    clear_table(state);
    state->owner=basePack;
    return;
  }
  state->head=new_head;
}

void idHashTopErasing(idhdl *root, idhdl identifier)
{
  if (basePack==NULL || root!=&(basePack->idroot) || top_state==NULL)
    return;
  TopHashState *state=state_for_owner();
  if (!state->ready) return;
  const char *name=identifier==NULL ? NULL : IDID(identifier);
  if (identifier==NULL || state->head!=*root || name==NULL)
  {
    clear_table(state);
    state->owner=basePack;
    return;
  }
  const int level=IDLEV(identifier);
  const uint32_t hash=top_hash(name,level);
  TopBucket *bucket=find_slot(state->buckets,state->capacity,hash,name,
                              level,FALSE);
  if (bucket==NULL || bucket->hash<2)
  {
    clear_table(state);
    state->owner=basePack;
    return;
  }
  TopOccurrence *previous=NULL;
  TopOccurrence *occurrence=bucket->first;
  while (occurrence!=NULL && occurrence->identifier!=identifier)
  {
    previous=occurrence;
    occurrence=occurrence->next;
  }
  if (occurrence==NULL)
  {
    clear_table(state);
    state->owner=basePack;
    return;
  }
  if (previous==NULL) bucket->first=occurrence->next;
  else previous->next=occurrence->next;
  if (bucket->last==occurrence) bucket->last=previous;
  omFreeSize(occurrence,sizeof(TopOccurrence));
  if (bucket->first==NULL)
  {
    bucket->hash=1;
    bucket->level=0;
    bucket->last=NULL;
    state->keys--;
    state->tombstones++;
  }
  state->head=(identifier==*root) ? IDNEXT(identifier) : *root;
  if (state->tombstones*3>state->capacity)
  {
    clear_table(state);
    state->owner=basePack;
  }
}

void idHashTopInvalidate()
{
  if (top_state==NULL) return;
  clear_table(top_state);
  top_state->owner=basePack;
}
