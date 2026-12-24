/* Complete re.escape on the ordinary UTF-8/non-NUL S domain, plus the
 * exact ASCII identifier fullmatch truth predicate used by declaration checks.
 * Match objects, other patterns and flags are not represented by these APIs. */
#ifndef U_PY_REGEX_H
#define U_PY_REGEX_H
#define U_PY_REGEX_TEXT_MAX (16u*1024u*1024u)

static inline size_t _u_py_regex_check_s(const char* text) {
    if (!text) u_py_throw(U_ERR_USER,"native regex requires non-null ordinary S");
    size_t length=strlen(text);
    if (length>U_PY_REGEX_TEXT_MAX) u_py_throw(U_ERR_USER,"native regex input resource limit");
    (void)_u_py_file_utf8(text,length);
    return length;
}
static inline bool _u_py_regex_special(unsigned char ch) {
    return ch && strchr("()[]{}?*+-|^$\\.&~# \t\n\r\v\f",ch)!=NULL;
}
static inline char* _u_py_regex_escape(const char* text) {
    size_t length=_u_py_regex_check_s(text),extra=0;
    for (size_t i=0;i<length;i++) extra+=_u_py_regex_special((unsigned char)text[i]);
    char* output=malloc(length+extra+1);
    if (!output) u_py_throw(U_ERR_USER,"native regex output allocation");
    size_t at=0;
    for (size_t i=0;i<length;i++) {
        if (_u_py_regex_special((unsigned char)text[i])) output[at++]='\\';
        output[at++]=text[i];
    }
    output[at]=0;
    return output;
}
static inline bool _u_py_regex_ascii_letter(unsigned char ch) {
    return (ch>='A'&&ch<='Z') || (ch>='a'&&ch<='z');
}
static inline bool _u_py_regex_identifier(const char* text) {
    size_t length=_u_py_regex_check_s(text);
    if (!length || !(_u_py_regex_ascii_letter((unsigned char)text[0]) || text[0]=='_')) return false;
    for (size_t i=1;i<length;i++) {
        unsigned char ch=(unsigned char)text[i];
        if (!(_u_py_regex_ascii_letter(ch)||(ch>='0'&&ch<='9')||ch=='_')) return false;
    }
    return true;
}
typedef struct {char *text;} UPyRegexText;
static inline char *_u_py_regex_text_dup(const char *text){
    size_t n=_u_py_regex_check_s(text);char *copy=malloc(n+1);
    if(!copy)u_py_throw(U_ERR_USER,"native mutable text allocation");
    memcpy(copy,text,n+1);return copy;
}
static inline void _u_py_regex_text_finish(void *raw){
    UPyRegexText *cell=raw;if(cell){free(cell->text);free(cell);}
}
static inline UPyRegexText *_u_py_regex_text_open(const char *text){
    size_t n=_u_py_regex_check_s(text);UPyRegexText *cell=malloc(sizeof(*cell));
    if(!cell)u_py_throw(U_ERR_USER,"native mutable text allocation");
    cell->text=malloc(n+1);if(!cell->text){free(cell);u_py_throw(U_ERR_USER,"native mutable text allocation");}
    memcpy(cell->text,text,n+1);return cell;
}
static inline void _u_py_regex_text_assign(UPyRegexText *cell,const char *text){
    char *next=_u_py_regex_text_dup(text);free(cell->text);cell->text=next;
}
static inline void _u_py_regex_text_append(UPyRegexText *cell,const char *suffix){
    size_t n=strlen(cell->text),m=_u_py_regex_check_s(suffix);
    if(m>U_PY_REGEX_TEXT_MAX-n)u_py_throw(U_ERR_USER,"native mutable text output limit");
    char *next=malloc(n+m+1);if(!next)u_py_throw(U_ERR_USER,"native mutable text allocation");
    memcpy(next,cell->text,n);memcpy(next+n,suffix,m+1);free(cell->text);cell->text=next;
}
/* Two passes: size the output, then copy it. Empty old inserts at Unicode
 * scalar boundaries, including both ends, matching Python str.replace. */
static inline void _u_py_regex_text_replace(UPyRegexText *cell,const char *old,const char *replacement){
    size_t n=strlen(cell->text),a=_u_py_regex_check_s(old),b=_u_py_regex_check_s(replacement),matches=0;
    const char *text=cell->text,*p=text,*end=text+n;
    if(a){while((p=strstr(p,old))!=NULL){matches++;p+=a;}}
    else matches=(size_t)u_utf8_length(text,n)+1;
    size_t total=n;
    if(b>=a){if(b>a&&matches>(U_PY_REGEX_TEXT_MAX-n)/(b-a))u_py_throw(U_ERR_USER,"native mutable text output limit");total+=matches*(b-a);}
    else total-=matches*(a-b);
    char *next=malloc(total+1);if(!next)u_py_throw(U_ERR_USER,"native mutable text allocation");
    char *out=next;p=text;
    if(a){const char *hit;while((hit=strstr(p,old))!=NULL){size_t k=(size_t)(hit-p);memcpy(out,p,k);out+=k;memcpy(out,replacement,b);out+=b;p=hit+a;}memcpy(out,p,(size_t)(end-p));out+=end-p;}
    else {for(;;){memcpy(out,replacement,b);out+=b;if(p==end)break;uint32_t cp;int width=u_utf8_decode(p,(size_t)(end-p),&cp);memcpy(out,p,(size_t)width);out+=width;p+=width;}}
    *out=0;free(cell->text);cell->text=next;
}
static inline char *_u_py_regex_text_copy(const UPyRegexText *cell){return _u_py_regex_text_dup(cell->text);}
static inline int32_t _u_py_regex_text_len(const UPyRegexText *cell){return (int32_t)u_utf8_length(cell->text,strlen(cell->text));}
static inline bool _u_py_regex_text_eq(const UPyRegexText *cell,const char *text){(void)_u_py_regex_check_s(text);return strcmp(cell->text,text)==0;}
/* Checked literal search truth. No capture result escapes. The explicit
 * PCRE2 build dependency is mandatory for this operation. */
