/*
 * Private implementation for scanner-side lambda classification.
 *
 * This part is included from the Flex prologue at the same compiled position
 * as the original implementation, keeping ordinary scanner layout stable.
 */

#include <errno.h>
#include <limits.h>
#include "Singular/scanner_lambda.h"

#if defined(__GNUC__) || defined(__clang__)
#if defined(__APPLE__) && defined(__MACH__)
#define YY_LAMBDA_OUTLINE __attribute__((section("__TEXT,__lambda_text"),noinline))
#else
#define YY_LAMBDA_OUTLINE __attribute__((section(".lambda_text"),noinline))
#endif
#define YY_LAMBDA_COLD YY_LAMBDA_OUTLINE
#define YY_LAMBDA_NOINLINE YY_LAMBDA_OUTLINE
#else
#define YY_LAMBDA_OUTLINE
#define YY_LAMBDA_COLD
#define YY_LAMBDA_NOINLINE
#endif

enum yyLambdaProbeResult
{
  yyLambdaProbeNoMatch,
  yyLambdaProbeMatch,
  yyLambdaProbeUnavailable
};

/* First classify a possible anonymous-procedure header without advancing a
   voice or changing diagnostics.  Only a confirmed header is then consumed
   through flex's buffer machinery. */
static yyLambdaProbeResult yyLambdaProbe() YY_LAMBDA_OUTLINE;
static int yyLambdaParamToken(YYSTYPE *lvalp) YY_LAMBDA_COLD;
static int yyLambdaOpeningParenToken(YYSTYPE *lvalp) YY_LAMBDA_NOINLINE;
static int yyLambdaInput() YY_LAMBDA_OUTLINE;
static void yyLambdaRewind() YY_LAMBDA_OUTLINE;
static void yyLambdaLeaveOpeningBrace() YY_LAMBDA_OUTLINE;
static void yyLambdaCaptureBegin() YY_LAMBDA_OUTLINE;
struct yyLambdaFormalState;
static int yyLambdaCaptureInput(const yyLambdaFormalState *formal) YY_LAMBDA_OUTLINE;
static void yyLambdaCaptureDiscard() YY_LAMBDA_OUTLINE;
static void yyLambdaCaptureReplay() YY_LAMBDA_OUTLINE;
static int yyLambdaTrackedInput() YY_LAMBDA_COLD;
static void yyLambdaSkipBlockComment() YY_LAMBDA_COLD;
static void yyLambdaErrorUserAction() YY_LAMBDA_COLD;
static void yyLambdaReplayDiscardAll() YY_LAMBDA_OUTLINE;
struct yyLambdaReplayState;
static yyLambdaReplayState *yyLambdaReplays=NULL;

enum yyLambdaArrowState
{
  yyLambdaArrowUnknown=0,
  yyLambdaArrowNo,
  yyLambdaArrowMaybe
};

#if defined(__GNUC__) || defined(__clang__)
__attribute__((visibility("hidden")))
#endif
char *yyLambdaPendingParams=NULL;

#if defined(__GNUC__) || defined(__clang__)
__attribute__((visibility("hidden")))
#endif
void yyLambdaReplayLine(long offset) YY_LAMBDA_COLD;

#if defined(__GNUC__) || defined(__clang__)
__attribute__((visibility("hidden")))
#endif
void yyLambdaReplayFinishInput() YY_LAMBDA_COLD;

/* Keep the ordinary allocation inline in the scanner action. */
#ifdef HAVE_OMALLOC
#define YY_DUP_SCANNED_IDENTIFIER(target) \
  do { \
    if (UNLIKELY(yyleng>=OM_MAX_BLOCK_SIZE)) \
      (target)=iiDupIdentifier((char *)yytext); \
    else \
      (target)=omStrDup((char *)yytext); \
  } while (0)
#else
#define YY_DUP_SCANNED_IDENTIFIER(target) ((target)=omStrDup((char *)yytext))
#endif

