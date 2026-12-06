/*
 * Private implementation for parameter-list lambda scanning.
 *
 * This part is included after the generated Flex scanner at the same compiled
 * position as the original implementation.
 */

/* File refills do not follow Flex token boundaries. Check the bytes Flex
   already has and the unconsumed part of the current logical line as well. */
static BOOLEAN yyLambdaBufferedCandidate(const BOOLEAN arrows_only)
{
  const char *p=yy_c_buf_p;
  const char *end=&yy_current_buffer->yy_ch_buf[yy_n_chars];
  if (p<end)
  {
    if (arrows_only)
    {
      if ((yy_hold_char=='>') || (memchr(p+1,'>',(size_t)(end-p-1))!=NULL))
        return TRUE;
    }
    else
    {
      if (yyLambdaSpecialByte((unsigned char)yy_hold_char)) return TRUE;
      while (++p<end) if (yyLambdaSpecialByte((unsigned char)*p)) return TRUE;
    }
  }
  const char *voice=yyLambdaVoiceSuffix();
  if (voice==NULL) return FALSE;
  if (arrows_only) return strchr(voice,'>')!=NULL;
  return strpbrk(voice,">/\"`#")!=NULL;
}

static BOOLEAN yyLambdaFileMayHaveArrow() YY_LAMBDA_COLD;
static BOOLEAN yyLambdaFileMayHaveArrow()
{
  const long offset=currentVoice->ftellptr;
  if (offset<=0) return TRUE;
  yyLambdaFileWindow &w=yyLambdaWindow;
  if (currentVoice->lambda_arrow_state==yyLambdaArrowUnknown)
  {
    w.voice=NULL;
    currentVoice->lambda_arrow_state=yyLambdaArrowMaybe;
  }
  if (!yyLambdaHasWindow(offset) && !yyLambdaFillWindow(offset)) return TRUE;
  const size_t pos=(size_t)(offset-w.start);
  if (w.eof && (pos>=w.after_last_arrow))
  {
    if (yyLambdaBufferedCandidate(TRUE)) return TRUE;
    currentVoice->lambda_arrow_state=yyLambdaArrowNo;
    return FALSE;
  }

  /* Certify as many adjacent ordinary statements as possible with one scan.
     A header crossing the window, or entering a comment/string, always gets
     the full probe. This bounds up-front I/O independently of file size. */
  if ((pos<w.ordinary_begin)||(pos>=w.ordinary_scanned))
  {
    w.ordinary_begin=w.ordinary_end=pos;
    w.ordinary_verified=FALSE;
    w.ordinary_scanned=w.count;
    for (size_t i=pos;i<w.count;i++)
    {
      const int c=w.data[i];
      if (yyLambdaSpecialByte(c)) { w.ordinary_scanned=i+1; break; }
      if (c==';') w.ordinary_end=i+1;
    }
  }
  if (pos>=w.ordinary_end) return TRUE;
  if (!w.ordinary_verified)
  {
    if (yyLambdaBufferedCandidate(FALSE)) return TRUE;
    /* This opening and all input through ordinary_end are now known to
       contain no arrow or protected text. Later openings inside the same
       interval can return immediately. */
    w.ordinary_begin=pos;
    w.ordinary_verified=TRUE;
  }
  return FALSE;
}


static int
yyLambdaOpeningParenToken(YYSTYPE *lvalp)
{
  if (yytext_ptr>yy_current_buffer->yy_ch_buf)
  {
    const unsigned int previous=(unsigned char)yytext_ptr[-1];
    if (LIKELY((previous==(unsigned int)'@') ||
               (previous==(unsigned int)'\'') ||
               (previous==(unsigned int)'_') ||
               (previous==(unsigned int)')') ||
               (previous==(unsigned int)']')))
      return '(';
  }

  if ((yy_current_buffer->yy_fill_buffer!=0) && (currentVoice!=NULL))
  {
    if ((currentVoice->sw==BI_file) && !yyLambdaFileMayHaveArrow()) return '(';
    if ((currentVoice->sw==BI_buffer) && (currentVoice->typ==BT_break) &&
        !yyLambdaBufferMayHaveArrow()) return '(';
  }

  const int lambda_token=yyLambdaParamToken(lvalp);
  return (lambda_token!=0) ? lambda_token : '(';
}

/* A loop body is immutable across iterations. Flex can split a block
   comment at a ')' or ';' inside it. If its pending bytes match the source,
   inspect the complete comment there before starting the formal parser. */