#ifdef U_HAVE_PCRE2
/* Expand Python Unicode classes using the same frozen tables as str methods.
 * Only the checked grammar admits these escapes, outside bracket classes. */
static inline bool _u_py_regex_put(char *out,size_t *at,const char *s) {
    size_t n=strlen(s);if(n>U_CRX_MAX_PATTERN-*at)return false;
    memcpy(out+*at,s,n+1);*at+=n;return true;
}
static inline bool _u_py_regex_cp(char *out,size_t *at,uint32_t cp) {
    char part[16]={0};
    if(cp<128)snprintf(part,sizeof(part),"\\x{%x}",(unsigned)cp);
    else if(cp<0x800){part[0]=(char)(0xc0|(cp>>6));part[1]=(char)(0x80|(cp&63));}
    else if(cp<0x10000){part[0]=(char)(0xe0|(cp>>12));part[1]=(char)(0x80|((cp>>6)&63));part[2]=(char)(0x80|(cp&63));}
    else{part[0]=(char)(0xf0|(cp>>18));part[1]=(char)(0x80|((cp>>12)&63));part[2]=(char)(0x80|((cp>>6)&63));part[3]=(char)(0x80|(cp&63));}
    return _u_py_regex_put(out,at,part);
}
static inline bool _u_py_regex_class_contents(char *out,size_t *at,char kind) {
    const UPyRange *ranges;size_t count;
    switch(kind){
    case 'w':case 'W':ranges=u_py_alnum;count=sizeof(u_py_alnum)/sizeof(*ranges);break;
    case 'd':case 'D':ranges=u_py_decimal;count=sizeof(u_py_decimal)/sizeof(*ranges);break;
    default:ranges=u_py_space;count=sizeof(u_py_space)/sizeof(*ranges);break;
    }
    if((kind=='w'||kind=='W')&&!_u_py_regex_put(out,at,"_"))return false;
    for(size_t i=0;i<count;i++){
        if(!_u_py_regex_cp(out,at,ranges[i].lo))return false;
        if(ranges[i].lo!=ranges[i].hi&&(!_u_py_regex_put(out,at,"-")||!_u_py_regex_cp(out,at,ranges[i].hi)))return false;
    }
    return true;
}
static inline bool _u_py_regex_class(char *out,size_t *at,char kind){
    return _u_py_regex_put(out,at,kind>='A'&&kind<='Z'?"[^":"[")
        &&_u_py_regex_class_contents(out,at,kind)&&_u_py_regex_put(out,at,"]");
}
static inline bool _u_py_regex_boundary(char *out,size_t *at,bool inverse) {
    /* Python 3.13 non-boundary excludes the empty subject. */
    return _u_py_regex_put(out,at,inverse?"(?:(?s:(?=.)|(?<=.)))(?:(?<=":"(?:(?<!")
        && _u_py_regex_class(out,at,'w') && _u_py_regex_put(out,at,")(?=")
        && _u_py_regex_class(out,at,'w') && _u_py_regex_put(out,at,")|(?<" )
        && _u_py_regex_put(out,at,inverse?"!":"=") && _u_py_regex_class(out,at,'w')
        && _u_py_regex_put(out,at,")(?!") && _u_py_regex_class(out,at,'w')
        && _u_py_regex_put(out,at,"))");
}
/* Python re.I on the admitted ASCII literal grammar is NOT PCRE2_CASELESS.
 * Python includes U+0130, U+0131, U+017F and U+212A in the ASCII case
 * equivalence classes. Explicit expansion also leaves the frozen Python
 * Unicode shorthand classes untouched. Case-insensitive backreferences
 * and arbitrary Unicode pattern literals are outside this contract. */
static inline bool _u_py_regex_fold_range(char *out,size_t *at,char lo,char hi){
    char a=(char)(lo|32),b=(char)(hi|32);
    char lower[]={a,0},upper[]={(char)(a-32),0};
    if(a>b||a<'a'||b>'z')return false;
    if(!_u_py_regex_put(out,at,lower))return false;
    if(a!=b){char tail[]={'-',b,0};if(!_u_py_regex_put(out,at,tail))return false;}
    if(!_u_py_regex_put(out,at,upper))return false;
    if(a!=b){char tail[]={'-',(char)(b-32),0};if(!_u_py_regex_put(out,at,tail))return false;}
    if(a<='i'&&b>='i'&&!_u_py_regex_put(out,at,"\\x{130}\\x{131}"))return false;
    if(a<='s'&&b>='s'&&!_u_py_regex_put(out,at,"\\x{17f}"))return false;
    if(a<='k'&&b>='k'&&!_u_py_regex_put(out,at,"\\x{212a}"))return false;
    return true;
}
static inline bool _u_py_regex_expand_at(const char *pattern,char *out,size_t *offset) {
    size_t at=*offset;out[at]=0;bool in_class=false;
    bool multiline=false,ignore_case=false,dotall=false;size_t start=0;
    /* Only canonical leading flag combinations are admitted by the checker. */
    if(pattern[0]=='('&&pattern[1]=='?'){
        size_t i=2;
        while(pattern[i]=='i'||pattern[i]=='m'||pattern[i]=='s')i++;
        if(i>2&&pattern[i]==')'){
            for(size_t j=2;j<i;j++){ignore_case|=pattern[j]=='i';multiline|=pattern[j]=='m';dotall|=pattern[j]=='s';}
            start=i+1;
            if((multiline||dotall)&&!_u_py_regex_put(out,&at,multiline?(dotall?"(?ms)":"(?m)"):"(?s)"))return false;
        }
    }
    for(size_t i=start;pattern[i];i++){
        char ch=pattern[i];
        if(ch=='\\'&&pattern[i+1]){
            char k=pattern[++i];
            if(ignore_case&&k>='1'&&k<='9')return false;
            if(strchr("wWdDsS",k)){
                if(in_class){if(k>='A'&&k<='Z')return false;if(!_u_py_regex_class_contents(out,&at,k))return false;}
                else if(!_u_py_regex_class(out,&at,k))return false;
                continue;
            }
            if(k=='b'||k=='B'){if(in_class||!_u_py_regex_boundary(out,&at,k=='B'))return false;continue;}
            if(k=='v'){if(!_u_py_regex_put(out,&at,"\\x{b}"))return false;continue;}
            char literal[]={ch,k,0};if(!_u_py_regex_put(out,&at,literal))return false;
        }else{
            if(ignore_case&&_u_py_regex_ascii_letter(ch)){
                if(in_class&&pattern[i+1]=='-'&&_u_py_regex_ascii_letter(pattern[i+2])){
                    if(!_u_py_regex_fold_range(out,&at,ch,pattern[i+2]))return false;i+=2;
                }else{
                    if(!in_class&&!_u_py_regex_put(out,&at,"["))return false;
                    if(!_u_py_regex_fold_range(out,&at,ch,ch))return false;
                    if(!in_class&&!_u_py_regex_put(out,&at,"]"))return false;
                }
                continue;
            }
            /* Python ^ also matches the empty line after a final LF. */
            if(ch=='^'&&!in_class&&multiline){if(!_u_py_regex_put(out,&at,"(?:\\A|(?<=\\n))"))return false;continue;}
            if(ch=='[')in_class=true;else if(ch==']')in_class=false;
            char literal[]={ch,0};if(!_u_py_regex_put(out,&at,literal))return false;
        }
    }
    *offset=at;return true;
}
static inline bool _u_py_regex_expand(const char *pattern,char *out) {
    size_t at=0;return _u_py_regex_expand_at(pattern,out,&at);
}
/* mode 0: search, 1: match at offset zero, 2: full match.  The
 * noncapturing wrapper is essential for alternation and backtracking. */
