#ifndef SINGULAR_SCANNER_LAMBDA_H
#define SINGULAR_SCANNER_LAMBDA_H
/****************************************
*  Computer Algebra System SINGULAR     *
****************************************/
/* Private interface between the scanner, voice input, and lambda builder. */

#if defined(__GNUC__) || defined(__clang__)
extern char *yyLambdaPendingParams
  __attribute__((visibility("hidden")));
void yyLambdaReplayLine(long offset)
  __attribute__((visibility("hidden")));
void yyLambdaReplayFinishInput()
  __attribute__((visibility("hidden")));
#else
extern char *yyLambdaPendingParams;
void yyLambdaReplayLine(long offset);
void yyLambdaReplayFinishInput();
#endif

#endif
