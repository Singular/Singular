/* Private scanner replay and EOF helpers for feReadLine. */
#include "Singular/scanner_lambda.h"

#if defined(__GNUC__) || defined(__clang__)
#if defined(__APPLE__) && defined(__MACH__)
#define FE_COLD_OUTLINE __attribute__((section("__TEXT,__lambda_text"),noinline))
#else
#define FE_COLD_OUTLINE __attribute__((section(".lambda_text"),noinline))
#endif
#else
#define FE_COLD_OUTLINE
#endif

#if defined(__GNUC__) || defined(__clang__)
__attribute__((visibility("hidden")))
#endif
void FE_COLD_OUTLINE feReportPrematureEof()
{
  const char *err;
  switch(yy_noeof)
  {
    case noeof_brace:
    case noeof_block:
      err="{...}";
      break;
    case noeof_asstring:
      err="till `.`";
      break;
    case noeof_string:
      err="string";
      break;
    case noeof_bracket:
      err="(...)";
      break;
    case noeof_procname:
      err="proc";
      break;
    case noeof_comment:
      err="/*...*/";
      break;
    default:
      return;
  }
  Werror("premature end of file while reading %s",err);
}

#undef FE_COLD_OUTLINE

#if defined(__GNUC__) || defined(__clang__)
#if defined(__APPLE__) && defined(__MACH__)
#define FE_REPLAY_COLD \
  __attribute__((section("__TEXT,__lambda_text"),noinline,cold))
#else
#define FE_REPLAY_COLD \
  __attribute__((section(".lambda_text"),noinline,cold))
#endif
#else
#define FE_REPLAY_COLD
#endif

int feReadLine(char *b, int l);

static int FE_REPLAY_COLD
feReplayChunk(const long startfptr, const int count)
{
  yyLambdaReplayLine(startfptr);
  currentVoice->fptr++;
  return count;
}

static int FE_REPLAY_COLD feReplayEnd(char *b, const int l)
{
  yyLambdaReplayFinishInput();
  return feReadLine(b,l);
}

#undef FE_REPLAY_COLD
