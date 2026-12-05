/*
 * Private implementation for scanner-side lambda classification.
 *
 * This part is included from the Flex prologue at the same compiled position
 * as the original implementation, keeping ordinary scanner layout stable.
 */

struct yyLambdaArrowScanState
{
  unsigned char stage;
  unsigned char continuation_state;
};

/* Limit speculative whole-source scans.  Small scripts and repeatedly parsed
   loop bodies benefit from an exact answer; large sources retain the regular
   local checks instead of paying an unbounded first-parenthesis cost. */
static const long yyLambdaFileArrowScanLimit=8L*1024L*1024L;
static const size_t yyLambdaBufferArrowScanLimit=1024UL*1024UL;

static inline BOOLEAN
yyLambdaArrowScanBytes(yyLambdaArrowScanState *state,
                       const unsigned char *bytes, const size_t count)
{
  for (size_t i=0;i<count;i++)
  {
    const int c=bytes[i];

    /* feReadLine removes backslash-newline continuations before flex sees
       file input.  Apply the same filter to this raw whole-source scan,
       including when the sequence crosses an fread() boundary. */
    if (state->continuation_state==1)
    {
      state->continuation_state=0;
      if (c=='\n') continue;
      if (c=='\r')
      {
        state->continuation_state=2;
        continue;
      }
      state->stage=0;
    }
    else if (state->continuation_state==2)
    {
      state->continuation_state=0;
      if (c=='\n') continue;
      state->stage=0;
    }
    if (c=='\\')
    {
      state->continuation_state=1;
      continue;
    }

    switch (state->stage)
    {
      case 0:
        if (c==')') state->stage=1;
        break;
      case 1:
        if ((c==' ') || (c=='\t') || (c=='\r') || (c=='\n')) break;
        if (c=='-') state->stage=2;
        else state->stage=(c==')') ? 1 : 0;
        break;
      case 2:
        if (c=='>') state->stage=3;
        else state->stage=(c==')') ? 1 : 0;
        break;
      default:
        if ((c==' ') || (c=='\t') || (c=='\r') || (c=='\n')) break;
        if (c=='{') return TRUE;
        state->stage=(c==')') ? 1 : 0;
        break;
    }
  }
  return FALSE;
}

static BOOLEAN yyLambdaRememberArrowState(const BOOLEAN may_have_arrow)
{
  currentVoice->lambda_arrow_state=
    may_have_arrow ? yyLambdaArrowMaybe : yyLambdaArrowNo;
  return may_have_arrow;
}

/* A source with no logical arrow cannot contain either lambda spelling.
   Remember that fact for regular files and for loop bodies, which Singular
   rewinds and parses many times.  One-shot procedure buffers keep the local
   checks so entering a procedure does not allocate a cache record. */