static inline UCrxStatus _u_py_regex_open(UCrxIterator *it,const char *text,size_t length,const char *pattern,int mode) {
    char *expanded=malloc(U_CRX_MAX_PATTERN+1);
    if(!expanded)return U_CRX_NOMEM;
    bool ok=_u_py_regex_expand(pattern,expanded);
    size_t n=ok?strlen(expanded):0;
    if(ok&&mode){
        const char *prefix="\\A(?:",*suffix=mode==2?")\\z":")";
        size_t pre=strlen(prefix),post=strlen(suffix);
        if(n>U_CRX_MAX_PATTERN-pre-post)ok=false;
        else{memmove(expanded+pre,expanded,n);memcpy(expanded,prefix,pre);memcpy(expanded+pre+n,suffix,post+1);n+=pre+post;}
    }
    UCrxStatus status=ok?u_crx_open(it,expanded,n,text,length):U_CRX_LIMIT;
    free(expanded);return status;
}
static inline bool _u_py_regex_truth_mode(const char *text,const char *pattern,int mode) {
    size_t length=_u_py_regex_check_s(text);
    UCrxIterator it={0};UCrxResult *result=NULL;
    UCrxStatus status=_u_py_regex_open(&it,text,length,pattern,mode);
    if(status==U_CRX_MATCH)status=u_crx_next(&it,&result);
    u_crx_result_free(result);u_crx_close(&it);
    if(status<0)u_py_throw(U_ERR_USER,"native regex search engine/resource error");
    return status==U_CRX_MATCH;
}
static inline bool _u_py_regex_search_truth(const char *text,const char *pattern){return _u_py_regex_truth_mode(text,pattern,0);}
static inline bool _u_py_regex_match_truth(const char *text,const char *pattern){return _u_py_regex_truth_mode(text,pattern,1);}
static inline bool _u_py_regex_fullmatch_truth(const char *text,const char *pattern){return _u_py_regex_truth_mode(text,pattern,2);}
/* A lexical Match snapshot owns capture bytes independently of its subject.
 * NULL denotes no match; group absence is distinct from an empty capture.
 * Offsets are converted to Python Unicode scalar positions before returning. */
typedef UCrxResult UPyRegexMatch;
static inline UPyRegexMatch *_u_py_regex_match_open(const char *text,const char *pattern,int32_t mode){
    if(mode<0||mode>2)u_py_throw(U_ERR_USER,"native Match invalid mode");
    size_t length=_u_py_regex_check_s(text);
    UCrxIterator it={0};UCrxResult *r=NULL;
    UCrxStatus status=_u_py_regex_open(&it,text,length,pattern,mode);
    if(status==U_CRX_MATCH)status=u_crx_next(&it,&r);
    if(r)for(uint32_t g=0;g<r->count;g++)if(r->spans[g].offset!=SIZE_MAX){
        r->spans[g].start=(size_t)u_utf8_length(text,r->spans[g].start);
        r->spans[g].end=(size_t)u_utf8_length(text,r->spans[g].end);
    }
    u_crx_close(&it);
    if(status<0){u_crx_result_free(r);u_py_throw(U_ERR_USER,"native Match engine/resource error");}
    return r;
}
static inline void _u_py_regex_match_finish(void *raw){u_crx_result_free(raw);}
/* Lexical finditer cursor: the engine owns a subject snapshot and the
 * cursor owns at most one current result. Advancing invalidates only the
 * previous result, never a Python-visible pointer. */