/* Preserve the historical one-token return for ordinary parentheses.  Cache
   the arrow classification in the voice itself, so entering and leaving a
   procedure needs no global-cache maintenance. */
#define YY_LAMBDA_FAST_ORDINARY_PAREN() \
  do { \
    if (LIKELY((currentVoice!=NULL) && \
               (currentVoice->lambda_arrow_state==yyLambdaArrowNo))) \
      return '('; \
    if (LIKELY(yy_hold_char=='(')) \
      return '('; \
    if (yytext_ptr>yy_current_buffer->yy_ch_buf) \
    { \
      const unsigned int previous=(unsigned char)yytext_ptr[-1]; \
      const unsigned int folded=previous | 0x20U; \
      if (LIKELY(((folded-(unsigned int)'a')<=25U) || \
                 ((previous-(unsigned int)'0')<=9U))) \
        return '('; \
    } \
  } while (0)

/* A possible typed lambda always contains a logical ") -> {". Use the
   vectorized byte search on ordinary loop bodies. Only ambiguous bodies need
   the suffix recognizer, which also handles backslash-newline continuations. */
static BOOLEAN yyLambdaBufferMayHaveArrow()
{
  static const size_t limit=1024UL*1024UL;
  if (currentVoice->lambda_arrow_state!=yyLambdaArrowUnknown)
    return currentVoice->lambda_arrow_state==yyLambdaArrowMaybe;
  const char *text=currentVoice->buffer;
  if (text==NULL) return TRUE;
  const char *end=(const char *)memchr(text,'\0',limit);
  BOOLEAN maybe=(end==NULL);
  if (!maybe && memchr(text,'>',(size_t)(end-text))!=NULL)
  {
    unsigned int stage=0;
    for (const char *p=text;p<end;p++)
    {
      const char c=*p;
      if ((c=='\\') && (p+1<end))
      {
        if (p[1]=='\n') { p++; continue; }
        if ((p[1]=='\r')&&(p+2<end)&&(p[2]=='\n')) { p+=2; continue; }
      }
      if ((stage==1 || stage==3) &&
          (c==' ' || c=='\t' || c=='\r' || c=='\n')) continue;
      if ((stage==1)&&(c=='-')) stage=2;
      else if ((stage==2)&&(c=='>')) stage=3;
      else if ((stage==3)&&(c=='{')) { maybe=TRUE; break; }
      else stage=(c==')') ? 1 : 0;
    }
  }
  currentVoice->lambda_arrow_state=maybe ? yyLambdaArrowMaybe : yyLambdaArrowNo;
  return maybe;
}

/* The scanner may be one logical line ahead of the parser. Keep raw lookahead
   separate from the voice input buffer so a probe cannot echo or consume
   subsequent lines. A new voice starts in yyLambdaArrowUnknown, even when
   the allocator reuses an address. */
struct yyLambdaFileWindow
{
  Voice *voice;
  long start;
  size_t count;
  size_t ordinary_begin;
  size_t ordinary_end;
  size_t ordinary_scanned;
  BOOLEAN ordinary_verified;
  size_t after_last_arrow;
  BOOLEAN eof;
  unsigned char data[65536];
};
static yyLambdaFileWindow yyLambdaWindow={0};

static BOOLEAN yyLambdaFillWindow(const long offset) YY_LAMBDA_COLD;
static BOOLEAN yyLambdaFillWindow(const long offset)
{
  FILE *fp=currentVoice->files;
  if ((fp==NULL)||(offset<=0)||feof(fp)||ferror(fp)) return FALSE;
  const int saved_errno=errno;
  const long saved=ftell(fp);
  if ((saved<0)||((saved!=offset)&&(fseek(fp,offset,SEEK_SET)!=0)))
  {
    errno=saved_errno;
    return FALSE;
  }
  yyLambdaFileWindow &w=yyLambdaWindow;
  w.voice=NULL;
  const size_t n=fread(w.data,1,sizeof(w.data),fp);
  const BOOLEAN good=!ferror(fp);
  const BOOLEAN eof=feof(fp);
  if (!good) clearerr(fp);
  const BOOLEAN restored=(fseek(fp,saved,SEEK_SET)==0);
  errno=saved_errno;
  if (!good||!restored) return FALSE;
  w.voice=currentVoice;
  w.start=offset;
  w.count=n;
  w.eof=eof;
  w.ordinary_begin=w.ordinary_end=w.ordinary_scanned=0;
  w.ordinary_verified=FALSE;
  w.after_last_arrow=0;
  if (eof && memchr(w.data,'>',n)!=NULL)
  {
    size_t i=n;
    while (w.data[i-1]!='>') i--;
    w.after_last_arrow=i;
  }
  return TRUE;
}

