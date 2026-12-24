/* Python JSON value codec. Private, immutable values keep decimal integers and
 * Unicode codepoints independently of the ordinary NUL-terminated S ABI.
 * No Python interpreter, permissive U JSON decoder, or generated C is used.
 */
#ifndef U_PY_JSON_H
#define U_PY_JSON_H

#define U_PY_JSON_INPUT_MAX (1024u*1024u)
#define U_PY_JSON_OUTPUT_MAX (16u*1024u*1024u)
#define U_PY_JSON_DEPTH_MAX 128u
#define U_PY_JSON_DECODE_ERROR 108

typedef enum { UPJ_NULL, UPJ_BOOL, UPJ_INT, UPJ_FLOAT, UPJ_STRING, UPJ_ARRAY, UPJ_OBJECT } UPyJsonKind;
typedef struct UPyJson UPyJson;
typedef struct { uint32_t *data; size_t length; } UPyJsonText;
struct UPyJson {
    UPyJsonKind kind;
    size_t refs;
    union {
        bool boolean;
        char *integer;
        double number;
        UPyJsonText text;
        struct { UPyJson **keys, **values; size_t length, capacity; } items;
    } as;
};
typedef struct {
    UPyJson *value;
    int code;
    size_t position, line, column;
    char reason[96], message[256];
} UPyJsonResult;
typedef struct {
    uint32_t *text;
    size_t length, position;
    bool strict;
    UPyJsonResult error;
} UPyJsonParser;

static inline void _u_py_json_drop(UPyJson *value) {
    if (!value || --value->refs) return;
    if (value->kind==UPJ_STRING) free(value->as.text.data);
    if (value->kind==UPJ_INT) free(value->as.integer);
    if (value->kind==UPJ_ARRAY || value->kind==UPJ_OBJECT) {
        for (size_t i=0;i<value->as.items.length;i++) {
            if (value->kind==UPJ_OBJECT) _u_py_json_drop(value->as.items.keys[i]);
            _u_py_json_drop(value->as.items.values[i]);
        }
        free(value->as.items.keys); free(value->as.items.values);
    }
    free(value);
}
static inline UPyJson *_u_py_json_keep(UPyJson *value) {
    if (!value || value->refs==SIZE_MAX) u_py_throw(U_ERR_USER,"native JSON reference domain");
    ++value->refs;return value;
}
static inline UPyJson *_u_py_json_node(UPyJsonKind kind) {
    UPyJson *value=calloc(1,sizeof(*value));
    if(value){value->kind=kind;value->refs=1;}return value;
}
static inline bool _u_py_json_text_equal(UPyJsonText a,UPyJsonText b) {
    return a.length==b.length && (!a.length || !memcmp(a.data,b.data,a.length*sizeof(uint32_t)));
}
static inline int _u_py_json_text_order(UPyJsonText a,UPyJsonText b) {
    size_t count=a.length<b.length?a.length:b.length;
    for(size_t i=0;i<count;i++)if(a.data[i]!=b.data[i])return a.data[i]<b.data[i]?-1:1;
    return a.length<b.length?-1:a.length>b.length?1:0;
}
/* Ownership of key/value transfers only on success. Duplicate keys retain
 * their original position, as Python dictionaries do. */
static inline bool _u_py_json_add(UPyJson *parent,UPyJson *key,UPyJson *value) {
    if(parent->kind==UPJ_OBJECT) {
        for(size_t i=0;i<parent->as.items.length;i++)
            if(_u_py_json_text_equal(parent->as.items.keys[i]->as.text,key->as.text)) {
                _u_py_json_drop(parent->as.items.values[i]);parent->as.items.values[i]=value;
                _u_py_json_drop(key);return true;
            }
    }
    size_t n=parent->as.items.length,capacity=parent->as.items.capacity;
    if(n==capacity) {
        size_t next=capacity?capacity*2:4;
        if(next>U_PY_JSON_INPUT_MAX || next>SIZE_MAX/sizeof(UPyJson*))return false;
        UPyJson **values=calloc(next,sizeof(*values)),**keys=NULL;
        if(parent->kind==UPJ_OBJECT)keys=calloc(next,sizeof(*keys));
        if(!values || (parent->kind==UPJ_OBJECT&&!keys)){free(values);free(keys);return false;}
        if(n){memcpy(values,parent->as.items.values,n*sizeof(*values));if(keys)memcpy(keys,parent->as.items.keys,n*sizeof(*keys));}
        free(parent->as.items.values);free(parent->as.items.keys);
        parent->as.items.values=values;parent->as.items.keys=keys;parent->as.items.capacity=next;
    }
    parent->as.items.values[n]=value;if(key)parent->as.items.keys[n]=key;
    parent->as.items.length=n+1;return true;
}
static inline void _u_py_json_fail(UPyJsonParser *parser,int code,const char *message,size_t position) {
    if(parser->error.code)return;
    parser->error.code=code;parser->error.position=position;
    snprintf(parser->error.reason,sizeof(parser->error.reason),"%s",message);
    size_t line=1,column=1;
    for(size_t i=0;i<position && i<parser->length;i++){
        if(parser->text[i]=='\n'){line++;column=1;}else column++;
    }
    parser->error.line=line;parser->error.column=column;
    if(code==U_PY_JSON_DECODE_ERROR)
        snprintf(parser->error.message,sizeof(parser->error.message),"%s: line %zu column %zu (char %zu)",message,line,column,position);
    else snprintf(parser->error.message,sizeof(parser->error.message),"%s",message);
}
static inline void _u_py_json_resource(UPyJsonParser *parser,const char *message) {
    _u_py_json_fail(parser,U_ERR_USER,message,parser->position);
}
/* The input is a Python str transport: UTF-8 plus surrogatepass codepoints.
 * Byte inputs/autodetected UTF-16/32 are a separate, unsupported API. */
