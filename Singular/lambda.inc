/* Private typed-lambda implementation, included by ipshell.cc at the
   implementation's established translation-unit position. */

#include "Singular/scanner_lambda.h"

#if defined(__GNUC__) || defined(__clang__)
#if defined(__APPLE__) && defined(__MACH__)
#define II_LAMBDA_OUTLINE __attribute__((section("__TEXT,__lambda_text"),noinline))
#else
#define II_LAMBDA_OUTLINE __attribute__((section(".lambda_text"),noinline))
#endif
#else
#define II_LAMBDA_OUTLINE
#endif

// counter for generated lambda names; unsigned overflow is defined
static unsigned long iiLambdaCount = 0;

static char * II_LAMBDA_OUTLINE iiLambdaProcArgsGrow(
  char *argstr, size_t *allocated, const size_t required)
{
  size_t new_length=*allocated;
  while (new_length<required)
  {
    if (new_length>((size_t)-1)/2)
    {
      new_length=required;
      break;
    }
    new_length*=2;
  }
  char *a=(char *)omAlloc(new_length);
  strcpy(a,argstr);
  omFree((ADDRESS)argstr);
  *allocated=new_length;
  return a;
}

/* This is deliberately separate from iiProcArgs: typed lambdas need robust
   handling of arbitrarily long and malformed lists without changing the
   established procedure parser's common path or layout. */
static char * II_LAMBDA_OUTLINE iiLambdaProcArgs(char *e)
{
  while ((*e==' ') || (*e=='\t') || (*e=='(')) e++;
  if (*e<' ') return omStrDup("");

  BOOLEAN in_args;
  BOOLEAN args_found;
  char *s;
  size_t argstrlen=127;
  char *argstr=(char *)omAlloc(argstrlen);
  *argstr='\0';
  int par=0;
  do
  {
    args_found=FALSE;
    s=e;
    loop
    {
      if ((*s==' ')||(*s=='\t'))
        s++;
      else if ((*s=='\n')&&(*(s+1)==' '))
        s+=2;
      else
        break;
    }
    e=s;
    while ((*e!=',') && ((par!=0) || (*e!=')')) && (*e!='\0'))
    {
      if (*e=='(') par++;
      else if (*e==')') par--;
      args_found=args_found || (*e>' ');
      e++;
    }
    in_args=(*e==',');
    if (args_found)
    {
      *e='\0';
      const size_t used=strlen(argstr);
      const size_t text_len=strlen(s);
      if (text_len+13>argstrlen-used)
        argstr=iiLambdaProcArgsGrow(argstr,&argstrlen,
                                    used+text_len+13);
      if (strncmp(s,"alias ",6)!=0) strcat(argstr,"parameter ");
      strcat(argstr,s);
      strcat(argstr,"; ");
    }
    else if (in_args)
    {
      const size_t used=strlen(argstr);
      const size_t required=used+sizeof("parameter ; ");
      if (required>argstrlen)
        argstr=iiLambdaProcArgsGrow(argstr,&argstrlen,required);
      strcat(argstr,"parameter ; ");
    }
    if (in_args) e++;
  } while (in_args);
  return argstr;
}

#if defined(__GNUC__) || defined(__clang__)
BOOLEAN iiARROWparams(leftv, char *, char *)
  __attribute__((visibility("hidden")));
#endif

BOOLEAN II_LAMBDA_OUTLINE iiARROWparams(leftv r, char* params, char *s)
{
  // params: e.g. "int x, def y" (as delivered by the scanner, proc-style)
  //         or "" for the zero-parameter case () -> { ... }
  const size_t params_len=(params==NULL) ? 0 : strlen(params);
  const size_t shown_params=(params_len>512) ? 512 : params_len;
  const size_t name_len=shown_params+80;
  char *name=(char*)omAlloc(name_len);
  // Build the diagnostic name before iiProcArgs separates params in-place.
  if (params_len==0)
    snprintf(name,name_len,"lambda%lu(line %d)",++iiLambdaCount,yylineno);
  else
    snprintf(name,name_len,"lambda%lu(%.*s%s)(line %d)",++iiLambdaCount,
             (int)shown_params,params,(shown_params<params_len) ? "..." : "",
             yylineno);

  size_t end_s=strlen(s);
  while ((end_s>0) && ((s[end_s]<=' ')||(s[end_s]==';'))) end_s--;
  s[end_s+1]='\0';
  char *args;
  if (params_len==0)
    args=omStrDup("");
  else
  {
    char *args_start=params;
    // A parameter list may start on the line after the opening parenthesis.
    while ((*args_start!='\0')&&(*args_start<=' ')) args_start++;
    args=iiLambdaProcArgs(args_start);
  }
  size_t len=strlen(args)+strlen(s)+30;
  char *ss=(char*)omAlloc(len);
  // use a short generated name: the procname is only used for
  // diagnostics, and embedding the whole block text made it
  // arbitrarily large (> OM_MAX_BLOCK_SIZE strings are served by
  // malloc, not from an omalloc bin page)
  // use the body unchanged and append return();
  // (like proccmd does; an earlier explicit return(..) wins,
  //  otherwise the lambda returns NONE)
  // the return() must start on a new line: the body may end
  // within a // comment, which would otherwise comment it out
  snprintf(ss,len,"%s\n%s\n;return();\n",args,s);
  omFree(args);
  r->Init();
  // now produce procinfo for PROC_CMD:
  r->data = (void *)omAlloc0Bin(procinfo_bin);
  procinfov pi=(procinfo *)r->data;
  /* The bin allocation is already zeroed.  name_len is capped below
     OM_MAX_BLOCK_SIZE, so transfer the existing bin allocation instead of
     duplicating and immediately freeing it. */
  pi->libname=omStrDup("");
  pi->procname=name;
  pi->language=LANG_SINGULAR;
  pi->ref=1;
  pi->data.s.body=ss;
  yyLambdaPendingParams=NULL;
  omFree((ADDRESS)params);
  r->rtyp=PROC_CMD;
  return FALSE;
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((visibility("hidden")))
#endif
BOOLEAN iiARROWlegacy(leftv r, char* a, char *s);

BOOLEAN II_LAMBDA_OUTLINE iiARROW(leftv r, char* a, char *s)
{
  if (UNLIKELY((a!=NULL)&&(a==yyLambdaPendingParams)))
    return iiARROWparams(r,a,s);
  return iiARROWlegacy(r,a,s);
}

#undef II_LAMBDA_OUTLINE