static BOOLEAN yyLambdaCommentBeforeOperator(const char *comment, const char *end)
{
  if ((currentVoice==NULL)||(currentVoice->sw!=BI_buffer)||
      (currentVoice->typ!=BT_break)||(yy_current_buffer->yy_fill_buffer==0))
    return FALSE;
  const char *suffix=yyLambdaVoiceSuffix();
  const size_t count=(size_t)(end-comment);
  if ((suffix==NULL)||((size_t)currentVoice->fptr<count)||
      (memcmp(suffix-count,comment,count)!=0)) return FALSE;
  const char *close=strstr(suffix-count+2,"*/");
  if (close==NULL) return FALSE;
  const char *next=close+2;
  while (yyLambdaAsciiWhitespace((unsigned char)*next)) next++;
  return (*next!='\0') && (strchr("+-*%^&|=<>!",*next)!=NULL);
}

static int
yyLambdaParamToken(YYSTYPE *lvalp)
{
  char *probe=yy_c_buf_p;
  char *probe_end=&yy_current_buffer->yy_ch_buf[yy_n_chars];
  int probe_char=EOF;

  if (probe<probe_end)
  {
    probe_char=(unsigned char)yy_hold_char;
    /* Most parenthesized expressions can be
       decided from their first byte.  Return before
       setting up any lookahead state for bytes that
       cannot begin a formal fragment. */
    if (!yyLambdaAsciiWhitespace(probe_char) &&
        !yyLambdaIdentifierStart(probe_char) &&
        (probe_char!=')') && (probe_char!=',') &&
        (probe_char!='`') && (probe_char!='#') &&
        (probe_char!='/'))
      return 0;
    if ((probe_char==')') &&
        (probe+1<probe_end) &&
        !yyLambdaAsciiWhitespace(
          (unsigned char)probe[1]) &&
        (probe[1]!='-'))
      return 0;
  }

  char *lambda_close=NULL;

  if (probe<probe_end)
  {
    while ((probe_char==' ')||(probe_char=='\t')||
           (probe_char=='\r')||(probe_char=='\n'))
    {
      probe++;
      if (probe>=probe_end) break;
      probe_char=(unsigned char)*probe;
    }
  }

  /* A single identifier in parentheses is a very
     common hot path (including generated for-loop
     conditions and bodies).  If the already
     buffered suffix cannot start "-> {", avoid
     speculative input altogether. */
  const BOOLEAN identifier_prefix=
    (probe<probe_end) &&
    yyLambdaIdentifierStart(probe_char);
  if (identifier_prefix && (probe+1<probe_end))
  {
    const int second=(unsigned char)probe[1];
    if (second==')')
      lambda_close=probe+1;
    else if (!yyLambdaIdentifierChar(second) &&
             !yyLambdaAsciiWhitespace(second) &&
             (second!=',') && (second!=':') &&
             (second!='[') && (second!='(') &&
             (second!='`') && (second!='#') &&
             (second!='/'))
      return 0;
  }
  if (identifier_prefix && (lambda_close==NULL))
  {
    char *identifier=probe+1;
    while ((identifier<probe_end) &&
           yyLambdaIdentifierChar(
             (unsigned char)*identifier))
      identifier++;
    while ((identifier<probe_end) &&
           yyLambdaAsciiWhitespace(
             (unsigned char)*identifier))
      identifier++;
    if ((identifier<probe_end) &&
        (*identifier==')'))
      lambda_close=identifier;
    else if (identifier<probe_end)
    {
      const char next=*identifier;
      if (next=='/')
      {
        if ((identifier+1<probe_end) && (identifier[1]=='*') &&
            yyLambdaCommentBeforeOperator(identifier,probe_end))
          return 0;
        if ((identifier+1<probe_end) &&
            (identifier[1]!='/') &&
            (identifier[1]!='*'))
          return 0;
      }
      else if (next==':')
      {
        if ((identifier+1<probe_end) &&
            (identifier[1]!=':'))
          return 0;
      }
      else if ((next!=',') && (next!='`') &&
               (next!='#') && (next!='[') && (next!='(') &&
               !yyLambdaIdentifierStart(next))
        return 0;
    }
  }

  /* Once obvious identifier expressions have been
     rejected, locate a close in ordinary lists with
     a minimal scan.  Parentheses, dimensions,
     comments, strings, and computed names fall back
     to the complete formal-state machine. */
  if ((lambda_close==NULL) &&
      (probe<probe_end))
  {
    char *simple=probe;
    int simple_char=probe_char;
    while (simple<probe_end)
    {
      if (simple_char==')')
      {
        lambda_close=simple;
        break;
      }
      if ((simple_char=='(') || (simple_char=='[') ||
          (simple_char=='/') || (simple_char=='"') ||
          (simple_char=='`') || (simple_char=='#'))
        break;
      simple++;
      if (simple<probe_end)
        simple_char=(unsigned char)*simple;
    }
  }

  if ((!identifier_prefix) &&
      (lambda_close==NULL) &&
           (probe<probe_end))
  {
    /* Reject ordinary parenthesized expressions
       from the first buffered byte whenever it
       cannot begin a formal parameter.  A slash is
       only ambiguous at the buffer boundary or
       when it starts a comment. */
    if (probe_char==')')
      lambda_close=probe;
    else if (probe_char=='/')
    {
      if ((probe+1<probe_end) &&
          (probe[1]!='/') && (probe[1]!='*'))
        return 0;
    }
    else if ((probe_char!=')') &&
             (probe_char!=',') &&
             (probe_char!='`') &&
             (probe_char!='#'))
      return 0;
  }

  /* A complete one-line header already present in flex's buffer can be
     validated and consumed in one pass.  The general probe/consume path
     below is still required for buffer boundaries, multiline headers and
     sources whose input state has to be captured for replay. */
  if (lambda_close!=NULL)
  {
    const char *opening_brace=lambda_close+1;
    BOOLEAN one_line=TRUE;
    while ((opening_brace<probe_end) &&
           yyLambdaAsciiWhitespace((unsigned char)*opening_brace))
    {
      if ((*opening_brace=='\n') || (*opening_brace=='\r'))
        one_line=FALSE;
      opening_brace++;
    }
    if (one_line && (opening_brace+1<probe_end) &&
        (opening_brace[0]=='-') && (opening_brace[1]=='>'))
    {
      opening_brace+=2;
      while ((opening_brace<probe_end) &&
             yyLambdaAsciiWhitespace((unsigned char)*opening_brace))
      {
        if ((*opening_brace=='\n') || (*opening_brace=='\r'))
          one_line=FALSE;
        opening_brace++;
      }
      if (one_line && (opening_brace<probe_end) &&
          (*opening_brace=='{'))
      {
        yyLambdaFormalState formal;
        yyLambdaFormalResult formal_result=yyLambdaFormalContinue;
        const char *formal_pos=probe;
        yyLambdaFormalInit(&formal);
        while ((formal_pos<=lambda_close) &&
               (formal_result==yyLambdaFormalContinue))
        {
          const int formal_char=(formal_pos==probe)
                                ? probe_char
                                : (unsigned char)*formal_pos;
          if ((formal_char=='\n') || (formal_char=='\r'))
            one_line=FALSE;
          formal_result=yyLambdaFormalFeed(&formal,formal_char);
          formal_pos++;
        }
        if (one_line && (formal_result==yyLambdaFormalClose) &&
            (formal_pos==lambda_close+1))
        {
          const size_t param_len=
            (size_t)(lambda_close-(yytext_ptr+1));
          *yy_c_buf_p=yy_hold_char;
          if (yyLambdaPendingParams!=NULL)
            omFree((ADDRESS)yyLambdaPendingParams);
          lvalp->name=(char *)omAlloc(param_len+1);
          if (param_len>0)
            memcpy(lvalp->name,yytext_ptr+1,param_len);
          lvalp->name[param_len]='\0';
          yyLambdaPendingParams=lvalp->name;

          /* Match the state produced by reading through the opening brace,
             then expose a synthetic arrow to the established production. */
          yy_c_buf_p=(char *)opening_brace+1;
          yy_hold_char=*yy_c_buf_p;
          *yy_c_buf_p='\0';
          yyLambdaLeaveOpeningBrace();
          unput('>');
          unput('-');
          return UNKNOWN_IDENT;
        }
      }
    }
  }

  if (lambda_close!=NULL)
  {
    const char *suffix=lambda_close+1;
    /* A non-whitespace byte other than '-' cannot
       start an arrow.  Keep this overwhelmingly
       common proc-call/expression path inline. */
    if ((suffix<probe_end) &&
        !yyLambdaAsciiWhitespace(
          (unsigned char)*suffix) &&
        (*suffix!='-'))
      return 0;
    else
    {
      const char *voice_suffix=
        (yy_current_buffer->yy_fill_buffer!=0)
        ? yyLambdaVoiceSuffix() : NULL;
      if ((suffix==probe_end) &&
          (voice_suffix!=NULL))
      {
        const char *voice=voice_suffix;
        while ((*voice!='\0') &&
               yyLambdaAsciiWhitespace(
                 (unsigned char)*voice))
          voice++;
        if ((*voice!='\0') && (*voice!='-'))
          return 0;
      }
      if (yyLambdaClassifySuffix(suffix,probe_end,
                                 voice_suffix)==
          yyLambdaSuffixReject)
        return 0;
    }
  }

  const yyLambdaProbeResult lambda_probe=
    yyLambdaProbe();

  if ((lambda_probe==yyLambdaProbeMatch) ||
      (lambda_probe==yyLambdaProbeUnavailable))
  {
    int c=EOF;
    yyLambdaFormalState formal;
    yyLambdaFormalResult formal_result=
      yyLambdaFormalContinue;
    size_t param_len=0;
    const BOOLEAN capture=
      (lambda_probe==yyLambdaProbeUnavailable);
    yyLambdaFormalInit(&formal);
    if (capture) yyLambdaCaptureBegin();

  /* A seekable or in-memory source was already
     classified without side effects.  For a
     non-seekable source that crosses the current
     buffer, capture the line-state changes while
     flex preserves the speculative bytes. */
  while (formal_result==yyLambdaFormalContinue)
  {
    c=capture ? yyLambdaCaptureInput(&formal)
              : yyLambdaInput();
    if (c==EOF) break;
    formal_result=yyLambdaFormalFeed(&formal,c);
  }

  if ((c!=EOF)&&
      (formal_result==yyLambdaFormalClose))
  {
    param_len=(size_t)(yy_c_buf_p-yytext_ptr-2);
    do
    {
      c=capture ? yyLambdaCaptureInput(&formal)
                : yyLambdaInput();
    }
    while ((c==' ')||(c=='\t')||(c=='\r')||(c=='\n'));
    if (c=='-')
      c=capture ? yyLambdaCaptureInput(&formal)
                : yyLambdaInput();
    else c=EOF;
    if (c=='>')
      c=capture ? yyLambdaCaptureInput(&formal)
                : yyLambdaInput();
    else c=EOF;
    while ((c==' ')||(c=='\t')||(c=='\r')||(c=='\n'))
      c=capture ? yyLambdaCaptureInput(&formal)
                : yyLambdaInput();
    if (c=='{')
    {
      if (yyLambdaPendingParams!=NULL)
        omFree((ADDRESS)yyLambdaPendingParams);
      lvalp->name=(char *)omAlloc(param_len+1);
      if (param_len>0)
        memcpy(lvalp->name,yytext_ptr+1,param_len);
      lvalp->name[param_len]='\0';
      yyLambdaPendingParams=lvalp->name;
      if (capture) yyLambdaCaptureDiscard();
      yyLambdaLeaveOpeningBrace();
      /* Feed the existing extendedid ARROW BLOCKTOK production.  The input
         arrow has already been consumed, so put back a synthetic one before
         the opening brace left by yyLambdaLeaveOpeningBrace(). */
      unput('>');
      unput('-');
      return UNKNOWN_IDENT;
    }
  }
    if (capture)
      yyLambdaCaptureReplay();
    else
      yyLambdaRewind();
  }
  return 0;
}

