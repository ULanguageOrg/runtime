/* Checked UTF-8 text files used by the native Python compiler components.
 * Handles are opaque. Descriptor lifetime is explicit/context-scoped; handle
 * allocations themselves do not establish general U automatic ownership.
 */
#ifndef U_PY_FILE_H
#define U_PY_FILE_H
#include <fcntl.h>
#define U_PY_FILE_READ_MAX (1024u*1024u)
#define U_PY_FILE_DECODE_MAX (3u*U_PY_FILE_READ_MAX)
#define U_PY_FILE_WRITE_MAX (16u*1024u*1024u)
typedef struct { FILE *stream; char *path; bool readable,writable,replace_errors; int newline; } UPyTextFile;
static int64_t _u_py_file_open_count=0;
static inline bool _u_py_file_os_error(int code) {return code==109 || (code>=112&&code<=117);}
static inline _Noreturn void _u_py_file_errno(int number,const char *path) {
    int code=number==ENOENT?112:number==EACCES||number==EPERM?113:number==EISDIR?114:number==ENOTDIR?115:number==EEXIST?116:109;
    char *quoted=path?u_py_text_repr(path):NULL;
    const char *reason=strerror(number);size_t size=strlen(reason)+(quoted?strlen(quoted):0)+64;
    char *message=malloc(size);if(!message)u_py_throw(U_ERR_USER,"native file error allocation");
    snprintf(message,size,path?"[Errno %d] %s: %s":"[Errno %d] %s",number,reason,quoted);
    free(quoted);u_py_throw(code,message);
}
static inline void _u_py_file_check(UPyTextFile *file) {
    if(!file)u_py_throw(U_ERR_USER,"null native text file");
    if(!file->stream)u_py_throw(101,"I/O operation on closed file.");
}
/* One UTF-8 step. Invalid spans are the maximal valid prefix consumed by
 * CPython's UTF-8 decoder for that error, not the nominal sequence width.
 * Both strict errors and replacement decoding use this same span contract. */