static BOOLEAN yyLambdaCurrentSourceMayHaveArrowSlow() YY_LAMBDA_COLD;
static BOOLEAN yyLambdaCurrentSourceMayHaveArrowSlow()
{
  if (currentVoice->lambda_arrow_state!=yyLambdaArrowUnknown)
    return currentVoice->lambda_arrow_state==yyLambdaArrowMaybe;

  yyLambdaArrowScanState scan={0};
  if (currentVoice->sw==BI_buffer)
  {
    if (currentVoice->buffer==NULL) return TRUE;
    const unsigned char *bytes=
      (const unsigned char *)currentVoice->buffer;
    size_t count=0;
    while ((count<yyLambdaBufferArrowScanLimit)&&(bytes[count]!='\0'))
      count++;
    if (yyLambdaArrowScanBytes(&scan,bytes,count))
      return yyLambdaRememberArrowState(TRUE);
    return yyLambdaRememberArrowState(
      (count==yyLambdaBufferArrowScanLimit));
  }

  if ((currentVoice->sw!=BI_file)||(currentVoice->files==NULL)||
      (currentVoice->ftellptr<=0))
    return TRUE;

  FILE *file=currentVoice->files;
  const int saved_errno=errno;
  const long saved_position=ftell(file);
  if (feof(file)||ferror(file)||(saved_position<0))
  {
    errno=saved_errno;
    return TRUE;
  }

  /* Checking the size avoids reading a large file merely to optimize it. */
  if (fseek(file,0,SEEK_END)!=0)
  {
    fseek(file,saved_position,SEEK_SET);
    errno=saved_errno;
    return TRUE;
  }
  const long file_size=ftell(file);
  if ((file_size<0)||(file_size>yyLambdaFileArrowScanLimit) ||
      (fseek(file,0,SEEK_SET)!=0))
  {
    const BOOLEAN restored=(fseek(file,saved_position,SEEK_SET)==0);
    errno=saved_errno;
    return restored ? yyLambdaRememberArrowState(TRUE) : TRUE;
  }

  BOOLEAN may_have_arrow=FALSE;
  unsigned char bytes[8192];
  size_t count;
  while ((!may_have_arrow)&&((count=fread(bytes,1,sizeof(bytes),file))>0))
    may_have_arrow=yyLambdaArrowScanBytes(&scan,bytes,count);
  const BOOLEAN scan_ok=!ferror(file);
  const BOOLEAN restored=(fseek(file,saved_position,SEEK_SET)==0);
  errno=saved_errno;
  if ((!scan_ok)||(!restored)) return TRUE;
  return yyLambdaRememberArrowState(may_have_arrow);
}

static const char *yyLambdaVoiceSuffix() YY_LAMBDA_OUTLINE;
static const char *yyLambdaVoiceSuffix()
{
  if ((currentVoice==NULL)||(currentVoice->buffer==NULL)||
      (currentVoice->fptr<0))
    return NULL;
  if ((currentVoice->fptr>0)&&
      (currentVoice->buffer[currentVoice->fptr-1]=='\0'))
    return NULL;
  return currentVoice->buffer+currentVoice->fptr;
}

static BOOLEAN yyLambdaAsciiWhitespace(const int c)
{
  return (c==' ') || (c=='\t') || (c=='\r') || (c=='\n');
}

static const char *yyLambdaFindByte(const char *pos, const char *end,
                                    const char needle)
{
  while ((pos<end)&&(*pos!=needle)) pos++;
  return (pos<end) ? pos : NULL;
}

enum yyLambdaSuffixResult
{
  yyLambdaSuffixIncomplete,
  yyLambdaSuffixMatch,
  yyLambdaSuffixReject
};

struct yyLambdaSuffixReader
{
  const char *flex_pos;
  const char *flex_end;
  const char *voice_pos;
  size_t remaining;
};

static int yyLambdaSuffixNext(yyLambdaSuffixReader *reader) YY_LAMBDA_OUTLINE;
static int yyLambdaSuffixNext(yyLambdaSuffixReader *reader)
{
  if (reader->remaining==0) return EOF;
  if (reader->flex_pos<reader->flex_end)
  {
    reader->remaining--;
    return (unsigned char)*reader->flex_pos++;
  }
  if ((reader->voice_pos!=NULL)&&(*reader->voice_pos!='\0'))
  {
    reader->remaining--;
    return (unsigned char)*reader->voice_pos++;
  }
  return EOF;
}

/* Classify only a bounded suffix.  An incomplete result always falls back to
   the side-effect-free full probe, including when an arrow crosses a buffer
   boundary or follows unusually long whitespace. */