struct yyLambdaLineEvent
{
  size_t offset;
  int lineno;
  char linebuf[80];
};

struct yyLambdaCaptureState
{
  yyLambdaLineEvent *events;
  size_t event_count;
  size_t event_capacity;
  size_t offset;
  int start_lineno;
  int last_lineno;
  char start_linebuf[80];
  char last_linebuf[80];
  BOOLEAN active;
  BOOLEAN end_of_line;
};

struct yyLambdaReplayState
{
  Voice *voice;
  char *replay_buffer;
  char *saved_buffer;
  long saved_fptr;
  int saved_buff_size;
  feBufferInputs saved_sw;
  yyLambdaLineEvent *events;
  size_t event_count;
  size_t next_event;
  yyLambdaReplayState *next;
};

static yyLambdaCaptureState yyLambdaCapture={0};

static void yyLambdaSetLineState(const int line, const char *linebuf)
{
  yylineno=line;
  memcpy(my_yylinebuf,linebuf,sizeof(my_yylinebuf));
}

static void yyLambdaCaptureAddEvent(const size_t offset)
{
  if (yyLambdaCapture.event_count==yyLambdaCapture.event_capacity)
  {
    const size_t old_capacity=yyLambdaCapture.event_capacity;
    const size_t new_capacity=(old_capacity==0) ? 8 : old_capacity*2;
    const size_t old_size=old_capacity*sizeof(yyLambdaLineEvent);
    const size_t new_size=new_capacity*sizeof(yyLambdaLineEvent);
    if (yyLambdaCapture.events==NULL)
      yyLambdaCapture.events=(yyLambdaLineEvent *)omAlloc(new_size);
    else
      yyLambdaCapture.events=(yyLambdaLineEvent *)
        omReallocSize(yyLambdaCapture.events,old_size,new_size);
    yyLambdaCapture.event_capacity=new_capacity;
  }
  yyLambdaLineEvent *event=
    &yyLambdaCapture.events[yyLambdaCapture.event_count++];
  event->offset=offset;
  event->lineno=yylineno;
  memcpy(event->linebuf,my_yylinebuf,sizeof(event->linebuf));
}