typedef struct {UCrxIterator it;UPyRegexMatch *current;} UPyRegexMatchIter;
static inline void _u_py_regex_iter_finish(void *raw){
    UPyRegexMatchIter *cursor=raw;
    if(cursor){u_crx_result_free(cursor->current);u_crx_close(&cursor->it);free(cursor);}
}
static inline UPyRegexMatchIter *_u_py_regex_iter_open(const char *text,const char *pattern){
    size_t length=_u_py_regex_check_s(text);
    UPyRegexMatchIter *cursor=calloc(1,sizeof(*cursor));
    if(!cursor)u_py_throw(U_ERR_USER,"native finditer allocation");
    UCrxStatus status=_u_py_regex_open(&cursor->it,text,length,pattern,0);
    if(status!=U_CRX_MATCH){_u_py_regex_iter_finish(cursor);u_py_throw(U_ERR_USER,"native finditer engine/resource error");}
    return cursor;
}
static inline bool _u_py_regex_iter_next(UPyRegexMatchIter *cursor){
    u_crx_result_free(cursor->current);cursor->current=NULL;
    UCrxStatus status=u_crx_next(&cursor->it,&cursor->current);
    if(status<0)u_py_throw(U_ERR_USER,"native finditer engine/resource error");
    UPyRegexMatch *r=cursor->current;
    if(r)for(uint32_t g=0;g<r->count;g++)if(r->spans[g].offset!=SIZE_MAX){
        r->spans[g].start=(size_t)u_utf8_length(cursor->it.text,r->spans[g].start);
        r->spans[g].end=(size_t)u_utf8_length(cursor->it.text,r->spans[g].end);
    }
    return status==U_CRX_MATCH;
}
static inline UPyRegexMatch *_u_py_regex_iter_current(UPyRegexMatchIter *cursor){return cursor->current;}
static inline bool _u_py_regex_match_test(const char *text,const char *pattern,int32_t mode){if(mode<0||mode>2)u_py_throw(U_ERR_USER,"native Match invalid mode");return _u_py_regex_truth_mode(text,pattern,mode);}
static inline bool _u_py_regex_match_has(const UPyRegexMatch *r){return r!=NULL;}
static inline void _u_py_regex_match_check(const UPyRegexMatch *r,int32_t g){
    if(!r||g<0||(uint32_t)g>=r->count)u_py_throw(U_ERR_USER,"native Match missing result or group");
}
static inline bool _u_py_regex_match_missing(const UPyRegexMatch *r,int32_t g){_u_py_regex_match_check(r,g);return u_crx_group(r,(uint32_t)g)==NULL;}
static inline bool _u_py_regex_match_eq(const UPyRegexMatch *r,int32_t g,const char *s){_u_py_regex_match_check(r,g);const char *v=u_crx_group(r,(uint32_t)g);return v&&strcmp(v,s)==0;}
static inline int32_t _u_py_regex_match_start(const UPyRegexMatch *r,int32_t g){_u_py_regex_match_check(r,g);return r->spans[g].offset==SIZE_MAX?-1:(int32_t)r->spans[g].start;}
static inline int32_t _u_py_regex_match_end(const UPyRegexMatch *r,int32_t g){_u_py_regex_match_check(r,g);return r->spans[g].offset==SIZE_MAX?-1:(int32_t)r->spans[g].end;}
static inline int32_t _u_py_regex_match_len(const UPyRegexMatch *r,int32_t g){_u_py_regex_match_check(r,g);if(r->spans[g].offset==SIZE_MAX)u_py_throw(U_ERR_USER,"native Match group is None");return (int32_t)(r->spans[g].end-r->spans[g].start);}
static inline char *_u_py_regex_match_copy(const UPyRegexMatch *r,int32_t g){_u_py_regex_match_check(r,g);const char *v=u_crx_group(r,(uint32_t)g);if(!v)u_py_throw(U_ERR_USER,"native Match group is None");return _u_py_regex_text_dup(v);}
/* Literal replacement template, including numbered capture references.
 * No callbacks, arbitrary Python objects, or unbounded output. The caller
 * receives one owned ordinary-S result. Every failure releases all state. */
typedef struct {char *data;size_t used,capacity;} UPyRegexOutput;
static inline bool _u_py_regex_append(UPyRegexOutput *out,const char *data,size_t n){
    if(n>U_PY_REGEX_TEXT_MAX-out->used)return false;
    size_t need=out->used+n+1;
    if(need>out->capacity){size_t cap=out->capacity?out->capacity:64;
        while(cap<need){if(cap>U_PY_REGEX_TEXT_MAX/2){cap=U_PY_REGEX_TEXT_MAX+1;break;}cap*=2;}
        char *next=realloc(out->data,cap);if(!next)return false;out->data=next;out->capacity=cap;}
    memcpy(out->data+out->used,data,n);out->used+=n;out->data[out->used]=0;return true;
}
static inline bool _u_py_regex_replacement(UPyRegexOutput *out,const char *replacement,const UCrxResult *match,uint32_t groups){
    for(size_t i=0;replacement[i];i++){
        char ch=replacement[i];
        if(ch!='\\'){if(out&&!_u_py_regex_append(out,&ch,1))return false;continue;}
        ch=replacement[++i];if(!ch)return false;
        unsigned group=0;bool reference=false;
        if(ch>='0'&&ch<='9'){
            unsigned char next=(unsigned char)replacement[i+1];
            bool octal=ch=='0'||(ch<='7'&&next>='0'&&next<='7'&&replacement[i+2]>='0'&&replacement[i+2]<='7');
            if(octal){
                unsigned cp=(unsigned)(ch-'0');unsigned digits=1;
                while(digits<3&&replacement[i+1]>='0'&&replacement[i+1]<='7'){cp=cp*8+(unsigned)(replacement[++i]-'0');digits++;}
                /* Ordinary S cannot represent a decoded NUL. */
                if(!cp||cp>255)return false;
                char bytes[2]={(char)cp,0};size_t n=1;
                if(cp>=128){bytes[0]=(char)(0xc0|(cp>>6));bytes[1]=(char)(0x80|(cp&63));n=2;}
                if(out&&!_u_py_regex_append(out,bytes,n))return false;
                continue;
            }
            group=(unsigned)(ch-'0');reference=true;
            if(next>='0'&&next<='9')group=group*10+(unsigned)(replacement[++i]-'0');
        }else if(ch=='g'&&replacement[i+1]=='<'){
            i+=2;size_t digits=0;
            while(replacement[i]>='0'&&replacement[i]<='9'){
                if(group>=64)return false;
                group=group*10+(unsigned)(replacement[i++]-'0');digits++;
            }
            if(!digits||replacement[i]!='>')return false;
            reference=true;
        }else{
            switch(ch){case '\\':break;case 'n':ch='\n';break;case 'r':ch='\r';break;case 't':ch='\t';break;
            case 'f':ch='\f';break;case 'a':ch='\a';break;case 'v':ch='\v';break;case 'b':ch='\b';break;
            default:
                if(_u_py_regex_ascii_letter((unsigned char)ch))return false;
                /* Python preserves an unknown non-letter escape, including
                 * a backslash followed by a Unicode scalar. */
                if(out&&!_u_py_regex_append(out,"\\",1))return false;
                break;}
        }
        if(reference){
            if(group>=groups)return false;
            if(out&&match){const char *part=u_crx_group(match,group);
                if(part&&!_u_py_regex_append(out,part,match->spans[group].end-match->spans[group].start))return false;}
        }else if(out&&!_u_py_regex_append(out,&ch,1))return false;
    }
    return true;
}
/* Postfix predicate over capture bytes. Literal operands are hex encoded.
 * Validate before iteration; evaluation is allocation-free and nonthrowing. */