static BOOLEAN yyLambdaHasWindow(const long offset)
{
  const yyLambdaFileWindow &w=yyLambdaWindow;
  if ((w.voice!=currentVoice)||(offset<w.start)) return FALSE;
  const unsigned long distance=(unsigned long)(offset-w.start);
  return (distance<w.count) || (w.eof && (distance==w.count));
}

/* Before a semicolon, a header needs an arrow or an opening delimiter that
   could hide the semicolon inside a literal, computed name or comment. */
static BOOLEAN yyLambdaSpecialByte(const int c)
{
  return (c=='>')||(c=='/')||(c=='"')||(c=='`')||(c=='#');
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
  yyLambdaFormalIndex,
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

enum yyLambdaStreamPrefix
{
  yyLambdaPlainPrefix,
  yyLambdaEffectfulPrefix,
  yyLambdaTypedPrefix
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
  yyLambdaStreamPrefix stream_prefix;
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
      // Adjacent type and name atoms cannot form a legacy expression.
      if (state->stream_prefix==yyLambdaPlainPrefix)
        state->stream_prefix=yyLambdaTypedPrefix;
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

    if ((state->context==yyLambdaFormalDimension)||(state->context==yyLambdaFormalIndex))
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
        state->return_context=state->context;
        state->context=yyLambdaFormalBacktick;
        state->backtick_is_atom=FALSE;
      }
      else if (c==';') return yyLambdaFormalReject;
      else if (c=='(') state->round_depth++;
      else if (c==')')
      {
        if (state->round_depth==0) return yyLambdaFormalReject;
        state->round_depth--;
        if ((state->context==yyLambdaFormalIndex)&&(state->round_depth==0))
        {
          if (state->square_depth!=0) return yyLambdaFormalReject;
          state->context=yyLambdaFormalTop;
        }
      }
      else if (c=='[') state->square_depth++;
      else if (c==']')
      {
        if ((state->square_depth==0) ||
            ((state->context==yyLambdaFormalDimension) &&
             (state->square_depth==1)&&(state->round_depth!=0)))
          return yyLambdaFormalReject;
        state->square_depth--;
        if ((state->context==yyLambdaFormalDimension)&&(state->square_depth==0))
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
      if (state->stream_prefix==yyLambdaPlainPrefix)
        state->stream_prefix=(!state->qualifier_rhs &&
                              (state->phase==yyLambdaFormalAfterFirstAtom))
                             ? yyLambdaTypedPrefix : yyLambdaEffectfulPrefix;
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
    if (c=='(')
    {
      if ((state->phase!=yyLambdaFormalAfterName) &&
          ((state->phase!=yyLambdaFormalAfterFirstAtom)||state->first_is_alias))
        return yyLambdaFormalReject;
      if (state->stream_prefix==yyLambdaPlainPrefix)
        state->stream_prefix=yyLambdaEffectfulPrefix;
      state->context=yyLambdaFormalIndex;
      state->round_depth=1;
      state->square_depth=0;
      return yyLambdaFormalContinue;
    }
    if (c=='[')
    {
      if (state->phase!=yyLambdaFormalAfterName)
        return yyLambdaFormalReject;
      if (state->stream_prefix==yyLambdaPlainPrefix)
        state->stream_prefix=yyLambdaEffectfulPrefix;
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