static void yyLambdaCaptureBegin()
{
  if (yyLambdaCapture.events!=NULL)
    omFree((ADDRESS)yyLambdaCapture.events);
  memset(&yyLambdaCapture,0,sizeof(yyLambdaCapture));
  yyLambdaCapture.start_lineno=yylineno;
  yyLambdaCapture.last_lineno=yylineno;
  memcpy(yyLambdaCapture.start_linebuf,my_yylinebuf,
         sizeof(yyLambdaCapture.start_linebuf));
  memcpy(yyLambdaCapture.last_linebuf,my_yylinebuf,
         sizeof(yyLambdaCapture.last_linebuf));
  yyLambdaCapture.active=TRUE;
}

static int yyLambdaCaptureInput(const yyLambdaFormalState *formal)
{
  if (yyLambdaCapture.end_of_line && (formal->stream_prefix==yyLambdaEffectfulPrefix))
    return EOF;
  const size_t offset=yyLambdaCapture.offset;
  const int c=yyLambdaInput();
  yyLambdaCapture.end_of_line=(c=='\n');

  /* Input-boundary replay applies an older replay's line event before
     returning the corresponding bytes, so the state observed here is final. */
  if ((yylineno!=yyLambdaCapture.last_lineno) ||
      (memcmp(my_yylinebuf,yyLambdaCapture.last_linebuf,
              sizeof(yyLambdaCapture.last_linebuf))!=0))
  {
    yyLambdaCaptureAddEvent(offset);
    yyLambdaCapture.last_lineno=yylineno;
    memcpy(yyLambdaCapture.last_linebuf,my_yylinebuf,
           sizeof(yyLambdaCapture.last_linebuf));
  }
  if (c!=EOF)
    yyLambdaCapture.offset++;
  return c;
}