static inline int _u_py_regex_hex(char c){return c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:-1;}
static inline bool _u_py_regex_predicate(const char *wire,const UCrxResult *match,uint32_t groups,bool *result){
    bool stack[32];size_t depth=0,tokens=0;
    const char *p=wire;
    while(*p){
        if(++tokens>32)return false;
        const char *end=strchr(p,';');if(!end)end=p+strlen(p);
        if(end==p)return false;
        if(end-p==1&&(*p=='!'||*p=='&'||*p=='|')){
            if(*p=='!'){if(!depth)return false;stack[depth-1]=!stack[depth-1];}
            else{if(depth<2)return false;bool r=stack[--depth];stack[depth-1]=*p=='&'?(stack[depth-1]&&r):(stack[depth-1]||r);}
        }else{
            unsigned g=0,digits=0;
            while(p<end&&*p>='0'&&*p<='9'){if(++digits>2)return false;g=g*10+(unsigned)(*p++-'0');}
            if(!digits||g>=groups||p==end||*p++!=':'||depth==32)return false;
            const char *part=match?u_crx_group(match,g):NULL;
            size_t n=part?match->spans[g].end-match->spans[g].start:0;
            bool found=false;
            if(end-p==1&&*p=='d'){
                uint32_t cp=0;
                if(n&&u_utf8_decode(part,n,&cp)>0){
                    for(size_t i=0;i<sizeof(u_py_digit)/sizeof(*u_py_digit);i++)if(cp>=u_py_digit[i].lo&&cp<=u_py_digit[i].hi){found=true;break;}
                }
            }else{
                unsigned members=0;
                for(;;){
                    if(++members>64)return false;
                    size_t at=0;bool same=part!=NULL;
                    while(p<end&&*p!=','){
                        if(end-p<2)return false;
                        int hi=_u_py_regex_hex(*p++),lo=_u_py_regex_hex(*p++);
                        if(hi<0||lo<0)return false;
                        if(at>=n||!part||(unsigned char)part[at]!=(unsigned)(hi*16+lo))same=false;
                        at++;
                    }
                    found=found||(same&&at==n);
                    if(p==end)break;p++;
                }
            }
            stack[depth++]=found;
        }
        if(!*end)break;
        p=end+1;if(!*p)return false;
    }
    if(depth!=1)return false;*result=stack[0];return true;
}
static inline char *_u_py_regex_sub_impl(const char *text,const char *pattern,const char *replacement,int32_t count,const char *predicate,const char *otherwise){
    size_t length=_u_py_regex_check_s(text);(void)_u_py_regex_check_s(replacement);
    if(predicate){if(_u_py_regex_check_s(predicate)>4096)u_py_throw(U_ERR_USER,"native regex predicate limit");(void)_u_py_regex_check_s(otherwise);}
    if(count<0)u_py_throw(U_ERR_USER,"native regex replacement count domain");
    UCrxIterator it={0};UCrxResult *match=NULL;UPyRegexOutput out={0};
    UCrxStatus status=_u_py_regex_open(&it,text,length,pattern,0);
    bool selected=true;
    bool ok=status==U_CRX_MATCH&&_u_py_regex_replacement(NULL,replacement,NULL,it.count)
        &&(!predicate||(_u_py_regex_replacement(NULL,otherwise,NULL,it.count)&&_u_py_regex_predicate(predicate,NULL,it.count,&selected)));
    size_t previous=0;uint32_t replaced=0;
    while(ok&&(!count||replaced<(uint32_t)count)){
        status=u_crx_next(&it,&match);
        if(status==U_CRX_END)break;
        if(status!=U_CRX_MATCH){ok=false;break;}
        size_t start=match->spans[0].start,end=match->spans[0].end;
        selected=true;
        ok=(!predicate||_u_py_regex_predicate(predicate,match,it.count,&selected))
            &&start>=previous&&end>=start&&end<=length
            &&_u_py_regex_append(&out,text+previous,start-previous)
            &&_u_py_regex_replacement(&out,selected?replacement:otherwise,match,it.count);
        previous=end;replaced++;u_crx_result_free(match);match=NULL;
    }
    if(ok)ok=_u_py_regex_append(&out,text+previous,length-previous);
    u_crx_result_free(match);u_crx_close(&it);
    if(!ok){free(out.data);u_py_throw(U_ERR_USER,"native regex substitution engine/resource error");}
    return out.data;
}
static inline char *_u_py_regex_sub_literal(const char *text,const char *pattern,const char *replacement,int32_t count){
    return _u_py_regex_sub_impl(text,pattern,replacement,count,NULL,NULL);
}
static inline char *_u_py_regex_sub_select(const char *text,const char *pattern,const char *replacement,int32_t count,const char *predicate,const char *otherwise){
    return _u_py_regex_sub_impl(text,pattern,replacement,count,predicate,otherwise);
}
/* Concatenate borrowed fragments into a single replacement template before
 * parsing it: a backslash or group reference may cross fragment boundaries.
 * The cleanup record is installed before allocation, so all engine and
 * allocation failures unwind the temporary. No fragment is retained. */