static yyLambdaSuffixResult
yyLambdaClassifySuffix(const char *flex_pos, const char *flex_end,
                       const char *voice_pos)
{
  yyLambdaSuffixReader reader;
  reader.flex_pos=flex_pos;
  reader.flex_end=flex_end;
  reader.voice_pos=voice_pos;
  reader.remaining=64;

  int c;
  do { c=yyLambdaSuffixNext(&reader); }
  while ((c!=EOF)&&yyLambdaAsciiWhitespace(c));
  if (c==EOF) return yyLambdaSuffixIncomplete;
  if (c!='-') return yyLambdaSuffixReject;

  c=yyLambdaSuffixNext(&reader);
  if (c==EOF) return yyLambdaSuffixIncomplete;
  if (c!='>') return yyLambdaSuffixReject;

  do { c=yyLambdaSuffixNext(&reader); }
  while ((c!=EOF)&&yyLambdaAsciiWhitespace(c));
  if (c==EOF) return yyLambdaSuffixIncomplete;
  return (c=='{') ? yyLambdaSuffixMatch : yyLambdaSuffixReject;
}

enum yyLambdaFormalResult
{
  yyLambdaFormalContinue,
  yyLambdaFormalClose,
  yyLambdaFormalReject
};

enum yyLambdaFormalContext
{
  yyLambdaFormalTop,
  yyLambdaFormalDimension,
  yyLambdaFormalBacktick
};

enum yyLambdaFormalLexState
{
  yyLambdaFormalNormal,
  yyLambdaFormalWord,
  yyLambdaFormalString,
  yyLambdaFormalLineComment,
  yyLambdaFormalBlockComment,
  yyLambdaFormalSlash,
  yyLambdaFormalHash,
  yyLambdaFormalColon
};

enum yyLambdaFormalPhase
{
  yyLambdaFormalExpectFragment,
  yyLambdaFormalAfterFirstAtom,
  yyLambdaFormalAfterAliasType,
  yyLambdaFormalAfterName
};

struct yyLambdaFormalState
{
  int context;
  int return_context;
  int lex_state;
  int phase;
  int round_depth;
  int square_depth;
  size_t word_length;
  int block_previous;
  BOOLEAN first_is_alias;
  BOOLEAN last_atom_is_qualified;
  BOOLEAN dimension_seen;
  BOOLEAN qualifier_rhs;
  BOOLEAN word_is_alias;
  BOOLEAN escaped;
  BOOLEAN backtick_is_atom;
};

static BOOLEAN yyLambdaIdentifierStart(const int c)
{
  return ((c>='a')&&(c<='z')) || ((c>='A')&&(c<='Z')) ||
         (c=='@') || (c=='\'') || (c=='_');
}

static BOOLEAN yyLambdaIdentifierChar(const int c)
{
  return yyLambdaIdentifierStart(c) || ((c>='0')&&(c<='9'));
}

/* Keep the same conservative downstream identifier limit on every platform.
   OM_MAX_BLOCK_SIZE depends on the system page size, while the accepted
   language and its regression tests must not. */
static const size_t yyLambdaMaxFormalWord=1007;

static BOOLEAN yyLambdaFormalWordByte(yyLambdaFormalState *state, const int c)
{
  static const char alias_word[]="alias";
  if ((state->word_length>=5) ||
      (c!=alias_word[state->word_length]))
    state->word_is_alias=FALSE;
  /* Saturate one byte beyond the accepted limit.  Downstream identifiers are
     NUL-terminated and some cleanup paths assume a small allocation. */
  if (state->word_length<=yyLambdaMaxFormalWord) state->word_length++;
  return state->word_length<=yyLambdaMaxFormalWord;
}

static void yyLambdaFormalInit(yyLambdaFormalState *state)
{
  memset(state,0,sizeof(*state));
  state->context=yyLambdaFormalTop;
  state->return_context=yyLambdaFormalTop;
  state->lex_state=yyLambdaFormalNormal;
  state->phase=yyLambdaFormalExpectFragment;
}