static void yyLambdaCaptureDiscard()
{
  if (yyLambdaCapture.events!=NULL)
    omFree((ADDRESS)yyLambdaCapture.events);
  memset(&yyLambdaCapture,0,sizeof(yyLambdaCapture));
}

static void yyLambdaCaptureReplay()
{
  if (!yyLambdaCapture.active)
  {
    yyLambdaRewind();
    return;
  }

  *yy_c_buf_p=yy_hold_char;
  YY_BUFFER_STATE old_buffer=YY_CURRENT_BUFFER;
  char *first=yytext_ptr+1;
  char *last=old_buffer->yy_ch_buf+yy_n_chars;
  const size_t replay_length=(last>=first) ? (size_t)(last-first) : 0;
  if (replay_length>(size_t)INT_MAX)
    YY_FATAL_ERROR("lambda replay buffer exceeds flex's integer limit");

  if (replay_length==0)
  {
    yyLambdaCaptureDiscard();
    yyLambdaRewind();
    return;
  }

  char *replay_text=(char *)omAlloc(replay_length+1);
  memcpy(replay_text,first,replay_length);
  replay_text[replay_length]='\0';

  yyLambdaReplayState *replay=(yyLambdaReplayState *)
    omAlloc0(sizeof(yyLambdaReplayState));
  replay->voice=currentVoice;
  replay->replay_buffer=replay_text;
  replay->saved_buffer=currentVoice->buffer;
  replay->saved_fptr=currentVoice->fptr;
  replay->saved_buff_size=currentVoice->buff_size;
  replay->saved_sw=currentVoice->sw;
  replay->events=yyLambdaCapture.events;
  replay->event_count=yyLambdaCapture.event_count;
  replay->next=yyLambdaReplays;
  yyLambdaReplays=replay;

  currentVoice->buffer=replay_text;
  currentVoice->fptr=0;
  currentVoice->buff_size=(int)replay_length+1;
  currentVoice->sw=BI_replay;

  /* The underlying voice has advanced through the copied bytes.  Refill the
     existing flex buffer from the replay text, then restore that voice in
     feReadLine when the replay is exhausted.  Keeping one flex buffer makes
     manual yyinput() scans safe across this boundary. */
  yy_flush_buffer(old_buffer);
  yyLambdaSetLineState(yyLambdaCapture.start_lineno,
                       yyLambdaCapture.start_linebuf);
  yyLambdaCapture.events=NULL;
  memset(&yyLambdaCapture,0,sizeof(yyLambdaCapture));
}