static inline char *_u_py_regex_sub_dynamic(const char *text,const char *pattern,int32_t count,size_t n,const char *const *parts){
    if(!n||n>16||!parts)u_py_throw(U_ERR_USER,"native dynamic replacement fragment limit");
    size_t lengths[16],total=0;
    for(size_t i=0;i<n;i++){
        lengths[i]=_u_py_regex_check_s(parts[i]);
        if(lengths[i]>U_PY_REGEX_TEXT_MAX-total)u_py_throw(U_ERR_USER,"native dynamic replacement size limit");
        total+=lengths[i];
    }
    UPyCleanup *guard=u_py_cleanup_push(free,NULL);
    char *replacement=malloc(total+1);
    if(!replacement)u_py_throw(U_ERR_USER,"native dynamic replacement allocation");
    guard->context=replacement;
    size_t at=0;
    for(size_t i=0;i<n;i++){memcpy(replacement+at,parts[i],lengths[i]);at+=lengths[i];}
    replacement[at]=0;
    char *result=_u_py_regex_sub_literal(text,pattern,replacement,count);
    u_py_cleanup_leave(&guard);
    return result;
}
static inline void _u_py_regex_text_dynamic(UPyRegexText *cell,const char *pattern,int32_t count,size_t n,const char *const *parts){
    char *next=_u_py_regex_sub_dynamic(cell->text,pattern,count,n,parts);
    free(cell->text);cell->text=next;
}
static inline void _u_py_regex_text_sub(UPyRegexText *cell,const char *pattern,const char *replacement,int32_t count){
    char *next=_u_py_regex_sub_literal(cell->text,pattern,replacement,count);
    free(cell->text);cell->text=next;
}
static inline void _u_py_regex_text_select(UPyRegexText *cell,const char *pattern,const char *replacement,int32_t count,const char *predicate,const char *otherwise){
    char *next=_u_py_regex_sub_select(cell->text,pattern,replacement,count,predicate,otherwise);
    free(cell->text);cell->text=next;
}
/* A checked template with one literal hole. The compiler verifies complete
 * fragments; encode each Unicode scalar as a hex atom so no input can add
 * regex syntax. The guard owns the assembled pattern through substitution. */
static inline char *_u_py_regex_escaped_pattern(UPyCleanup *guard,const char *value,const char *prefix,const char *suffix){
    size_t n=_u_py_regex_check_s(value),pre=_u_py_regex_check_s(prefix),post=_u_py_regex_check_s(suffix);
    if(pre+post>=256)u_py_throw(U_ERR_USER,"native escaped pattern fragment limit");
    char *pattern=malloc(U_CRX_MAX_PATTERN+1);
    if(!pattern)u_py_throw(U_ERR_USER,"native regex pattern allocation");
    guard->context=pattern;
    size_t at=0;bool ok=_u_py_regex_put(pattern,&at,prefix);
    for(size_t i=0;ok&&i<n;){
        uint32_t cp;int width=u_utf8_decode(value+i,n-i,&cp);char part[16];
        if(width<1){ok=false;break;}
        snprintf(part,sizeof(part),"\\x{%x}",(unsigned)cp);
        ok=_u_py_regex_put(pattern,&at,part);i+=(size_t)width;
    }
    if(ok)ok=_u_py_regex_put(pattern,&at,suffix);
    if(!ok)u_py_throw(U_ERR_USER,"native regex expanded pattern limit");
    return pattern;
}
static inline UPyRegexMatch *_u_py_regex_match_open_escaped(const char *text,const char *prefix,int32_t mode,const char *value,const char *suffix){
    UPyCleanup *guard=u_py_cleanup_push(free,NULL);
    char *pattern=_u_py_regex_escaped_pattern(guard,value,prefix,suffix);
    UPyRegexMatch *result=_u_py_regex_match_open(text,pattern,mode);
    u_py_cleanup_leave(&guard);return result;
}
static inline bool _u_py_regex_match_test_escaped(const char *text,const char *prefix,int32_t mode,const char *value,const char *suffix){
    UPyCleanup *guard=u_py_cleanup_push(free,NULL);
    char *pattern=_u_py_regex_escaped_pattern(guard,value,prefix,suffix);
    bool result=_u_py_regex_match_test(text,pattern,mode);
    u_py_cleanup_leave(&guard);return result;
}
static inline char *_u_py_regex_sub_escaped(const char *text,const char *value,const char *prefix,const char *suffix,int32_t count,size_t fragments,const char *const *parts){
    UPyCleanup *guard=u_py_cleanup_push(free,NULL);
    char *pattern=_u_py_regex_escaped_pattern(guard,value,prefix,suffix);
    char *result=_u_py_regex_sub_dynamic(text,pattern,count,fragments,parts);
    u_py_cleanup_leave(&guard);return result;
}
static inline void _u_py_regex_text_escaped(UPyRegexText *cell,const char *value,const char *prefix,const char *suffix,int32_t count,size_t fragments,const char *const *parts){
    char *next=_u_py_regex_sub_escaped(cell->text,value,prefix,suffix,count,fragments,parts);
    free(cell->text);cell->text=next;
}
/* A fixed Python regex template with exactly one escaped interpolation.
 * Encode every scalar as a PCRE2 hex escape; no interpolated syntax can enter
 * the pattern. All buffers are bounded and released before an error throws. */