static inline size_t _u_py_file_utf8_step(const char *text,size_t length,size_t at,size_t *end,const char **reason) {
    unsigned char first=(unsigned char)text[at];size_t width=0;
    *end=at+1;*reason="invalid start byte";
    if(first<128)return 1;
    if(first>=0xc2&&first<=0xdf)width=2;
    else if(first>=0xe0&&first<=0xef)width=3;
    else if(first>=0xf0&&first<=0xf4)width=4;
    if(!width)return 0;
    *reason="invalid continuation byte";
    for(size_t j=1;j<width;j++){
        if(at+j==length){*end=length;*reason="unexpected end of data";return 0;}
        unsigned char next=(unsigned char)text[at+j];
        if((next&0xc0)!=0x80 || (j==1&&((first==0xe0&&next<0xa0)||(first==0xed&&next>=0xa0)||(first==0xf0&&next<0x90)||(first==0xf4&&next>=0x90)))){
            *end=at+j;return 0;
        }
    }
    return width;
}
/* Strict validation retains the exact UnicodeDecodeError span/message. */
static inline size_t _u_py_file_utf8(const char *text,size_t length) {
    size_t count=0;
    for(size_t at=0;at<length;){
        size_t end;const char *reason;size_t width=_u_py_file_utf8_step(text,length,at,&end,&reason);
        if(width){at+=width;count++;continue;}
        unsigned char first=(unsigned char)text[at];
        char *message=malloc(256);if(!message)u_py_throw(U_ERR_USER,"native UTF-8 error allocation");
        if(end-at==1)snprintf(message,256,"'utf-8' codec can't decode byte 0x%02x in position %zu: %s",first,at,reason);
        else snprintf(message,256,"'utf-8' codec can't decode bytes in position %zu-%zu: %s",at,end-1,reason);
        u_py_throw(110,message);
    }
    return count;
}
static inline char *_u_py_file_utf8_replace(const char *text,size_t length,size_t *out_length) {
    if(length>U_PY_FILE_READ_MAX)u_py_throw(U_ERR_USER,"native file replacement input resource limit");
    /* At most one three-byte replacement per input byte; no output truncation. */
    char *out=malloc(length*3+1);
    if(!out)u_py_throw(U_ERR_USER,"native UTF-8 replacement allocation");
    size_t used=0;
    for(size_t at=0;at<length;){
        size_t end;const char *reason;size_t width=_u_py_file_utf8_step(text,length,at,&end,&reason);
        if(width){memcpy(out+used,text+at,width);used+=width;at+=width;}
        else{out[used++]=(char)0xef;out[used++]=(char)0xbf;out[used++]=(char)0xbd;at=end;}
    }
    out[used]=0;*out_length=used;return out;
}
static inline UPyTextFile *_u_py_file_open(const char *path,const char *mode,int32_t newline) {
    if(!path || !mode || strlen(mode)!=1 || !strchr("rwax",mode[0]) || newline<0 || newline>4)
        u_py_throw(U_ERR_USER,"unsupported native UTF-8 file contract");
    struct stat st;
    /* Do not block on FIFOs or start writing devices while discovering the
     * regular-file contract. The descriptor is rechecked after open too.
     * CLOEXEC matches Python's non-inheritable descriptor default. */
    if(stat(path,&st)==0&&!S_ISREG(st.st_mode)&&!S_ISDIR(st.st_mode))
        u_py_throw(U_ERR_USER,"native text file requires a regular file");
    int flags=O_CLOEXEC|O_NONBLOCK|(mode[0]=='r'?O_RDONLY:O_WRONLY|O_CREAT);
    if(mode[0]=='a')flags|=O_APPEND;
    if(mode[0]=='x')flags|=O_EXCL;
    int descriptor=open(path,flags,0666);
    if(descriptor<0)_u_py_file_errno(errno,path);
    if(fstat(descriptor,&st)!=0){int saved=errno;close(descriptor);_u_py_file_errno(saved,path);}
    if(S_ISDIR(st.st_mode)){close(descriptor);_u_py_file_errno(EISDIR,path);}
    if(!S_ISREG(st.st_mode)){close(descriptor);u_py_throw(U_ERR_USER,"native text file requires a regular file");}
    if(mode[0]=='w'&&ftruncate(descriptor,0)!=0){int saved=errno;close(descriptor);_u_py_file_errno(saved,path);}
    int status=fcntl(descriptor,F_GETFL);
    if(status<0||fcntl(descriptor,F_SETFL,status&~O_NONBLOCK)<0){int saved=errno;close(descriptor);_u_py_file_errno(saved,path);}
    FILE *stream=fdopen(descriptor,mode[0]=='x'?"w":mode);
    if(!stream){int saved=errno;close(descriptor);_u_py_file_errno(saved,path);}
    UPyTextFile *file=calloc(1,sizeof(*file));
    if(!file){fclose(stream);u_py_throw(U_ERR_USER,"native file allocation");}
    file->path=strdup(path);if(!file->path){fclose(stream);free(file);u_py_throw(U_ERR_USER,"native file allocation");}
    file->stream=stream;file->readable=mode[0]=='r';file->writable=!file->readable;file->newline=newline;
    _u_py_file_open_count++;return file;
}
/* Replacement policy is verified for read-only UTF-8 handles. Write-side
 * surrogate/error policies require a separate encoder contract. */