static void yyLambdaErrorUserAction()
{
  /* Horizontal whitespace is grouped for throughput.  Preserve the old
     one-byte recovery diagnostic. */
  const BOOLEAN one_space=(yyleng>1)&&(*yytext==' ');
  const char saved=one_space ? yytext[1] : '\0';
  if (one_space) yytext[1]='\0';
  Print("   skipping text from `%s`",yytext);
  if (one_space) yytext[1]=saved;
  inerror=2;
}

void yyLambdaReplayLine(long offset)
{
  yyLambdaReplayState *replay=yyLambdaReplays;
  if ((replay==NULL)||(replay->voice!=currentVoice)) return;
  while ((replay->next_event<replay->event_count) &&
         (replay->events[replay->next_event].offset<=(size_t)offset))
  {
    const yyLambdaLineEvent *event=
      &replay->events[replay->next_event++];
    yyLambdaSetLineState(event->lineno,event->linebuf);
  }
  if ((replay->events!=NULL)&&
      (replay->next_event==replay->event_count))
  {
    omFree((ADDRESS)replay->events);
    replay->events=NULL;
  }
}

void yyLambdaReplayFinishInput()
{
  yyLambdaReplayState *replay=yyLambdaReplays;
  if ((replay==NULL)||(replay->voice!=currentVoice)) return;
  yyLambdaReplays=replay->next;
  currentVoice->buffer=replay->saved_buffer;
  currentVoice->fptr=replay->saved_fptr;
  currentVoice->buff_size=replay->saved_buff_size;
  currentVoice->sw=replay->saved_sw;
  if (replay->replay_buffer!=NULL)
    omFree((ADDRESS)replay->replay_buffer);
  if (replay->events!=NULL) omFree((ADDRESS)replay->events);
  omFree((ADDRESS)replay);
}

static void yyLambdaReplayDiscardAll()
{
  while (yyLambdaReplays!=NULL)
  {
    yyLambdaReplayState *replay=yyLambdaReplays;
    yyLambdaReplays=replay->next;
    if ((replay->voice==currentVoice) &&
        (currentVoice->buffer==replay->replay_buffer))
    {
      currentVoice->buffer=replay->saved_buffer;
      currentVoice->fptr=replay->saved_fptr;
      currentVoice->buff_size=replay->saved_buff_size;
      currentVoice->sw=replay->saved_sw;
    }
    if (replay->replay_buffer!=NULL)
      omFree((ADDRESS)replay->replay_buffer);
    if (replay->events!=NULL) omFree((ADDRESS)replay->events);
    omFree((ADDRESS)replay);
  }
}

static int yyLambdaTrackedInput()
{
  return yyinput();
}

static void yyLambdaSkipBlockComment()
{
  BOOLEAN previous_star=FALSE;
  for (;;)
  {
    *yy_c_buf_p=yy_hold_char;
    char *pos=yy_c_buf_p;
    char *end=&yy_current_buffer->yy_ch_buf[yy_n_chars];

    if (previous_star && (pos<end))
    {
      if (*pos=='/')
      {
        pos++;
        yy_c_buf_p=pos;
        yy_hold_char=*pos;
        *pos='\0';
        return;
      }
      previous_star=FALSE;
    }

    while (pos<end)
    {
      const char *found=(const char *)memchr(pos,'*',(size_t)(end-pos));
      if (found==NULL)
      {
        pos=end;
        break;
      }
      char *star=(char *)found;
      if (star+1<end)
      {
        if (star[1]=='/')
        {
          pos=star+2;
          yy_c_buf_p=pos;
          yy_hold_char=*pos;
          *pos='\0';
          return;
        }
        pos=star+1;
      }
      else
      {
        pos=end;
        previous_star=TRUE;
      }
    }

    yy_c_buf_p=pos;
    yy_hold_char=*pos;
    *pos='\0';
    const int c=yyLambdaTrackedInput();
    if (c==EOF) return;
    if (previous_star && (c=='/')) return;
    previous_star=(c=='*');
  }
}

struct yyLambdaProbeReader
{
  const char *flex_first;
  const char *flex_pos;
  const char *flex_end;
  const char *voice_pos;
  int input_kind;
  long file_offset;
  yyLambdaProbeResult exhaustion;
};

/* Advance over state-preserving runs in the current contiguous source span.
   The first flex byte is special because flex stores it in yy_hold_char; it is
   deliberately left to yyLambdaProbeNext.  Terminators that change formal
   state are likewise left for yyLambdaFormalFeed. */