static inline bool _u_py_regex_search_escaped_template(const char *value,const char *text,const char *prefix,const char *suffix) {
    size_t n=_u_py_regex_check_s(value),length=_u_py_regex_check_s(text);
    static const char *const prefixes[]={"", "\\b", "\\b\\w+\\*?\\s+", "__auto_type\\s+", "\\)\\s+", "(?:UTree\\*|void\\*|char\\*|int32_t|bool|__auto_type)\\s+", "(?:UTree\\*|void\\*|char\\*|int32_t|bool)\\s+"};
    static const char *const suffixes[]={"", "\\b", "\\s*[=;]", "\\(", "\\((\\w+)"};
    bool pre_ok=false,post_ok=false;
    for(size_t i=0;prefix&&i<sizeof(prefixes)/sizeof(*prefixes);i++)if(!strcmp(prefix,prefixes[i]))pre_ok=true;
    for(size_t i=0;suffix&&i<sizeof(suffixes)/sizeof(*suffixes);i++)if(!strcmp(suffix,suffixes[i]))post_ok=true;
    if(!pre_ok||!post_ok)u_py_throw(U_ERR_USER,"native regex template fragments");
    char *expanded=malloc(U_CRX_MAX_PATTERN+1);
    if(!expanded)u_py_throw(U_ERR_USER,"native regex pattern allocation");
    size_t at=0;bool ok=_u_py_regex_expand_at(prefix,expanded,&at);
    for(size_t i=0;ok&&i<n;){
        uint32_t cp;int width=u_utf8_decode(value+i,n-i,&cp);char part[16];
        if(width<1){ok=false;break;}
        snprintf(part,sizeof(part),"\\x{%x}",(unsigned)cp);
        ok=_u_py_regex_put(expanded,&at,part);i+=(size_t)width;
    }
    if(ok)ok=_u_py_regex_expand_at(suffix,expanded,&at);
    if(!ok){free(expanded);u_py_throw(U_ERR_USER,"native regex expanded pattern limit");}
    UCrxIterator it={0};UCrxResult *result=NULL;
    UCrxStatus status=u_crx_open(&it,expanded,at,text,length);
    free(expanded);
    if(status==U_CRX_MATCH)status=u_crx_next(&it,&result);
    u_crx_result_free(result);u_crx_close(&it);
    if(status<0)u_py_throw(U_ERR_USER,"native regex search engine/resource error");
    return status==U_CRX_MATCH;
}
static inline bool _u_py_regex_search_escaped(const char *value,const char *text,const char *prefix) {
    return _u_py_regex_search_escaped_template(value,text,prefix,"\\b");
}
#endif
/* Exact re.match(r'^S\(\d+\)$', text) truth, without a Match object.
 * Python's Unicode Nd class differs from str.isdigit(), and '$' also accepts
 * the position immediately before ONE final LF. No integer is parsed. */
static inline bool _u_py_regex_sized_string(const char* text) {
    size_t length=_u_py_regex_check_s(text),end=length;
    if (end && text[end-1]=='\n') --end;
    if (end<4 || text[0]!='S' || text[1]!='(' || text[end-1]!=')') return false;
    size_t pos=2;
    while(pos<end-1) {
        uint32_t cp;int width=u_utf8_decode(text+pos,end-1-pos,&cp);
        if (width<1 || !U_PY_IN(cp,decimal)) return false;
        pos+=(size_t)width;
    }
    return pos==end-1;
}

/* Exact re.split(r'\{([^}{]+)\}', text), default maxsplit and flags.
 * One immutable heap allocation owns the input snapshot and all byte spans.
 * No pointer-list elements or borrowed output strings escape the snapshot.
 * ASCII braces cannot occur inside a valid UTF-8 continuation sequence. */
typedef struct { URcHeader header; int32_t count; uint32_t bytes, capacity; bool is_set; uint32_t spans[]; } UPyRegexSplit;
static inline uint32_t _u_py_regex_brace_spans(const char *text,size_t length,uint32_t *spans) {
    size_t opening=SIZE_MAX,previous=0;uint32_t count=0;
    for(size_t i=0;i<length;i++) {
        if(text[i]=='{') opening=i;
        else if(text[i]=='}') {
            if(opening!=SIZE_MAX && i>opening+1) {
                if(spans){spans[2*count]=(uint32_t)previous;spans[2*count+1]=(uint32_t)opening;
                    spans[2*count+2]=(uint32_t)(opening+1);spans[2*count+3]=(uint32_t)i;}
                count+=2;previous=i+1;
            }
            opening=SIZE_MAX;
        }
    }
    if(spans){spans[2*count]=(uint32_t)previous;spans[2*count+1]=(uint32_t)length;}
    return count+1;
}
/* The capacity is immutable even if a set compacts duplicate spans. */
static inline char *_u_py_regex_snapshot(const UPyRegexSplit *result){
    return (char*)(result->spans+2*(size_t)result->capacity);
}
static inline UPyRegexSplit *_u_py_regex_allocate(const char *text,size_t length,uint32_t count){
    if(count>INT32_MAX || (size_t)count>(SIZE_MAX-sizeof(UPyRegexSplit)-length-1)/(2*sizeof(uint32_t)))
        u_py_throw(U_ERR_USER,"native regex split resource limit");
    size_t total=sizeof(UPyRegexSplit)+2*(size_t)count*sizeof(uint32_t)+length+1;
    UPyRegexSplit *result=malloc(total);
    if(!result)u_py_throw(U_ERR_USER,"native regex split allocation");
    result->header=(URcHeader){.refcount=1,.type_id=0};result->count=(int32_t)count;
    result->bytes=(uint32_t)length;result->capacity=count;result->is_set=false;
    memcpy(_u_py_regex_snapshot(result),text,length+1);
    return result;
}
static inline UPyRegexSplit *_u_py_regex_split(const char *text) {
    size_t length=_u_py_regex_check_s(text);
    uint32_t count=_u_py_regex_brace_spans(text,length,NULL);
    UPyRegexSplit *result=_u_py_regex_allocate(text,length,count);
    _u_py_regex_brace_spans(_u_py_regex_snapshot(result),length,result->spans);
    return result;
}
/* Python \b is Unicode-aware: maximal runs of alnum or underscore
 * are eligible only when the entire run matches the ASCII capture. */