static inline UPyTextFile *_u_py_file_open_replace(const char *path,const char *mode,int32_t newline) {
    if(!mode||strcmp(mode,"r"))u_py_throw(U_ERR_USER,"native replacement files require read-only mode");
    UPyTextFile *file=_u_py_file_open(path,mode,newline);file->replace_errors=true;return file;
}
static inline void _u_py_file_close(UPyTextFile *file) {
    if(!file)u_py_throw(U_ERR_USER,"null native text file");
    if(file->stream){FILE *stream=file->stream;file->stream=NULL;_u_py_file_open_count--;
        if(fclose(stream)!=0)_u_py_file_errno(errno,NULL);}
}
static inline void _u_py_file_finish(void *raw){_u_py_file_close((UPyTextFile*)raw);}
static inline UPyTextFile *_u_py_file_enter(UPyTextFile *file){_u_py_file_check(file);return file;}
static inline bool _u_py_file_closed(UPyTextFile *file){if(!file)u_py_throw(U_ERR_USER,"null native text file");return file->stream==NULL;}
static inline void _u_py_file_flush(UPyTextFile *file){_u_py_file_check(file);if(fflush(file->stream)!=0)_u_py_file_errno(errno,NULL);}
static inline char *_u_py_file_read_bytes(UPyTextFile *file,size_t *length) {
    _u_py_file_check(file);
    if(!file->readable)u_py_throw(117,"not readable");
    size_t capacity=4096,used=0;char *text=malloc(capacity+1);
    if(!text)u_py_throw(U_ERR_USER,"native file read allocation");
    for(;;){
        if(used==capacity){
            int next=fgetc(file->stream);
            if(next==EOF){if(ferror(file->stream)){int saved=errno;free(text);_u_py_file_errno(saved,NULL);}break;}
            if(capacity==U_PY_FILE_READ_MAX){free(text);u_py_throw(U_ERR_USER,"native file input resource limit");}
            capacity*=2;char *grown=realloc(text,capacity+1);
            if(!grown){free(text);u_py_throw(U_ERR_USER,"native file read allocation");}text=grown;text[used++]=(char)next;
        }
        size_t n=fread(text+used,1,capacity-used,file->stream);used+=n;
        if(n==0){if(ferror(file->stream)){int saved=errno;free(text);_u_py_file_errno(saved,NULL);}break;}
    }
    text[used]=0;
    /* Validation may throw; keep the buffer on the same cleanup stack. */
    UPyCleanup *buffer=u_py_cleanup_push(free,text);
    if(file->replace_errors){
        size_t decoded_length;char *decoded=_u_py_file_utf8_replace(text,used,&decoded_length);
        u_py_cleanup_leave(&buffer);text=decoded;used=decoded_length;
        buffer=u_py_cleanup_push(free,text);
    }else (void)_u_py_file_utf8(text,used);
    if(file->newline==0){size_t dest=0;
        for(size_t i=0;i<used;i++){if(text[i]=='\r'){text[dest++]='\n';if(i+1<used&&text[i+1]=='\n')i++;}else text[dest++]=text[i];}
        used=dest;text[used]=0;}
    if(u_py_cleanup_top!=buffer)abort();
    u_py_cleanup_top=buffer->prev;free(buffer);
    *length=used;return text;
}
static inline char *_u_py_file_read(UPyTextFile *file) {
    size_t length;char *text=_u_py_file_read_bytes(file,&length);
    if(memchr(text,0,length)){free(text);u_py_throw(U_ERR_USER,"native file text outside ordinary S domain");}return text;
}
static inline char *_u_py_file_read_path(const char *path,const char *mode,int32_t newline) {
    UPyTextFile *file=_u_py_file_open(path,mode,newline);
    UPyCleanup *cleanup=u_py_cleanup_push(_u_py_file_finish,file);
    char *text=_u_py_file_read(file);u_py_cleanup_leave(&cleanup);return text;
}
static inline char *_u_py_file_read_path_replace(const char *path,const char *mode,int32_t newline) {
    UPyTextFile *file=_u_py_file_open_replace(path,mode,newline);
    UPyCleanup *cleanup=u_py_cleanup_push(_u_py_file_finish,file);
    char *text=_u_py_file_read(file);u_py_cleanup_leave(&cleanup);return text;
}
static inline int32_t _u_py_file_write_n(UPyTextFile *file,const char *text,size_t length) {
    _u_py_file_check(file);
    if(!file->writable)u_py_throw(117,"not writable");
    if(length>U_PY_FILE_WRITE_MAX)u_py_throw(U_ERR_USER,"native file output resource limit");
    size_t count=_u_py_file_utf8(text,length);
    const char *bytes=text;size_t size=length;char *translated=NULL;
    if(file->newline==3||file->newline==4){
        size_t extra=0;if(file->newline==4)for(size_t i=0;i<length;i++)extra+=text[i]=='\n';
        if(extra>U_PY_FILE_WRITE_MAX-length)u_py_throw(U_ERR_USER,"native file output resource limit");
        translated=malloc(length+extra+1);if(!translated)u_py_throw(U_ERR_USER,"native file write allocation");
        size_t at=0;for(size_t i=0;i<length;i++){if(text[i]=='\n'){translated[at++]='\r';if(file->newline==4)translated[at++]='\n';}else translated[at++]=text[i];}
        bytes=translated;size=at;
    }
    size_t written=fwrite(bytes,1,size,file->stream);int saved=errno;free(translated);
    if(written!=size)_u_py_file_errno(saved?saved:EIO,NULL);
    return (int32_t)count;
}
static inline int32_t _u_py_file_write(UPyTextFile *file,const char *text){return _u_py_file_write_n(file,text,strlen(text));}
static inline int32_t _u_py_file_write_hex(UPyTextFile *file,const char *hex) {
    size_t n=strlen(hex);if((n&1)||n/2>U_PY_FILE_WRITE_MAX)u_py_throw(U_ERR_USER,"native file literal resource or hex domain");
    char *text=malloc(n/2+1);if(!text)u_py_throw(U_ERR_USER,"native file literal allocation");
    for(size_t i=0;i<n/2;i++){int a=_u_py_json_hex((unsigned char)hex[2*i]),b=_u_py_json_hex((unsigned char)hex[2*i+1]);
        if(a<0||b<0){free(text);u_py_throw(U_ERR_USER,"native file literal hex domain");}text[i]=(char)((a<<4)|b);}
    UPyCleanup *cleanup=u_py_cleanup_push(free,text);int32_t count=_u_py_file_write_n(file,text,n/2);u_py_cleanup_leave(&cleanup);return count;
}
/* Binary handles are lexically owned by the checked compiler scope.  No
 * text decoding, newline conversion, or NUL termination is used for data. */