static yyLambdaFormalResult
yyLambdaProbeSkipFormal(yyLambdaProbeReader *reader,
                        yyLambdaFormalState *state)
{
  const char *pos;
  const char *end=NULL;
  BOOLEAN in_voice=FALSE;

  if (reader->flex_pos<reader->flex_end)
  {
    if (reader->flex_pos==reader->flex_first)
      return yyLambdaFormalContinue;
    pos=reader->flex_pos;
    end=reader->flex_end;
  }
  else
  {
    if ((yy_current_buffer->yy_fill_buffer==0) ||
        (reader->voice_pos==NULL) || (*reader->voice_pos=='\0'))
      return yyLambdaFormalContinue;
    pos=reader->voice_pos;
    in_voice=TRUE;
  }

  const char *start=pos;
  if (state->lex_state==yyLambdaFormalWord)
  {
    while ((in_voice ? (*pos!='\0') : (pos<end)) &&
           yyLambdaIdentifierChar((unsigned char)*pos))
    {
      if (!yyLambdaFormalWordByte(state,(unsigned char)*pos))
        return yyLambdaFormalReject;
      pos++;
    }
  }
  else if (state->lex_state==yyLambdaFormalNormal)
  {
    while ((in_voice ? (*pos!='\0') : (pos<end)) &&
           yyLambdaAsciiWhitespace((unsigned char)*pos))
      pos++;
  }
  else if (state->lex_state==yyLambdaFormalLineComment)
  {
    /* Leave the newline so FormalFeed can return to normal state. */
    if (in_voice)
    {
      const char *newline=strchr(pos,'\n');
      pos=(newline==NULL) ? pos+strlen(pos) : newline;
    }
    else
    {
      const char *newline=(const char *)memchr(pos,'\n',(size_t)(end-pos));
      pos=(newline==NULL) ? end : (const char *)newline;
    }
  }
  else if ((state->lex_state==yyLambdaFormalBlockComment) &&
           (state->block_previous!='*'))
  {
    /* Leave every star so FormalFeed can recognize the closing star-slash. */
    if (in_voice)
    {
      const char *star=strchr(pos,'*');
      pos=(star==NULL) ? pos+strlen(pos) : star;
    }
    else
    {
      const char *star=(const char *)memchr(pos,'*',(size_t)(end-pos));
      pos=(star==NULL) ? end : (const char *)star;
    }
    if (pos>start) state->block_previous=(unsigned char)pos[-1];
  }

  if (pos==start) return yyLambdaFormalContinue;
  if (in_voice) reader->voice_pos=pos;
  else reader->flex_pos=pos;
  return yyLambdaFormalContinue;
}

static int yyLambdaProbeFileByte(yyLambdaProbeReader *reader)
{
  const long offset=reader->file_offset;
  if (!yyLambdaHasWindow(offset) && !yyLambdaFillWindow(offset))
  {
    reader->exhaustion=yyLambdaProbeUnavailable;
    return EOF;
  }
  const size_t pos=(size_t)(offset-yyLambdaWindow.start);
  if ((pos>=yyLambdaWindow.count)||(offset==LONG_MAX))
  {
    reader->exhaustion=yyLambdaProbeNoMatch;
    return EOF;
  }
  reader->file_offset++;
  return yyLambdaWindow.data[pos];
}

static int yyLambdaProbeNext(yyLambdaProbeReader *reader) YY_LAMBDA_OUTLINE;
static int yyLambdaProbeNext(yyLambdaProbeReader *reader)
{
  if (reader->flex_pos<reader->flex_end)
  {
    const int c=(reader->flex_pos==reader->flex_first)
                ? (unsigned char)yy_hold_char
                : (unsigned char)*reader->flex_pos;
    reader->flex_pos++;
    return c;
  }

  /* A flex scan buffer is self-contained.  Falling through to the active
     voice here could splice an unrelated parent voice onto yy_scan_* input. */
  if (yy_current_buffer->yy_fill_buffer==0)
  {
    reader->exhaustion=yyLambdaProbeNoMatch;
    return EOF;
  }

  if ((reader->voice_pos!=NULL)&&(*reader->voice_pos!='\0'))
    return (unsigned char)*reader->voice_pos++;

  if ((reader->input_kind==BI_file) && (reader->file_offset>0))
  {
    for (;;)
    {
      const int c=yyLambdaProbeFileByte(reader);
      if (c!='\\') return c;
      const int next=yyLambdaProbeFileByte(reader);
      if (next=='\n') continue;
      if (next!=EOF) reader->file_offset--;
      return c;
    }
  }

  reader->exhaustion=(reader->input_kind==BI_buffer)
                     ? yyLambdaProbeNoMatch : yyLambdaProbeUnavailable;
  return EOF;
}