static inline bool _u_py_json_decode_text(const char *bytes,size_t length,UPyJsonText *out) {
    out->data=calloc(length+1,sizeof(uint32_t));out->length=0;
    if(!out->data)return false;
    for(size_t i=0;i<length;) {
        unsigned char first=(unsigned char)bytes[i];uint32_t cp;size_t width;
        if(first<0x80){cp=first;width=1;}
        else if(first>=0xc2&&first<=0xdf){cp=first&31;width=2;}
        else if(first>=0xe0&&first<=0xef){cp=first&15;width=3;}
        else if(first>=0xf0&&first<=0xf4){cp=first&7;width=4;}
        else goto invalid;
        if(width>length-i)goto invalid;
        for(size_t j=1;j<width;j++){
            unsigned char next=(unsigned char)bytes[i+j];if((next&0xc0)!=0x80)goto invalid;
            cp=(cp<<6)|(next&63);
        }
        if((width==2&&cp<0x80)||(width==3&&cp<0x800)||(width==4&&cp<0x10000)||cp>0x10ffff)goto invalid;
        out->data[out->length++]=cp;i+=width;
    }
    return true;
invalid:
    free(out->data);out->data=NULL;out->length=0;return false;
}
static inline void _u_py_json_space(UPyJsonParser *parser) {
    while(parser->position<parser->length){uint32_t cp=parser->text[parser->position];
        if(cp!=' '&&cp!='\t'&&cp!='\n'&&cp!='\r')break;
        parser->position++;}
}
static inline int _u_py_json_hex(uint32_t cp) {
    return cp>='0'&&cp<='9'?(int)(cp-'0'):cp>='a'&&cp<='f'?(int)(cp-'a'+10):cp>='A'&&cp<='F'?(int)(cp-'A'+10):-1;
}
static inline bool _u_py_json_hex4(UPyJsonParser *parser,size_t at,uint32_t *value) {
    /* CPython requires a following character too: a four-digit escape
     * ending exactly at end-of-input reports Invalid \\uXXXX escape. */
    if(at>parser->length || parser->length-at<=4)return false;
    uint32_t result=0;for(size_t i=0;i<4;i++){int digit=_u_py_json_hex(parser->text[at+i]);if(digit<0)return false;result=(result<<4)|(unsigned)digit;}
    *value=result;return true;
}
static inline UPyJson *_u_py_json_parse_string(UPyJsonParser *parser) {
    size_t start=parser->position++;
    UPyJson *value=_u_py_json_node(UPJ_STRING);
    if(!value){_u_py_json_resource(parser,"native JSON allocation");return NULL;}
    size_t capacity=16;
    value->as.text.data=calloc(capacity,sizeof(uint32_t));
    if(!value->as.text.data){_u_py_json_drop(value);_u_py_json_resource(parser,"native JSON allocation");return NULL;}
    while(parser->position<parser->length) {
        size_t at=parser->position++;uint32_t cp=parser->text[at];
        if(cp=='"')return value;
        if(cp=='\\') {
            if(parser->position==parser->length){_u_py_json_fail(parser,U_PY_JSON_DECODE_ERROR,"Unterminated string starting at",start);break;}
            cp=parser->text[parser->position++];
            if(cp=='u'){
                size_t mark=parser->position-1;
                if(!_u_py_json_hex4(parser,parser->position,&cp)){_u_py_json_fail(parser,U_PY_JSON_DECODE_ERROR,"Invalid \\uXXXX escape",mark);break;}
                parser->position+=4;
                if(cp>=0xd800&&cp<=0xdbff&&parser->length-parser->position>=6&&parser->text[parser->position]=='\\'&&parser->text[parser->position+1]=='u') {
                    uint32_t low;
                    if(_u_py_json_hex4(parser,parser->position+2,&low)&&low>=0xdc00&&low<=0xdfff){cp=0x10000+((cp-0xd800)<<10)+(low-0xdc00);parser->position+=6;}
                }
            }else if(cp=='b')cp='\b';else if(cp=='f')cp='\f';else if(cp=='n')cp='\n';
            else if(cp=='r')cp='\r';else if(cp=='t')cp='\t';
            else if(cp!='"'&&cp!='\\'&&cp!='/'){_u_py_json_fail(parser,U_PY_JSON_DECODE_ERROR,"Invalid \\escape",at);break;}
        }else if(cp<32&&parser->strict){_u_py_json_fail(parser,U_PY_JSON_DECODE_ERROR,"Invalid control character at",at);break;}
        if(value->as.text.length==capacity){
            size_t next=capacity*2;uint32_t *data=realloc(value->as.text.data,next*sizeof(*data));
            if(!data){_u_py_json_resource(parser,"native JSON allocation");break;}
            value->as.text.data=data;capacity=next;
        }
        value->as.text.data[value->as.text.length++]=cp;
    }
    if(!parser->error.code)_u_py_json_fail(parser,U_PY_JSON_DECODE_ERROR,"Unterminated string starting at",start);
    _u_py_json_drop(value);return NULL;
}
static inline bool _u_py_json_match(UPyJsonParser *parser,const char *word) {
    size_t n=strlen(word);if(n>parser->length-parser->position)return false;
    for(size_t i=0;i<n;i++)if(parser->text[parser->position+i]!=(unsigned char)word[i])return false;
    parser->position+=n;return true;
}
static inline bool _u_py_json_digit(uint32_t cp){return cp>='0'&&cp<='9';}
static inline UPyJson *_u_py_json_parse_value(UPyJsonParser *parser,size_t depth);
static inline UPyJson *_u_py_json_parse_number(UPyJsonParser *parser) {
    size_t start=parser->position,at=start;bool floating=false;
    if(parser->text[at]=='-')at++;
    if(at==parser->length || !_u_py_json_digit(parser->text[at]))return NULL;
    if(parser->text[at]=='0')at++;
    else while(at<parser->length&&_u_py_json_digit(parser->text[at]))at++;
    if(at+1<parser->length&&parser->text[at]=='.'&&_u_py_json_digit(parser->text[at+1])){
        floating=true;at+=2;while(at<parser->length&&_u_py_json_digit(parser->text[at]))at++;
    }
    if(at<parser->length&&(parser->text[at]=='e'||parser->text[at]=='E')){
        size_t exp=at+1;if(exp<parser->length&&(parser->text[exp]=='+'||parser->text[exp]=='-'))exp++;
        if(exp<parser->length&&_u_py_json_digit(parser->text[exp])){floating=true;at=exp+1;while(at<parser->length&&_u_py_json_digit(parser->text[at]))at++;}
    }
    size_t count=at-start;
    UPyJson *value=_u_py_json_node(floating?UPJ_FLOAT:UPJ_INT);
    char *raw=malloc(count+1);
    if(!value||!raw){_u_py_json_drop(value);free(raw);_u_py_json_resource(parser,"native JSON allocation");return NULL;}
    for(size_t i=0;i<count;i++)raw[i]=(char)parser->text[start+i];
    raw[count]=0;parser->position=at;
    if(floating){
        char probe[16];snprintf(probe,sizeof(probe),"%.1f",1.5);
        if(strcmp(probe,"1.5")){free(raw);_u_py_json_drop(value);_u_py_json_resource(parser,"native JSON numeric locale domain");return NULL;}
        char *end;value->as.number=strtod(raw,&end);
        if(end!=raw+count){free(raw);_u_py_json_drop(value);_u_py_json_resource(parser,"native JSON float conversion domain");return NULL;}
        free(raw);
    }else{
        size_t digits=count-(raw[0]=='-');
        if(digits>4300){
            char message[256];snprintf(message,sizeof(message),"Exceeds the limit (4300 digits) for integer string conversion: value has %zu digits; use sys.set_int_max_str_digits() to increase the limit",digits);
            _u_py_json_fail(parser,101,message,start);
            /* The full ValueError is longer than a JSON reason. */
            snprintf(parser->error.message,sizeof(parser->error.message),"%s",message);
            free(raw);_u_py_json_drop(value);return NULL;
        }
        if(!strcmp(raw,"-0")){raw[0]='0';raw[1]=0;}
        value->as.integer=raw;
    }
    return value;
}
static inline UPyJson *_u_py_json_parse_value(UPyJsonParser *parser,size_t depth) {
    if(depth>U_PY_JSON_DEPTH_MAX){_u_py_json_resource(parser,"native JSON nesting resource limit");return NULL;}
    _u_py_json_space(parser);size_t at=parser->position;
    if(at==parser->length)goto missing;
    uint32_t cp=parser->text[at];
    if(cp=='"')return _u_py_json_parse_string(parser);
    if(cp=='['||cp=='{') {
        bool object=cp=='{';parser->position++;
        UPyJson *parent=_u_py_json_node(object?UPJ_OBJECT:UPJ_ARRAY);
        if(!parent){_u_py_json_resource(parser,"native JSON allocation");return NULL;}
        _u_py_json_space(parser);
        if(parser->position<parser->length&&parser->text[parser->position]==(object?'}':']')){parser->position++;return parent;}
        for(;;){
            UPyJson *key=NULL,*value=NULL;
            if(object){
                if(parser->position==parser->length||parser->text[parser->position]!='"'){
                    _u_py_json_fail(parser,U_PY_JSON_DECODE_ERROR,"Expecting property name enclosed in double quotes",parser->position);goto bad_parent;
                }
                key=_u_py_json_parse_string(parser);if(!key)goto bad_parent;_u_py_json_space(parser);
                if(parser->position==parser->length||parser->text[parser->position]!=':'){
                    _u_py_json_fail(parser,U_PY_JSON_DECODE_ERROR,"Expecting ':' delimiter",parser->position);_u_py_json_drop(key);goto bad_parent;
                }
                parser->position++;
            }
            value=_u_py_json_parse_value(parser,depth+1);
            if(!value){_u_py_json_drop(key);goto bad_parent;}
            if(!_u_py_json_add(parent,key,value)){_u_py_json_drop(key);_u_py_json_drop(value);_u_py_json_resource(parser,"native JSON allocation or node resource limit");goto bad_parent;}
            _u_py_json_space(parser);
            if(parser->position<parser->length&&parser->text[parser->position]==(object?'}':']')){parser->position++;return parent;}
            if(parser->position==parser->length||parser->text[parser->position]!=','){
                _u_py_json_fail(parser,U_PY_JSON_DECODE_ERROR,"Expecting ',' delimiter",parser->position);goto bad_parent;
            }
            parser->position++;_u_py_json_space(parser);
        }
bad_parent:
        _u_py_json_drop(parent);return NULL;
    }
    UPyJson *value=NULL;
    if(_u_py_json_match(parser,"null"))value=_u_py_json_node(UPJ_NULL);
    else if(_u_py_json_match(parser,"true")){value=_u_py_json_node(UPJ_BOOL);if(value)value->as.boolean=true;}
    else if(_u_py_json_match(parser,"false"))value=_u_py_json_node(UPJ_BOOL);
    else if(_u_py_json_match(parser,"NaN")){value=_u_py_json_node(UPJ_FLOAT);if(value)value->as.number=NAN;}
    else if(_u_py_json_match(parser,"Infinity")){value=_u_py_json_node(UPJ_FLOAT);if(value)value->as.number=INFINITY;}
    else if(_u_py_json_match(parser,"-Infinity")){value=_u_py_json_node(UPJ_FLOAT);if(value)value->as.number=-INFINITY;}
    else if(cp=='-'||_u_py_json_digit(cp)){
        value=_u_py_json_parse_number(parser);if(!value&&!parser->error.code)goto missing;return value;
    }else goto missing;
    if(!value)_u_py_json_resource(parser,"native JSON allocation");
    return value;
missing:
    _u_py_json_fail(parser,U_PY_JSON_DECODE_ERROR,"Expecting value",at);return NULL;
}
static inline UPyJsonResult _u_py_json_read_n(const char *text,size_t length,bool strict) {
    UPyJsonParser parser={0};parser.strict=strict;
    if(length>U_PY_JSON_INPUT_MAX){_u_py_json_resource(&parser,"native JSON input resource limit");return parser.error;}
    UPyJsonText decoded={0};
    if(!text||!_u_py_json_decode_text(text,length,&decoded)){_u_py_json_resource(&parser,"native JSON text encoding or allocation domain");return parser.error;}
    parser.text=decoded.data;parser.length=decoded.length;
    UPyJson *value;
    if(parser.length&&parser.text[0]==0xfeff){_u_py_json_fail(&parser,U_PY_JSON_DECODE_ERROR,"Unexpected UTF-8 BOM (decode using utf-8-sig)",0);value=NULL;}
    else value=_u_py_json_parse_value(&parser,0);
    if(value){_u_py_json_space(&parser);if(parser.position!=parser.length){_u_py_json_fail(&parser,U_PY_JSON_DECODE_ERROR,"Extra data",parser.position);_u_py_json_drop(value);value=NULL;}}
    free(parser.text);parser.error.value=value;return parser.error;
}
static inline UPyJson *_u_py_json_loads(const char *text,bool strict) {
    UPyJsonResult result=_u_py_json_read_n(text,text?strlen(text):0,strict);
    if(result.code)u_py_throw(result.code,u_strdup(result.message));
    return result.value;
}
/* Literal Python str transport keeps raw NUL/surrogates out of ordinary S.
 * Generated hex is data only; the same checked decoder parses every byte. */