static inline uint32_t _u_py_regex_identifier_spans(const char *text,size_t length,uint32_t *spans){
    size_t start=0,pos=0;uint32_t count=0;bool in_word=false,eligible=false;
    while(pos<length){
        uint32_t cp;int width=u_utf8_decode(text+pos,length-pos,&cp);
        /* Input has already passed the strict UTF-8 check. */
        bool word=cp=='_' || U_PY_IN(cp,alnum);
        if(word){
            if(!in_word){start=pos;eligible=cp=='_' || (cp<128 && _u_py_regex_ascii_letter((unsigned char)cp));}
            else if(cp>=128)eligible=false;
        }else if(in_word && eligible){
            if(spans){spans[2*count]=(uint32_t)start;spans[2*count+1]=(uint32_t)pos;}
            count++;
        }
        in_word=word;pos+=(size_t)width;
    }
    if(in_word && eligible){
        if(spans){spans[2*count]=(uint32_t)start;spans[2*count+1]=(uint32_t)length;}
        count++;
    }
    return count;
}
static inline UPyRegexSplit *_u_py_regex_findall(const char *text){
    size_t length=_u_py_regex_check_s(text);
    uint32_t count=_u_py_regex_identifier_spans(text,length,NULL);
    UPyRegexSplit *result=_u_py_regex_allocate(text,length,count);
    _u_py_regex_identifier_spans(_u_py_regex_snapshot(result),length,result->spans);
    return result;
}
static inline int _u_py_regex_span_compare(const UPyRegexSplit *r,size_t a,const char *other,size_t n){
    size_t lo=r->spans[2*a],len=r->spans[2*a+1]-lo;
    int cmp=memcmp(_u_py_regex_snapshot(r)+lo,other,len<n?len:n);
    return cmp?cmp:len<n?-1:len>n?1:0;
}
static inline int _u_py_regex_compare_spans(const UPyRegexSplit *r,size_t a,size_t b){
    size_t lo=r->spans[2*b];
    return _u_py_regex_span_compare(r,a,_u_py_regex_snapshot(r)+lo,r->spans[2*b+1]-lo);
}
static inline void _u_py_regex_swap_spans(UPyRegexSplit *r,size_t a,size_t b){
    for(size_t i=0;i<2;i++){uint32_t t=r->spans[2*a+i];r->spans[2*a+i]=r->spans[2*b+i];r->spans[2*b+i]=t;}
}
/* In-place heapsort, no global comparator state or additional allocation.
 * Set order is not exposed by the checked language interface. */
static inline void _u_py_regex_sift(UPyRegexSplit *r,size_t root,size_t end){
    while(root<end/2){
        size_t child=2*root+1;
        if(child+1<end && _u_py_regex_compare_spans(r,child,child+1)<0)child++;
        if(_u_py_regex_compare_spans(r,root,child)>=0)return;
        _u_py_regex_swap_spans(r,root,child);root=child;
    }
}
static inline UPyRegexSplit *_u_py_regex_identifier_set(const char *text){
    UPyRegexSplit *r=_u_py_regex_findall(text);size_t n=(size_t)r->count;
    for(size_t i=n/2;i>0;i--)_u_py_regex_sift(r,i-1,n);
    for(size_t i=n;i>1;i--){_u_py_regex_swap_spans(r,0,i-1);_u_py_regex_sift(r,0,i-1);}
    size_t unique=0;
    for(size_t i=0;i<n;i++){
        if(unique && _u_py_regex_compare_spans(r,unique-1,i)==0)continue;
        r->spans[2*unique]=r->spans[2*i];r->spans[2*unique+1]=r->spans[2*i+1];unique++;
    }
    r->count=(int32_t)unique;r->is_set=true;return r;
}
static inline void _u_py_regex_split_finish(void *raw){u_release(raw);}
static inline int32_t _u_py_regex_count(const UPyRegexSplit *result){
    if(!result)u_py_throw(U_ERR_USER,"null native regex split result");
    return result->count;
}
static inline size_t _u_py_regex_part_index(const UPyRegexSplit *result,int32_t index){
    int64_t count=_u_py_regex_count(result),at=index<0?count+index:index;
    if(result->is_set)u_py_throw(U_ERR_USER,"native regex set is not indexable");
    if(at<0||at>=count)u_py_throw(103,"list index out of range");
    return (size_t)at;
}
static inline const char *_u_py_regex_part_span(const UPyRegexSplit *result,int32_t index,size_t *length){
    size_t at=_u_py_regex_part_index(result,index),lo=result->spans[2*at],hi=result->spans[2*at+1];
    *length=hi-lo;return _u_py_regex_snapshot(result)+lo;
}
static inline char *_u_py_regex_part(const UPyRegexSplit *result,int32_t index){
    size_t length;const char *span=_u_py_regex_part_span(result,index,&length);
    char *out=malloc(length+1);if(!out)u_py_throw(U_ERR_USER,"native regex part allocation");
    memcpy(out,span,length);out[length]=0;return out;
}
static inline bool _u_py_regex_part_eq(const UPyRegexSplit *result,int32_t index,const char *other){
    size_t length;const char *span=_u_py_regex_part_span(result,index,&length);
    size_t other_length=_u_py_regex_check_s(other);
    return length==other_length && memcmp(span,other,length)==0;
}
static inline bool _u_py_regex_contains(const UPyRegexSplit *result,const char *other){
    size_t count=(size_t)_u_py_regex_count(result),length=_u_py_regex_check_s(other);
    if(result->is_set){
        size_t lo=0,hi=count;
        while(lo<hi){size_t mid=lo+(hi-lo)/2;int cmp=_u_py_regex_span_compare(result,mid,other,length);
            if(!cmp)return true;
            if(cmp<0)lo=mid+1;else hi=mid;
        }
        return false;
    }
    for(size_t i=0;i<count;i++)if(!_u_py_regex_span_compare(result,i,other,length))return true;
    return false;
}
#endif