typedef UPyTextFile UPyBinaryFile;
#define U_PY_BINARY_MAX (16u*1024u*1024u)
static inline UPyBinaryFile *_u_py_file_binary_open(const char *path,const char *mode){
    if(!path)u_py_throw(U_ERR_USER,"native binary path requires ordinary S");
    (void)_u_py_file_utf8(path,strlen(path));
    return _u_py_file_open(path,mode,1);
}
static inline void _u_py_file_binary_finish(void *raw){
    UPyBinaryFile *file=raw;if(!file)return;
    FILE *stream=file->stream;free(file->path);free(file);
    if(stream){_u_py_file_open_count--;if(fclose(stream)!=0)_u_py_file_errno(errno,NULL);}
}
static inline void _u_py_file_binary_close(UPyBinaryFile *file){_u_py_file_close(file);}
static inline void _u_py_file_binary_flush(UPyBinaryFile *file){_u_py_file_flush(file);}
static inline bool _u_py_file_binary_closed(UPyBinaryFile *file){return _u_py_file_closed(file);}
typedef struct {size_t length;unsigned char data[];} UPyBinaryData;
static inline UPyBinaryData *_u_py_file_binary_read(UPyBinaryFile *file,int32_t size){
    _u_py_file_check(file);if(!file->readable)u_py_throw(117,"not readable");
    if(size>0&&(uint32_t)size>U_PY_BINARY_MAX)u_py_throw(U_ERR_USER,"native binary read resource limit");
    size_t limit=size<0?U_PY_BINARY_MAX:(size_t)size;
    size_t capacity=limit<4096?limit:4096;
    UPyBinaryData *out=malloc(sizeof(*out)+capacity);if(!out)u_py_throw(U_ERR_USER,"native binary read allocation");
    size_t used=0;
    while(used<limit){
        if(used==capacity){size_t next=capacity*2;if(next>limit)next=limit;
            UPyBinaryData *grown=realloc(out,sizeof(*out)+next);if(!grown){free(out);u_py_throw(U_ERR_USER,"native binary read allocation");}out=grown;capacity=next;}
        size_t n=fread(out->data+used,1,capacity-used,file->stream);used+=n;
        if(ferror(file->stream)){int saved=errno;free(out);_u_py_file_errno(saved?saved:EIO,NULL);}
        if(!n||feof(file->stream))break;
    }
    if(size<0&&used==limit){int extra=fgetc(file->stream);
        if(extra!=EOF){free(out);u_py_throw(U_ERR_USER,"native binary read resource limit");}
        if(ferror(file->stream)){int saved=errno;free(out);_u_py_file_errno(saved?saved:EIO,NULL);}}
    out->length=used;return out;
}
/* Lexically owned immutable byte data, independent of its source stream. */
static inline UPyBinaryData *_u_py_file_binary_read_data(UPyBinaryFile *file,int32_t size){return _u_py_file_binary_read(file,size);}
static inline int32_t _u_py_bytes_len(const UPyBinaryData *data){return (int32_t)data->length;}
static inline int32_t _u_py_bytes_at(const UPyBinaryData *data,int32_t index){
    int64_t at=index;if(at<0)at+=(int64_t)data->length;
    if(at<0||(uint64_t)at>=data->length)u_py_throw(103,"index out of range");
    return data->data[at];
}
static inline bool _u_py_bytes_eq(const UPyBinaryData *data,const char *hex){
    size_t n=strlen(hex);if((n&1)||n/2!=data->length)return false;
    for(size_t i=0;i<data->length;i++){int a=_u_py_json_hex((unsigned char)hex[2*i]),b=_u_py_json_hex((unsigned char)hex[2*i+1]);if(a<0||b<0||data->data[i]!=(unsigned char)((a<<4)|b))return false;}
    return true;
}
static inline int32_t _u_py_file_binary_write_data(UPyBinaryFile *file,const UPyBinaryData *data){
    _u_py_file_check(file);if(!file->writable)u_py_throw(117,"not writable");
    size_t written=fwrite(data->data,1,data->length,file->stream);int saved=errno;
    if(written!=data->length)_u_py_file_errno(saved?saved:EIO,NULL);
    return (int32_t)written;
}
static inline int32_t _u_py_file_binary_read_len(UPyBinaryFile *file,int32_t size){
    UPyBinaryData *data=_u_py_file_binary_read(file,size);int32_t result=(int32_t)data->length;free(data);return result;
}
static inline int32_t _u_py_file_binary_read_at(UPyBinaryFile *file,int32_t size,int32_t index){
    UPyBinaryData *data=_u_py_file_binary_read(file,size);int64_t at=index;if(at<0)at+=(int64_t)data->length;
    if(at<0||(uint64_t)at>=data->length){free(data);u_py_throw(103,"index out of range");}
    int32_t result=data->data[at];free(data);return result;
}
static inline bool _u_py_file_binary_read_eq(UPyBinaryFile *file,int32_t size,const char *hex){
    UPyBinaryData *data=_u_py_file_binary_read(file,size);size_t n=strlen(hex);bool equal=!(n&1)&&n/2==data->length;
    for(size_t i=0;equal&&i<data->length;i++){int a=_u_py_json_hex((unsigned char)hex[2*i]),b=_u_py_json_hex((unsigned char)hex[2*i+1]);equal=a>=0&&b>=0&&data->data[i]==(unsigned char)((a<<4)|b);}
    free(data);return equal;
}
/* Fused strict UTF-8 encoding and binary write: no intermediate byte object. */
static inline int32_t _u_py_file_binary_write_utf8(UPyBinaryFile *file,const char *text){
    size_t n=strlen(text);if(n>U_PY_BINARY_MAX)u_py_throw(U_ERR_USER,"native binary write resource limit");
    (void)_u_py_file_utf8(text,n);
    _u_py_file_check(file);if(!file->writable)u_py_throw(117,"not writable");
    size_t written=fwrite(text,1,n,file->stream);int saved=errno;
    if(written!=n)_u_py_file_errno(saved?saved:EIO,NULL);
    return (int32_t)written;
}
static inline int32_t _u_py_file_binary_write_hex(UPyBinaryFile *file,const char *hex){
    _u_py_file_check(file);if(!file->writable)u_py_throw(117,"not writable");
    size_t n=strlen(hex);if((n&1)||n/2>U_PY_BINARY_MAX)u_py_throw(U_ERR_USER,"native binary write resource or hex domain");
    unsigned char *data=malloc(n/2+1);if(!data)u_py_throw(U_ERR_USER,"native binary write allocation");
    for(size_t i=0;i<n/2;i++){int a=_u_py_json_hex((unsigned char)hex[2*i]),b=_u_py_json_hex((unsigned char)hex[2*i+1]);if(a<0||b<0){free(data);u_py_throw(U_ERR_USER,"native binary write hex domain");}data[i]=(unsigned char)((a<<4)|b);}
    size_t written=fwrite(data,1,n/2,file->stream);int saved=errno;free(data);
    if(written!=n/2)_u_py_file_errno(saved?saved:EIO,NULL);
    return (int32_t)written;
}
static inline UPyJson *_u_py_json_load_file(UPyTextFile *file,bool strict) {
    size_t length;char *text=_u_py_file_read_bytes(file,&length);UPyJsonResult result=_u_py_json_read_n(text,length,strict);free(text);
    if(result.code)u_py_throw(result.code,u_strdup(result.message));
    return result.value;
}
/* Python json.dump uses iterencode, not all-at-once dumps. Scalar array
 * prefixes are yielded only AFTER scalar encoding succeeds. This matters for
 * partial files, closed-file error precedence and allow_nan=False. */