static yyLambdaProbeResult yyLambdaProbe()
{
  yyLambdaProbeReader reader;
  reader.flex_first=yy_c_buf_p;
  reader.flex_pos=yy_c_buf_p;
  reader.flex_end=&yy_current_buffer->yy_ch_buf[yy_n_chars];
  reader.voice_pos=NULL;
  reader.input_kind=0;
  reader.file_offset=-1;
  reader.exhaustion=yyLambdaProbeUnavailable;

  if (currentVoice!=NULL)
  {
    reader.voice_pos=yyLambdaVoiceSuffix();
    reader.input_kind=currentVoice->sw;
    reader.file_offset=currentVoice->ftellptr;
  }

  yyLambdaProbeResult result=yyLambdaProbeNoMatch;
  yyLambdaFormalState formal;
  yyLambdaFormalResult formal_result=yyLambdaFormalContinue;
  int c;
  yyLambdaFormalInit(&formal);

  while (formal_result==yyLambdaFormalContinue)
  {
    formal_result=yyLambdaProbeSkipFormal(&reader,&formal);
    if (formal_result==yyLambdaFormalReject) break;
    c=yyLambdaProbeNext(&reader);
    if (c==EOF)
    {
      result=reader.exhaustion;
      goto probe_done;
    }
    formal_result=yyLambdaFormalFeed(&formal,c);
  }
  if (formal_result==yyLambdaFormalReject) goto probe_done;

  do
  {
    c=yyLambdaProbeNext(&reader);
    if (c==EOF)
    {
      result=reader.exhaustion;
      goto probe_done;
    }
  }
  while ((c==' ')||(c=='\t')||(c=='\r')||(c=='\n'));

  if (c!='-') goto probe_done;
  c=yyLambdaProbeNext(&reader);
  if (c==EOF)
  {
    result=reader.exhaustion;
    goto probe_done;
  }
  if (c!='>') goto probe_done;

  do
  {
    c=yyLambdaProbeNext(&reader);
    if (c==EOF)
    {
      result=reader.exhaustion;
      goto probe_done;
    }
  }
  while ((c==' ')||(c=='\t')||(c=='\r')||(c=='\n'));

  if (c=='{') result=yyLambdaProbeMatch;

probe_done:
  /* A computed name or subscript in an ordinary expression can call user
     code before the next logical line arrives. Return the '(' in time for
     that call. Plain parameter lists can still span streamed lines. */
  if ((result==yyLambdaProbeUnavailable) &&
      (formal.stream_prefix==yyLambdaEffectfulPrefix) &&
      (currentVoice!=NULL) &&
      ((currentVoice->sw==BI_stdin) ||
       ((currentVoice->sw==BI_file)&&(currentVoice->ftellptr==0))) &&
      (currentVoice->buffer!=NULL) && (strchr(currentVoice->buffer,'\n')!=NULL))
    return yyLambdaProbeNoMatch;
  return result;
}

static int yyLambdaInput()
{
  int c;
  *yy_c_buf_p=yy_hold_char;
  if (*yy_c_buf_p==YY_END_OF_BUFFER_CHAR)
  {
    if (yy_c_buf_p<&yy_current_buffer->yy_ch_buf[yy_n_chars])
      *yy_c_buf_p='\0';
    else
    {
      const int offset=(int)(yy_c_buf_p-yytext_ptr);
      ++yy_c_buf_p;
      const int action=yy_get_next_buffer();
      if (action!=EOB_ACT_CONTINUE_SCAN)
      {
        yy_c_buf_p=yytext_ptr+offset;
        yy_hold_char=*yy_c_buf_p;
        *yy_c_buf_p='\0';
        /* The speculative read must not pre-arm EOF.  In particular, an
           unfinished parenthesis inside execute() still has to return to its
           parent voice through the scanner's ordinary EOF path. */
        if ((yy_current_buffer->yy_fill_buffer!=0) &&
            (currentVoice!=NULL) && (currentVoice->prev!=NULL))
          yy_current_buffer->yy_buffer_status=YY_BUFFER_NORMAL;
        return EOF;
      }
      yy_c_buf_p=yytext_ptr+offset;
    }
  }
  c=*(unsigned char *)yy_c_buf_p;
  ++yy_c_buf_p;
  yy_hold_char=*yy_c_buf_p;
  *yy_c_buf_p='\0';
  return c;
}

static void yyLambdaRewind()
{
  *yy_c_buf_p=yy_hold_char;
  yy_c_buf_p=yytext_ptr+1;
  yy_hold_char=*yy_c_buf_p;
  *yy_c_buf_p='\0';
}

static void yyLambdaLeaveOpeningBrace()
{
  *yy_c_buf_p=yy_hold_char;
  --yy_c_buf_p;
  yy_hold_char=*yy_c_buf_p;
  *yy_c_buf_p='\0';
}