static BOOLEAN yyLambdaFormalAtom(yyLambdaFormalState *state,
                                  const BOOLEAN is_alias)
{
  if (state->qualifier_rhs)
  {
    if (((state->phase!=yyLambdaFormalAfterFirstAtom) ||
         state->first_is_alias) &&
        (state->phase!=yyLambdaFormalAfterName))
      return FALSE;
    state->qualifier_rhs=FALSE;
    state->last_atom_is_qualified=TRUE;
    return TRUE;
  }

  switch (state->phase)
  {
    case yyLambdaFormalExpectFragment:
      state->phase=yyLambdaFormalAfterFirstAtom;
      state->first_is_alias=is_alias;
      state->last_atom_is_qualified=FALSE;
      return TRUE;
    case yyLambdaFormalAfterFirstAtom:
      if (state->last_atom_is_qualified) return FALSE;
      state->phase=state->first_is_alias
                   ? yyLambdaFormalAfterAliasType
                   : yyLambdaFormalAfterName;
      state->last_atom_is_qualified=FALSE;
      return TRUE;
    case yyLambdaFormalAfterAliasType:
      state->phase=yyLambdaFormalAfterName;
      state->last_atom_is_qualified=FALSE;
      return TRUE;
    default:
      return FALSE;
  }
}

static BOOLEAN yyLambdaFormalFragmentComplete(const yyLambdaFormalState *state)
{
  return !state->qualifier_rhs &&
         ((state->phase==yyLambdaFormalExpectFragment) ||
         ((state->phase==yyLambdaFormalAfterFirstAtom) &&
          !state->first_is_alias) ||
         (state->phase==yyLambdaFormalAfterName));
}