static inline void _u_py_json_file_chunk(UPyTextFile *file,UPyJsonOutput *chunk) {
    if(chunk->code){int code=chunk->code;char *message=u_strdup(chunk->message);free(chunk->data);u_py_throw(code,message);}
    UPyCleanup *cleanup=u_py_cleanup_push(free,chunk->data);(void)_u_py_file_write_n(file,chunk->data,chunk->length);u_py_cleanup_leave(&cleanup);
}
static inline UPyJsonOutput _u_py_json_file_prefix(const UPyJsonOptions *o,size_t depth,const char *separator) {
    UPyJsonOutput out={0};_u_py_json_put(&out,separator);_u_py_json_newline(&out,o,depth);return out;
}
static inline void _u_py_json_file_encode(UPyTextFile *file,UPyJson *value,const UPyJsonOptions *o,size_t depth) {
    if(depth>U_PY_JSON_DEPTH_MAX)u_py_throw(U_ERR_USER,"native JSON file nesting resource limit");
    if(value->kind!=UPJ_ARRAY&&value->kind!=UPJ_OBJECT){UPyJsonOutput scalar=_u_py_json_write(value,o);_u_py_json_file_chunk(file,&scalar);return;}
    bool object=value->kind==UPJ_OBJECT;size_t count=value->as.items.length;
    if(!count){(void)_u_py_file_write(file,object?"{}":"[]");return;}
    if(object){
        (void)_u_py_file_write(file,"{");
        if(o->indent_enabled){UPyJsonOutput start=_u_py_json_file_prefix(o,depth+1,"");_u_py_json_file_chunk(file,&start);}
        size_t *order=malloc(count*sizeof(*order));if(!order)u_py_throw(U_ERR_USER,"native JSON file sort allocation");
        UPyCleanup *cleanup=u_py_cleanup_push(free,order);
        for(size_t i=0;i<count;i++){order[i]=i;if(o->sort_keys){size_t j=i;while(j&&_u_py_json_text_order(value->as.items.keys[order[j-1]]->as.text,value->as.items.keys[order[j]]->as.text)>0){size_t temp=order[j];order[j]=order[j-1];order[j-1]=temp;j--;}}}
        for(size_t i=0;i<count;i++){
            if(i){UPyJsonOutput prefix=_u_py_json_file_prefix(o,depth+1,o->item_separator);_u_py_json_file_chunk(file,&prefix);}
            UPyJsonOutput key={0};_u_py_json_put(&key,"");_u_py_json_encode_string(&key,value->as.items.keys[order[i]]->as.text,o->ensure_ascii);_u_py_json_file_chunk(file,&key);
            (void)_u_py_file_write(file,o->key_separator);_u_py_json_file_encode(file,value->as.items.values[order[i]],o,depth+1);
        }
        u_py_cleanup_leave(&cleanup);
    }else{
        for(size_t i=0;i<count;i++){
            UPyJsonOutput prefix=_u_py_json_file_prefix(o,depth+1,i?o->item_separator:"[");UPyJson *child=value->as.items.values[i];
            if(child->kind==UPJ_ARRAY||child->kind==UPJ_OBJECT){_u_py_json_file_chunk(file,&prefix);_u_py_json_file_encode(file,child,o,depth+1);}
            else{_u_py_json_encode(&prefix,child,o,depth+1);_u_py_json_file_chunk(file,&prefix);}
        }
    }
    if(o->indent_enabled){UPyJsonOutput tail=_u_py_json_file_prefix(o,depth,"");_u_py_json_file_chunk(file,&tail);}
    (void)_u_py_file_write(file,object?"}":"]");
}
static inline void _u_py_json_dump_file(UPyJson *value,UPyTextFile *file,bool ascii,bool sort,const char *indent,bool indented,const char *item,const char *key,bool nan) {
    UPyJsonOptions options={ascii,sort,nan,indented,indent,item,key};_u_py_json_file_encode(file,value,&options,0);
}
#endif