static inline UPyJson *_u_py_json_loads_hex(const char *hex,bool strict) {
    size_t count=strlen(hex);
    if((count&1)||count/2>U_PY_JSON_INPUT_MAX)u_py_throw(U_ERR_USER,"native JSON literal input resource or hex domain");
    char *text=malloc(count/2+1);if(!text)u_py_throw(U_ERR_USER,"native JSON literal input allocation");
    for(size_t i=0;i<count/2;i++){
        int a=_u_py_json_hex((unsigned char)hex[2*i]),b=_u_py_json_hex((unsigned char)hex[2*i+1]);
        if(a<0||b<0){free(text);u_py_throw(U_ERR_USER,"native JSON literal hex domain");}text[i]=(char)((a<<4)|b);
    }
    UPyJsonResult result=_u_py_json_read_n(text,count/2,strict);free(text);
    if(result.code)u_py_throw(result.code,u_strdup(result.message));
    return result.value;
}

typedef struct {
    bool ensure_ascii,sort_keys,allow_nan,indent_enabled;
    const char *indent,*item_separator,*key_separator;
} UPyJsonOptions;
typedef struct { char *data;size_t length,capacity;int code;char message[256]; } UPyJsonOutput;
static inline void _u_py_json_out_fail(UPyJsonOutput *out,int code,const char *message) {
    if(out->code)return;
    out->code=code;snprintf(out->message,sizeof(out->message),"%s",message);
}
static inline void _u_py_json_putn(UPyJsonOutput *out,const char *text,size_t length) {
    if(out->code)return;
    if(length>U_PY_JSON_OUTPUT_MAX-out->length){_u_py_json_out_fail(out,U_ERR_USER,"native JSON output resource limit");return;}
    size_t need=out->length+length+1;
    if(need>out->capacity){
        size_t next=out->capacity?out->capacity:64;while(next<need)next*=2;
        char *data=realloc(out->data,next);if(!data){_u_py_json_out_fail(out,U_ERR_USER,"native JSON output allocation");return;}
        out->data=data;out->capacity=next;
    }
    memcpy(out->data+out->length,text,length);out->length+=length;out->data[out->length]=0;
}
static inline void _u_py_json_put(UPyJsonOutput *out,const char *text){_u_py_json_putn(out,text,strlen(text));}
static inline void _u_py_json_utf8(UPyJsonOutput *out,uint32_t cp) {
    char bytes[4];size_t n=0;
    if(cp<0x80)bytes[n++]=(char)cp;
    else if(cp<0x800){bytes[n++]=(char)(0xc0|(cp>>6));bytes[n++]=(char)(0x80|(cp&63));}
    else if(cp<0x10000){bytes[n++]=(char)(0xe0|(cp>>12));bytes[n++]=(char)(0x80|((cp>>6)&63));bytes[n++]=(char)(0x80|(cp&63));}
    else{bytes[n++]=(char)(0xf0|(cp>>18));bytes[n++]=(char)(0x80|((cp>>12)&63));bytes[n++]=(char)(0x80|((cp>>6)&63));bytes[n++]=(char)(0x80|(cp&63));}
    _u_py_json_putn(out,bytes,n);
}
static inline void _u_py_json_encode_string(UPyJsonOutput *out,UPyJsonText text,bool ascii) {
    _u_py_json_put(out,"\"");
    for(size_t i=0;i<text.length&&!out->code;i++) {
        uint32_t cp=text.data[i];char escape[16];
        if(cp=='"'||cp=='\\'){escape[0]='\\';escape[1]=(char)cp;_u_py_json_putn(out,escape,2);}
        else if(cp=='\b')_u_py_json_put(out,"\\b");else if(cp=='\f')_u_py_json_put(out,"\\f");
        else if(cp=='\n')_u_py_json_put(out,"\\n");else if(cp=='\r')_u_py_json_put(out,"\\r");else if(cp=='\t')_u_py_json_put(out,"\\t");
        else if(cp<32 || (ascii&&cp>=127)) {
            if(cp<=0xffff)snprintf(escape,sizeof(escape),"\\u%04x",(unsigned)cp);
            else{cp-=0x10000;snprintf(escape,sizeof(escape),"\\u%04x\\u%04x",(unsigned)(0xd800+(cp>>10)),(unsigned)(0xdc00+(cp&1023)));}
            _u_py_json_put(out,escape);
        }else if(cp>=0xd800&&cp<=0xdfff)_u_py_json_out_fail(out,U_ERR_USER,"native JSON output contains surrogate outside ordinary S domain");
        else _u_py_json_utf8(out,cp);
    }
    _u_py_json_put(out,"\"");
}
static inline void _u_py_json_newline(UPyJsonOutput *out,const UPyJsonOptions *options,size_t depth) {
    if(!options->indent_enabled)return;
    _u_py_json_put(out,"\n");
    for(size_t i=0;i<depth&&!out->code;i++)_u_py_json_put(out,options->indent);
}
static inline void _u_py_json_encode(UPyJsonOutput *out,const UPyJson *value,const UPyJsonOptions *options,size_t depth) {
    if(out->code)return;
    if(!value || depth>U_PY_JSON_DEPTH_MAX){_u_py_json_out_fail(out,U_ERR_USER,"native JSON encoding node or nesting domain");return;}
    switch(value->kind){
        case UPJ_NULL:_u_py_json_put(out,"null");return;
        case UPJ_BOOL:_u_py_json_put(out,value->as.boolean?"true":"false");return;
        case UPJ_INT:_u_py_json_put(out,value->as.integer);return;
        case UPJ_FLOAT:{
            if(!isfinite(value->as.number)){
                if(!options->allow_nan){char message[256];snprintf(message,sizeof(message),"Out of range float values are not JSON compliant: %s",isnan(value->as.number)?"nan":signbit(value->as.number)?"-inf":"inf");_u_py_json_out_fail(out,101,message);return;}
                _u_py_json_put(out,isnan(value->as.number)?"NaN":signbit(value->as.number)?"-Infinity":"Infinity");return;
            }
            char *text=u_py_f64_repr(value->as.number);_u_py_json_put(out,text);free(text);return;
        }
        case UPJ_STRING:_u_py_json_encode_string(out,value->as.text,options->ensure_ascii);return;
        case UPJ_ARRAY:case UPJ_OBJECT:{
            bool object=value->kind==UPJ_OBJECT;size_t count=value->as.items.length;
            _u_py_json_put(out,object?"{":"[");if(!count){_u_py_json_put(out,object?"}":"]");return;}
            size_t *order=NULL;
            if(object&&options->sort_keys){
                order=malloc(count*sizeof(*order));if(!order){_u_py_json_out_fail(out,U_ERR_USER,"native JSON sort allocation");return;}
                /* Stable insertion sort; bounded input, exact codepoint ordering. */
                for(size_t i=0;i<count;i++){order[i]=i;size_t j=i;while(j&&_u_py_json_text_order(value->as.items.keys[order[j-1]]->as.text,value->as.items.keys[order[j]]->as.text)>0){size_t tmp=order[j];order[j]=order[j-1];order[j-1]=tmp;j--;}}
            }
            for(size_t i=0;i<count&&!out->code;i++){
                size_t index=order?order[i]:i;
                if(i)_u_py_json_put(out,options->item_separator);
                _u_py_json_newline(out,options,depth+1);
                if(object){_u_py_json_encode_string(out,value->as.items.keys[index]->as.text,options->ensure_ascii);_u_py_json_put(out,options->key_separator);}
                _u_py_json_encode(out,value->as.items.values[index],options,depth+1);
            }
            free(order);_u_py_json_newline(out,options,depth);_u_py_json_put(out,object?"}":"]");return;
        }
    }
    _u_py_json_out_fail(out,U_ERR_USER,"invalid native JSON kind");
}
static inline UPyJsonOutput _u_py_json_write(const UPyJson *value,const UPyJsonOptions *options) {
    UPyJsonOutput out={0};_u_py_json_put(&out,"");_u_py_json_encode(&out,value,options,0);return out;
}
static inline char *_u_py_json_dumps(UPyJson *value,bool ascii,bool sort,const char *indent,bool indented,const char *item,const char *key,bool allow_nan) {
    UPyJsonOptions options={ascii,sort,allow_nan,indented,indent,item,key};UPyJsonOutput out=_u_py_json_write(value,&options);
    if(out.code){free(out.data);u_py_throw(out.code,u_strdup(out.message));}return out.data;
}
static inline char *_u_py_json_indent(int32_t width) {
    if(width<0)width=0;
    if((uint32_t)width>U_PY_JSON_INPUT_MAX)u_py_throw(U_ERR_USER,"native JSON indent resource limit");
    char *text=malloc((size_t)width+1);if(!text)u_py_throw(U_ERR_USER,"native JSON indent allocation");
    memset(text,' ',(size_t)width);text[width]=0;return text;
}
static inline UPyJson *_u_py_json_array(UList *values) {
    if(!values || values->stride!=sizeof(UPyJson*))u_py_throw(U_ERR_USER,"native JSON array ABI");
    UPyJson *array=_u_py_json_node(UPJ_ARRAY);if(!array)u_py_throw(U_ERR_USER,"native JSON allocation");
    for(int32_t i=0;i<values->count;i++){
        UPyJson *value=*(UPyJson**)ulist_get_ptr(values,i);
        if(!_u_py_json_add(array,NULL,_u_py_json_keep(value))){_u_py_json_drop(value);_u_py_json_drop(array);u_py_throw(U_ERR_USER,"native JSON allocation");}
    }return array;
}
static inline UPyJson *_u_py_json_object(UList *keys,UList *values) {
    if(!keys||!values||keys->stride!=sizeof(UPyJson*)||values->stride!=sizeof(UPyJson*)||keys->count!=values->count)u_py_throw(U_ERR_USER,"native JSON object ABI");
    UPyJson *object=_u_py_json_node(UPJ_OBJECT);if(!object)u_py_throw(U_ERR_USER,"native JSON allocation");
    for(int32_t i=0;i<keys->count;i++){
        UPyJson *key=*(UPyJson**)ulist_get_ptr(keys,i),*value=*(UPyJson**)ulist_get_ptr(values,i);
        if(!key||key->kind!=UPJ_STRING){_u_py_json_drop(object);u_py_throw(U_ERR_USER,"native JSON key domain");}
        if(!_u_py_json_add(object,_u_py_json_keep(key),_u_py_json_keep(value))){_u_py_json_drop(key);_u_py_json_drop(value);_u_py_json_drop(object);u_py_throw(U_ERR_USER,"native JSON allocation");}
    }return object;
}
static inline bool _u_py_json_truth(UPyJson *value) {
    if(!value)u_py_throw(U_ERR_USER,"null native JSON value");
    switch(value->kind){case UPJ_NULL:return false;case UPJ_BOOL:return value->as.boolean;
        case UPJ_INT:return strcmp(value->as.integer,"0")!=0;case UPJ_FLOAT:return value->as.number!=0;
        case UPJ_STRING:return value->as.text.length!=0;default:return value->as.items.length!=0;}
}
static inline const char *_u_py_json_type_name(UPyJson *value) {
    static const char *names[]={"NoneType","bool","int","float","str","list","dict"};
    if(!value||value->kind>UPJ_OBJECT)u_py_throw(U_ERR_USER,"native JSON type domain");
    return names[value->kind];
}
static inline int32_t _u_py_json_length(UPyJson *value) {
    if(value->kind==UPJ_STRING)return (int32_t)value->as.text.length;
    if(value->kind==UPJ_ARRAY||value->kind==UPJ_OBJECT)return (int32_t)value->as.items.length;
    char message[128];snprintf(message,sizeof(message),"object of type '%s' has no len()",_u_py_json_type_name(value));u_py_throw(102,u_strdup(message));
}
static inline char *_u_py_json_text(UPyJson *value) {
    if(!value||value->kind!=UPJ_STRING)u_py_throw(U_ERR_USER,"native JSON text extraction requires a string");
    UPyJsonOutput out={0};_u_py_json_put(&out,"");
    for(size_t i=0;i<value->as.text.length;i++){
        uint32_t cp=value->as.text.data[i];
        if(!cp||(cp>=0xd800&&cp<=0xdfff)){free(out.data);u_py_throw(U_ERR_USER,"native JSON string outside ordinary S domain");}
        _u_py_json_utf8(&out,cp);
    }
    if(out.code){free(out.data);u_py_throw(out.code,u_strdup(out.message));}return out.data;
}
static inline bool _u_py_json_kind_is(UPyJson *value,const char *kind) {
    if(!strcmp(kind,"int"))return value->kind==UPJ_INT||value->kind==UPJ_BOOL;
    return !strcmp(_u_py_json_type_name(value),kind);
}
static inline UPyJson *_u_py_json_string(const char *text) {
    UPyJson *value=_u_py_json_node(UPJ_STRING);if(!value)u_py_throw(U_ERR_USER,"native JSON allocation");
    if(!text||!_u_py_json_decode_text(text,strlen(text),&value->as.text)){_u_py_json_drop(value);u_py_throw(U_ERR_USER,"native JSON string encoding domain");}return value;
}
static inline UPyJson *_u_py_json_int(int64_t number) {
    char text[32];snprintf(text,sizeof(text),"%lld",(long long)number);return _u_py_json_loads(text,true);
}
static inline UPyJson *_u_py_json_float(double number) {
    UPyJson *value=_u_py_json_node(UPJ_FLOAT);if(!value)u_py_throw(U_ERR_USER,"native JSON allocation");value->as.number=number;return value;
}
static inline UPyJson *_u_py_json_boolean(bool boolean) {
    UPyJson *value=_u_py_json_node(UPJ_BOOL);if(!value)u_py_throw(U_ERR_USER,"native JSON allocation");value->as.boolean=boolean;return value;
}
static inline void _u_py_json_repr_value(UPyJsonOutput *out,UPyJson *value,size_t depth) {
    if(depth>U_PY_JSON_DEPTH_MAX){_u_py_json_out_fail(out,U_ERR_USER,"native JSON repr resource limit");return;}
    switch(value->kind){
        case UPJ_NULL:_u_py_json_put(out,"None");return;
        case UPJ_BOOL:_u_py_json_put(out,value->as.boolean?"True":"False");return;
        case UPJ_INT:_u_py_json_put(out,value->as.integer);return;
        case UPJ_FLOAT:{char *text=u_py_f64_repr(value->as.number);_u_py_json_put(out,text);free(text);return;}
        case UPJ_STRING:{
            bool single=false,dbl=false;UPyJsonText text=value->as.text;
            for(size_t i=0;i<text.length;i++){single|=text.data[i]=='\'';dbl|=text.data[i]=='"';}
            char quote=single&&!dbl?'"':'\'';_u_py_json_putn(out,&quote,1);
            for(size_t i=0;i<text.length;i++){
                uint32_t cp=text.data[i];char escaped[16];
                if(cp==(uint32_t)quote||cp=='\\'){escaped[0]='\\';escaped[1]=(char)cp;_u_py_json_putn(out,escaped,2);}
                else if(cp=='\n')_u_py_json_put(out,"\\n");else if(cp=='\t')_u_py_json_put(out,"\\t");else if(cp=='\r')_u_py_json_put(out,"\\r");
                else if(!U_PY_IN(cp,printable)){snprintf(escaped,sizeof(escaped),cp<=255?"\\x%02x":cp<=65535?"\\u%04x":"\\U%08x",(unsigned)cp);_u_py_json_put(out,escaped);}
                else _u_py_json_utf8(out,cp);
            }
            _u_py_json_putn(out,&quote,1);return;
        }
        case UPJ_ARRAY:case UPJ_OBJECT:{
            bool object=value->kind==UPJ_OBJECT;_u_py_json_put(out,object?"{":"[");
            for(size_t i=0;i<value->as.items.length&&!out->code;i++){
                if(i)_u_py_json_put(out,", ");
                if(object){_u_py_json_repr_value(out,value->as.items.keys[i],depth+1);_u_py_json_put(out,": ");}
                _u_py_json_repr_value(out,value->as.items.values[i],depth+1);
            }
            _u_py_json_put(out,object?"}":"]");return;
        }
    }
}
static inline char *_u_py_json_repr(UPyJson *value) {
    UPyJsonOutput out={0};_u_py_json_put(&out,"");_u_py_json_repr_value(&out,value,0);
    if(out.code){free(out.data);u_py_throw(out.code,u_strdup(out.message));}return out.data;
}
static inline char *_u_py_json_str(UPyJson *value){return value->kind==UPJ_STRING?_u_py_json_text(value):_u_py_json_repr(value);}
static inline UPyJson *_u_py_json_get(UPyJson *value,UPyJson *key,UPyJson *fallback) {
    if(fallback&&value->kind!=UPJ_OBJECT){
        char message[128];snprintf(message,sizeof(message),"'%s' object has no attribute 'get'",_u_py_json_type_name(value));u_py_throw(107,u_strdup(message));
    }
    if(value->kind==UPJ_OBJECT){
        if(key->kind==UPJ_STRING){
            for(size_t i=0;i<value->as.items.length;i++)if(_u_py_json_text_equal(key->as.text,value->as.items.keys[i]->as.text))return _u_py_json_keep(value->as.items.values[i]);
        }else if(key->kind==UPJ_ARRAY||key->kind==UPJ_OBJECT){
            char message[96];snprintf(message,sizeof(message),"unhashable type: '%s'",_u_py_json_type_name(key));u_py_throw(102,u_strdup(message));
        }
        if(fallback)return _u_py_json_keep(fallback);
        u_py_throw(111,_u_py_json_repr(key));
    }
    if(value->kind==UPJ_ARRAY||value->kind==UPJ_STRING){
        if(key->kind!=UPJ_INT&&key->kind!=UPJ_BOOL){
            char message[128];snprintf(message,sizeof(message),value->kind==UPJ_ARRAY?"list indices must be integers or slices, not %s":"string indices must be integers, not '%s'",_u_py_json_type_name(key));u_py_throw(102,u_strdup(message));
        }
        int64_t index;
        if(key->kind==UPJ_BOOL)index=key->as.boolean?1:0;
        else {
            char *end;errno=0;long long parsed=strtoll(key->as.integer,&end,10);
            if(errno==ERANGE||*end)u_py_throw(103,"cannot fit 'int' into an index-sized integer");
            index=(int64_t)parsed;
        }
        int64_t length=(int64_t)(value->kind==UPJ_ARRAY?value->as.items.length:value->as.text.length);
        if(index<0)index+=length;
        if(index<0||index>=length)u_py_throw(103,value->kind==UPJ_ARRAY?"list index out of range":"string index out of range");
        if(value->kind==UPJ_ARRAY)return _u_py_json_keep(value->as.items.values[index]);
        UPyJson *character=_u_py_json_node(UPJ_STRING);if(!character)u_py_throw(U_ERR_USER,"native JSON allocation");
        character->as.text.data=malloc(sizeof(uint32_t));if(!character->as.text.data){_u_py_json_drop(character);u_py_throw(U_ERR_USER,"native JSON allocation");}
        character->as.text.length=1;character->as.text.data[0]=value->as.text.data[index];return character;
    }
    char message[128];snprintf(message,sizeof(message),"'%s' object is not subscriptable",_u_py_json_type_name(value));u_py_throw(102,u_strdup(message));
}
#endif