static yyLambdaFormalResult YY_LAMBDA_COLD
yyLambdaFormalFeed(yyLambdaFormalState *state, int c)
{
  for (;;)
  {
    if (state->lex_state==yyLambdaFormalWord)
    {
      if (yyLambdaIdentifierChar(c))
      {
        if (!yyLambdaFormalWordByte(state,c))
          return yyLambdaFormalReject;
        return yyLambdaFormalContinue;
      }
      const BOOLEAN is_alias=state->word_is_alias &&
                             (state->word_length==5);
      state->lex_state=yyLambdaFormalNormal;
      if (!yyLambdaFormalAtom(state,is_alias))
        return yyLambdaFormalReject;
      continue;
    }

    if (state->lex_state==yyLambdaFormalString)
    {
      if (state->escaped) state->escaped=FALSE;
      else if (c=='\\') state->escaped=TRUE;
      else if (c=='"') state->lex_state=yyLambdaFormalNormal;
      return yyLambdaFormalContinue;
    }

    if (state->lex_state==yyLambdaFormalLineComment)
    {
      if (c=='\n') state->lex_state=yyLambdaFormalNormal;
      return yyLambdaFormalContinue;
    }

    if (state->lex_state==yyLambdaFormalBlockComment)
    {
      if ((state->block_previous=='*')&&(c=='/'))
      {
        state->lex_state=yyLambdaFormalNormal;
        state->block_previous=0;
      }
      else
        state->block_previous=c;
      return yyLambdaFormalContinue;
    }

    if (state->lex_state==yyLambdaFormalSlash)
    {
      state->lex_state=yyLambdaFormalNormal;
      if (c=='/')
      {
        state->lex_state=yyLambdaFormalLineComment;
        return yyLambdaFormalContinue;
      }
      if (c=='*')
      {
        state->lex_state=yyLambdaFormalBlockComment;
        state->block_previous=0;
        return yyLambdaFormalContinue;
      }
      if (state->context==yyLambdaFormalTop)
        return yyLambdaFormalReject;
      continue;
    }

    if (state->lex_state==yyLambdaFormalHash)
    {
      state->lex_state=yyLambdaFormalNormal;
      if (c=='!')
      {
        state->lex_state=yyLambdaFormalLineComment;
        return yyLambdaFormalContinue;
      }
      if ((state->context==yyLambdaFormalTop) &&
          !yyLambdaFormalAtom(state,FALSE))
        return yyLambdaFormalReject;
      continue;
    }

    if (state->lex_state==yyLambdaFormalColon)
    {
      state->lex_state=yyLambdaFormalNormal;
      if (c!=':') return yyLambdaFormalReject;
      state->qualifier_rhs=TRUE;
      return yyLambdaFormalContinue;
    }

    if (state->context==yyLambdaFormalBacktick)
    {
      if (c=='`')
      {
        state->context=state->return_context;
        if (state->backtick_is_atom &&
            !yyLambdaFormalAtom(state,FALSE))
          return yyLambdaFormalReject;
        return yyLambdaFormalContinue;
      }
      if (c=='"')
      {
        state->lex_state=yyLambdaFormalString;
        state->escaped=FALSE;
      }
      else if (c=='/') state->lex_state=yyLambdaFormalSlash;
      else if (c=='#') state->lex_state=yyLambdaFormalHash;
      else if (c==';') return yyLambdaFormalReject;
      return yyLambdaFormalContinue;
    }

    if (state->context==yyLambdaFormalDimension)
    {
      if (c=='"')
      {
        state->lex_state=yyLambdaFormalString;
        state->escaped=FALSE;
      }
      else if (c=='/') state->lex_state=yyLambdaFormalSlash;
      else if (c=='#') state->lex_state=yyLambdaFormalHash;
      else if (c=='`')
      {
        state->return_context=yyLambdaFormalDimension;
        state->context=yyLambdaFormalBacktick;
        state->backtick_is_atom=FALSE;
      }
      else if (c==';') return yyLambdaFormalReject;
      else if (c=='(') state->round_depth++;
      else if (c==')')
      {
        if (state->round_depth==0) return yyLambdaFormalReject;
        state->round_depth--;
      }
      else if (c=='[') state->square_depth++;
      else if (c==']')
      {
        if ((state->square_depth==0) ||
            ((state->square_depth==1)&&(state->round_depth!=0)))
          return yyLambdaFormalReject;
        state->square_depth--;
        if (state->square_depth==0)
          state->context=yyLambdaFormalTop;
      }
      return yyLambdaFormalContinue;
    }

    /* Top-level formal-list syntax. */
    if ((c==' ')||(c=='\t')||(c=='\r')||(c=='\n'))
      return yyLambdaFormalContinue;
    if (yyLambdaIdentifierStart(c))
    {
      state->lex_state=yyLambdaFormalWord;
      state->word_length=0;
      state->word_is_alias=TRUE;
      continue;
    }
    if (c=='`')
    {
      state->return_context=yyLambdaFormalTop;
      state->context=yyLambdaFormalBacktick;
      state->backtick_is_atom=TRUE;
      return yyLambdaFormalContinue;
    }
    if (c=='/')
    {
      state->lex_state=yyLambdaFormalSlash;
      return yyLambdaFormalContinue;
    }
    if (c=='#')
    {
      state->lex_state=yyLambdaFormalHash;
      return yyLambdaFormalContinue;
    }
    if (c==':')
    {
      const BOOLEAN untyped_name=
        (state->phase==yyLambdaFormalAfterFirstAtom) &&
        !state->first_is_alias;
      if ((!untyped_name && (state->phase!=yyLambdaFormalAfterName)) ||
          state->dimension_seen || state->qualifier_rhs)
        return yyLambdaFormalReject;
      state->lex_state=yyLambdaFormalColon;
      return yyLambdaFormalContinue;
    }
    if (c==',')
    {
      if (!yyLambdaFormalFragmentComplete(state))
        return yyLambdaFormalReject;
      state->phase=yyLambdaFormalExpectFragment;
      state->first_is_alias=FALSE;
      state->last_atom_is_qualified=FALSE;
      state->dimension_seen=FALSE;
      return yyLambdaFormalContinue;
    }
    if (c=='[')
    {
      if (state->phase!=yyLambdaFormalAfterName)
        return yyLambdaFormalReject;
      state->context=yyLambdaFormalDimension;
      state->round_depth=0;
      state->square_depth=1;
      state->dimension_seen=TRUE;
      return yyLambdaFormalContinue;
    }
    if (c==')')
      return yyLambdaFormalFragmentComplete(state)
             ? yyLambdaFormalClose : yyLambdaFormalReject;
    return yyLambdaFormalReject;
  }
}
