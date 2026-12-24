/* Verified POSIX string-path operations for native compiler components.
 * UTF-8 ordinary S is the input/output ABI. Bytes, fd paths, surrogateescape
 * output and arbitrary Python module/environment mutation are not emulated.
 */
#ifndef U_PY_OS_H
#define U_PY_OS_H
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(_WIN32) || defined(__wasm__)
#error "checked Python OS bindings require the verified POSIX native target"
#endif
#define U_PY_OS_TEXT_MAX (16u*1024u*1024u)
#define U_PY_OS_NAMES_MAX 65536u
#define U_PY_OS_WALK_MAX 65536u
#define U_PY_OS_DEPTH_MAX 512u
static inline void _u_py_os_text(const char *s) {
    if(!s)u_py_throw(U_ERR_USER,"null native OS string");
    size_t length=strlen(s);
    if(length>U_PY_OS_TEXT_MAX)u_py_throw(U_ERR_USER,"native OS text resource limit");
    for(size_t at=0;at<length;){size_t end;const char *reason;size_t width=_u_py_file_utf8_step(s,length,at,&end,&reason);
        if(!width)u_py_throw(U_ERR_USER,"native OS text outside UTF-8 ordinary S domain");at+=width;}
}
static inline char *_u_py_os_copy_n(const char *s,size_t n) {
    if(n>U_PY_OS_TEXT_MAX)u_py_throw(U_ERR_USER,"native OS text resource limit");
    char *out=malloc(n+1);if(!out)u_py_throw(U_ERR_USER,"native OS allocation");memcpy(out,s,n);out[n]=0;return out;
}
static inline char *_u_py_os_copy(const char *s){return _u_py_os_copy_n(s,strlen(s));}
static inline char *_u_py_os_join2(const char *a,const char *b) {
    size_t x=strlen(a),y=strlen(b);
    if(*b=='/'||!x)return _u_py_os_copy(b);
    size_t sep=a[x-1]!='/',n=x+sep+y;
    if(n>U_PY_OS_TEXT_MAX)u_py_throw(U_ERR_USER,"native OS text resource limit");
    char *out=malloc(n+1);if(!out)u_py_throw(U_ERR_USER,"native OS allocation");
    memcpy(out,a,x);if(sep)out[x]='/';memcpy(out+x+sep,b,y);out[n]=0;return out;
}
static inline char *_u_py_os_join(size_t count,const char *const *parts) {
    if(!count||count>64)u_py_throw(U_ERR_USER,"unsupported native path join arity");
    for(size_t i=0;i<count;i++)_u_py_os_text(parts[i]);
    char *out=_u_py_os_copy(parts[0]);UPyCleanup *guard=u_py_cleanup_push(free,out);
    for(size_t i=1;i<count;i++){char *next=_u_py_os_join2(out,parts[i]);u_py_cleanup_leave(&guard);out=next;guard=u_py_cleanup_push(free,out);}
    u_py_cleanup_top=guard->prev;free(guard);return out;
}
static inline char *_u_py_os_basename(const char *path){_u_py_os_text(path);const char *slash=strrchr(path,'/');return _u_py_os_copy(slash?slash+1:path);}
static inline char *_u_py_os_dirname(const char *path) {
    _u_py_os_text(path);const char *slash=strrchr(path,'/');size_t n=slash?(size_t)(slash-path)+1:0;
    bool all_slashes=true;for(size_t i=0;i<n;i++)if(path[i]!='/'){all_slashes=false;break;}
    if(!all_slashes)while(n&&path[n-1]=='/')n--;return _u_py_os_copy_n(path,n);
}
static inline size_t _u_py_os_extension_at(const char *path) {
    size_t n=strlen(path),base=0,dot=n;
    for(size_t i=0;i<n;i++){if(path[i]=='/'){base=i+1;dot=n;}else if(path[i]=='.')dot=i;}
    if(dot<n)for(size_t i=base;i<dot;i++)if(path[i]!='.')return dot;
    return n;
}
static inline char *_u_py_os_splitext_root(const char *path){_u_py_os_text(path);return _u_py_os_copy_n(path,_u_py_os_extension_at(path));}
static inline char *_u_py_os_splitext_ext(const char *path){_u_py_os_text(path);return _u_py_os_copy(path+_u_py_os_extension_at(path));}
static inline char *_u_py_os_normpath(const char *path) {
    _u_py_os_text(path);size_t n=strlen(path);if(!n)return _u_py_os_copy(".");
    char *out=malloc(n+2);size_t *starts=malloc((n+1)*sizeof(*starts));
    if(!out||!starts){free(out);free(starts);u_py_throw(U_ERR_USER,"native OS allocation");}
    size_t root=*path=='/'?1:0;if(root&&n>1&&path[1]=='/'&&(n==2||path[2]!='/'))root=2;
    size_t used=root,count=0;for(size_t i=0;i<root;i++)out[i]='/';
    for(size_t at=0;at<n;){while(at<n&&path[at]=='/')at++;size_t end=at;while(end<n&&path[end]!='/')end++;size_t len=end-at;
        if(!len)break;
        bool dot=len==1&&path[at]=='.',parent=len==2&&path[at]=='.'&&path[at+1]=='.';
        if(!dot){
            bool previous_parent=count&&used-starts[count-1]==2&&out[starts[count-1]]=='.'&&out[starts[count-1]+1]=='.';
            if(parent&&count&&!previous_parent){used=starts[--count];if(used>root)used--;}
            else if(!(parent&&root&&!count)){if(used>root)out[used++]='/';starts[count++]=used;memcpy(out+used,path+at,len);used+=len;}
        }
        at=end;
    }
    if(!used)out[used++]='.';out[used]=0;free(starts);return out;
}
static inline char *_u_py_os_getcwd(const char *sentinel) {
    if(!sentinel||*sentinel)u_py_throw(U_ERR_USER,"native getcwd requires empty sentinel");
    char *path=getcwd(NULL,0);if(!path)_u_py_file_errno(errno,NULL);
    UPyCleanup *guard=u_py_cleanup_push(free,path);_u_py_os_text(path);u_py_cleanup_top=guard->prev;free(guard);return path;
}
static inline char *_u_py_os_abspath(const char *path) {
    _u_py_os_text(path);if(*path=='/')return _u_py_os_normpath(path);
    char *cwd=_u_py_os_getcwd("");UPyCleanup *a=u_py_cleanup_push(free,cwd);
    char *joined=_u_py_os_join2(cwd,path);UPyCleanup *b=u_py_cleanup_push(free,joined);
    char *out=_u_py_os_normpath(joined);u_py_cleanup_leave(&b);u_py_cleanup_leave(&a);return out;
}
static inline char *_u_py_os_relpath(const char *path,const char *start) {
    _u_py_os_text(path);_u_py_os_text(start);if(!*path)u_py_throw(101,"no path specified");
    char *from=_u_py_os_abspath(start);UPyCleanup *a=u_py_cleanup_push(free,from);
    char *to=_u_py_os_abspath(path);UPyCleanup *b=u_py_cleanup_push(free,to);
    size_t f=0,t=0;while(from[f]=='/')f++;while(to[t]=='/')t++;
    while(from[f]&&to[t]){size_t fe=f,te=t;while(from[fe]&&from[fe]!='/')fe++;while(to[te]&&to[te]!='/')te++;
        if(fe-f!=te-t||memcmp(from+f,to+t,fe-f))break;f=fe;t=te;while(from[f]=='/')f++;while(to[t]=='/')t++;}
    size_t up=0;for(size_t at=f;from[at];){up++;while(from[at]&&from[at]!='/')at++;while(from[at]=='/')at++;}
    size_t rest=strlen(to+t),n=up*3+rest;if(n>U_PY_OS_TEXT_MAX)u_py_throw(U_ERR_USER,"native OS text resource limit");
    char *out=malloc(n+2);if(!out)u_py_throw(U_ERR_USER,"native OS allocation");size_t used=0;
    for(size_t i=0;i<up;i++){if(used)out[used++]='/';out[used++]='.';out[used++]='.';}
    if(rest){if(used)out[used++]='/';memcpy(out+used,to+t,rest);used+=rest;}
    if(!used)out[used++]='.';out[used]=0;u_py_cleanup_leave(&b);u_py_cleanup_leave(&a);return out;
}
static inline bool _u_py_os_exists(const char *path){_u_py_os_text(path);struct stat st;return stat(path,&st)==0;}
static inline bool _u_py_os_isfile(const char *path){_u_py_os_text(path);struct stat st;return stat(path,&st)==0&&S_ISREG(st.st_mode);}
static inline bool _u_py_os_isdir(const char *path){_u_py_os_text(path);struct stat st;return stat(path,&st)==0&&S_ISDIR(st.st_mode);}
static int64_t _u_py_os_open_dirs=0;
static inline void _u_py_os_closedir(void *raw){DIR *dir=raw;closedir(dir);_u_py_os_open_dirs--;}
typedef struct {char **items;size_t count,capacity;} UPyOsNames;
static inline void _u_py_os_free_names(void *raw){UPyOsNames *names=raw;for(size_t i=0;i<names->count;i++)free(names->items[i]);free(names->items);free(names);}
static inline UPyOsNames *_u_py_os_names(const char *path) {
    _u_py_os_text(path);DIR *dir=opendir(path);if(!dir)_u_py_file_errno(errno,path);_u_py_os_open_dirs++;
    UPyCleanup *d=u_py_cleanup_push(_u_py_os_closedir,dir);
    UPyOsNames *names=calloc(1,sizeof(*names));if(!names)u_py_throw(U_ERR_USER,"native OS allocation");
    UPyCleanup *guard=u_py_cleanup_push(_u_py_os_free_names,names);
    for(;;){errno=0;struct dirent *entry=readdir(dir);if(!entry){if(errno)_u_py_file_errno(errno,path);break;}
        if(!strcmp(entry->d_name,".")||!strcmp(entry->d_name,".."))continue;
        if(names->count==U_PY_OS_NAMES_MAX)u_py_throw(U_ERR_USER,"native directory entry resource limit");
        _u_py_os_text(entry->d_name);
        if(names->count==names->capacity){size_t cap=names->capacity?names->capacity*2:16;char **items=realloc(names->items,cap*sizeof(*items));if(!items)u_py_throw(U_ERR_USER,"native OS allocation");names->items=items;names->capacity=cap;}
        names->items[names->count++]=_u_py_os_copy(entry->d_name);
    }
    u_py_cleanup_top=guard->prev;free(guard);u_py_cleanup_leave(&d);return names;
}
/* The concrete U list type is declared after u_runtime.h. Expand at the call
 * site, where codegen has registered its char* monomorphization. */
#define _u_py_os_listdir(PATH_) ({ \
    UPyOsNames *_u_os_names=_u_py_os_names((PATH_)); \
    UPyCleanup *_u_os_guard=u_py_cleanup_push(_u_py_os_free_names,_u_os_names); \
    UList_char_ptr *_u_os_out=u_list_new_char_ptr((int32_t)_u_os_names->count); \
    for(size_t _u_os_i=0;_u_os_i<_u_os_names->count;_u_os_i++){ \
        u_list_push_char_ptr(_u_os_out,_u_os_names->items[_u_os_i]);_u_os_names->items[_u_os_i]=NULL; \
    } \
    u_py_cleanup_leave(&_u_os_guard);_u_os_out; })
static inline void _u_py_os_remove(const char *path){_u_py_os_text(path);if(unlink(path)!=0)_u_py_file_errno(errno,path);}
static inline void _u_py_os_unlink(const char *path){_u_py_os_remove(path);}
static inline void _u_py_os_chmod(const char *path,int32_t mode){_u_py_os_text(path);if(chmod(path,(mode_t)mode)!=0)_u_py_file_errno(errno,path);}
static inline void _u_py_os_mkdirs(const char *name,int32_t mode,bool exist_ok,size_t depth) {
    if(depth>U_PY_OS_DEPTH_MAX)u_py_throw(U_ERR_USER,"native directory recursion resource limit");
    char *head=_u_py_os_dirname(name);UPyCleanup *h=u_py_cleanup_push(free,head);
    char *tail=_u_py_os_basename(name);UPyCleanup *t=u_py_cleanup_push(free,tail);
    if(!*tail){char *next_head=_u_py_os_dirname(head),*next_tail=_u_py_os_basename(head);u_py_cleanup_leave(&t);u_py_cleanup_leave(&h);head=next_head;tail=next_tail;h=u_py_cleanup_push(free,head);t=u_py_cleanup_push(free,tail);}
    if(*head&&*tail&&!_u_py_os_exists(head)){
        /* Python ignores only FileExistsError from recursive parent creation. */
        UExcHandler *handler=calloc(1,sizeof(*handler));if(!handler)u_py_throw(U_ERR_USER,"native OS allocation");
        handler->prev=u_current_handler;handler->cleanup_mark=u_py_cleanup_top;u_current_handler=handler;
        if(setjmp(handler->env)==0){_u_py_os_mkdirs(head,0777,exist_ok,depth+1);u_pop_handler(handler);free(handler);}
        else{u_pop_handler(handler);int code=handler->code;const char *message=handler->message;free(handler);if(code!=116)u_py_throw(code,message);}
        if(!strcmp(tail,".")){u_py_cleanup_leave(&t);u_py_cleanup_leave(&h);return;}
    }
    if(mkdir(name,(mode_t)mode)!=0){int number=errno;if(!exist_ok||!_u_py_os_isdir(name))_u_py_file_errno(number,name);}
    u_py_cleanup_leave(&t);u_py_cleanup_leave(&h);
}
static inline void _u_py_os_makedirs(const char *name,int32_t mode,bool exist_ok){_u_py_os_text(name);_u_py_os_mkdirs(name,mode,exist_ok,0);}

typedef struct {char *name,*resolved;} UPyOsSeen;
typedef struct {char **owned;size_t count,capacity;UPyOsSeen *seen;size_t seen_count,seen_capacity,steps;} UPyOsWalk;
static inline void _u_py_os_walk_free(void *raw){UPyOsWalk *s=raw;for(size_t i=0;i<s->count;i++)free(s->owned[i]);free(s->owned);free(s->seen);free(s);}
static inline char *_u_py_os_keep(UPyOsWalk *s,char *value){
    if(s->count==s->capacity){size_t cap=s->capacity?s->capacity*2:32;char **items=realloc(s->owned,cap*sizeof(*items));if(!items){free(value);u_py_throw(U_ERR_USER,"native OS allocation");}s->owned=items;s->capacity=cap;}
    s->owned[s->count++]=value;return value;
}
static inline char *_u_py_os_readlink(UPyOsWalk *s,const char *path){
    size_t cap=256;
    for(;;){char *value=_u_py_os_keep(s,malloc(cap+1));if(!value)u_py_throw(U_ERR_USER,"native OS allocation");
        ssize_t n=readlink(path,value,cap);if(n<0)_u_py_file_errno(errno,path);
        if((size_t)n<cap){value[n]=0;_u_py_os_text(value);return value;}
        if(cap==U_PY_OS_TEXT_MAX)u_py_throw(U_ERR_USER,"native symlink target resource limit");cap*=2;
    }
}
static inline char *_u_py_os_resolve(UPyOsWalk *s,char *path,const char *input,bool strict,bool *ok,size_t depth){
    if(depth>U_PY_OS_DEPTH_MAX)u_py_throw(U_ERR_USER,"native symlink recursion resource limit");
    char *rest=_u_py_os_keep(s,_u_py_os_copy(input));if(*rest=='/'){rest++;path=_u_py_os_keep(s,_u_py_os_copy("/"));}
    while(*rest){if(++s->steps>U_PY_OS_WALK_MAX)u_py_throw(U_ERR_USER,"native realpath walk resource limit");
        char *name=rest,*slash=strchr(rest,'/');if(slash){*slash=0;rest=slash+1;}else rest+=strlen(rest);
        if(!*name||!strcmp(name,"."))continue;
        if(!strcmp(name,"..")){
            if(*path){char *tail=_u_py_os_keep(s,_u_py_os_basename(path));path=_u_py_os_keep(s,_u_py_os_dirname(path));
                if(!strcmp(tail,"..")){path=_u_py_os_keep(s,_u_py_os_join2(path,".."));path=_u_py_os_keep(s,_u_py_os_join2(path,".."));}}
            else path=_u_py_os_keep(s,_u_py_os_copy(".."));continue;
        }
        char *next=_u_py_os_keep(s,_u_py_os_join2(path,name));struct stat st;bool link=false;
        if(lstat(next,&st)!=0){if(strict)_u_py_file_errno(errno,next);}else link=S_ISLNK(st.st_mode);
        if(!link){path=next;continue;}
        size_t index=0;while(index<s->seen_count&&strcmp(s->seen[index].name,next))index++;
        if(index<s->seen_count){
            if(s->seen[index].resolved){path=s->seen[index].resolved;continue;}
            if(strict){if(stat(next,&st)!=0)_u_py_file_errno(errno,next);u_py_throw(U_ERR_USER,"native symlink changed during resolution");}
            *ok=false;return _u_py_os_keep(s,_u_py_os_join2(next,rest));
        }
        if(s->seen_count==s->seen_capacity){size_t cap=s->seen_capacity?s->seen_capacity*2:16;UPyOsSeen *seen=realloc(s->seen,cap*sizeof(*seen));if(!seen)u_py_throw(U_ERR_USER,"native OS allocation");s->seen=seen;s->seen_capacity=cap;}
        s->seen[index]=(UPyOsSeen){next,NULL};s->seen_count++;
        char *target=_u_py_os_readlink(s,next);path=_u_py_os_resolve(s,path,target,strict,ok,depth+1);
        if(!*ok)return _u_py_os_keep(s,_u_py_os_join2(path,rest));
        s->seen[index].resolved=path;
    }
    *ok=true;return path;
}
static inline char *_u_py_os_realpath(const char *path,bool strict){
    _u_py_os_text(path);UPyOsWalk *s=calloc(1,sizeof(*s));if(!s)u_py_throw(U_ERR_USER,"native OS allocation");UPyCleanup *guard=u_py_cleanup_push(_u_py_os_walk_free,s);
    bool ok=true;char *base=_u_py_os_keep(s,_u_py_os_copy(""));char *resolved=_u_py_os_resolve(s,base,path,strict,&ok,0);
    char *out=_u_py_os_abspath(resolved);u_py_cleanup_leave(&guard);return out;
}

#ifdef U_PY_OS_ENV_SNAPSHOT
extern char **environ;
static char **_u_py_os_environment=NULL;
static size_t _u_py_os_environment_count=0;
static const char *_u_py_os_environment_error=NULL;
/* Python os.environ is a startup snapshot, not a live getenv wrapper. Only
 * programs using this verified binding emit the constructor. Resource failure
 * is retained and thrown at the checked read, where a handler can exist. */
static void __attribute__((constructor)) _u_py_os_environment_init(void){
    size_t count=0,total=0;while(environ&&environ[count]){size_t n=strlen(environ[count])+1;if(count==U_PY_OS_NAMES_MAX||n>U_PY_OS_TEXT_MAX-total){_u_py_os_environment_error="native environment snapshot resource limit";return;}total+=n;count++;}
    char **items=calloc(count+1,sizeof(*items));if(!items){_u_py_os_environment_error="native OS allocation";return;}
    for(size_t i=0;i<count;i++){items[i]=strdup(environ[i]);if(!items[i]){for(size_t j=0;j<i;j++)free(items[j]);free(items);_u_py_os_environment_error="native OS allocation";return;}}
    _u_py_os_environment=items;_u_py_os_environment_count=count;
}
static inline char *_u_py_os_env_get(const char *key){
    _u_py_os_text(key);if(_u_py_os_environment_error)u_py_throw(U_ERR_USER,_u_py_os_environment_error);
    size_t n=strlen(key);if(!n||strchr(key,'='))return NULL;
    for(size_t i=0;i<_u_py_os_environment_count;i++){const char *entry=_u_py_os_environment[i];if(!strncmp(entry,key,n)&&entry[n]=='='){const char *value=entry+n+1;_u_py_os_text(value);return _u_py_os_copy(value);}}
    return NULL;
}
static inline char *_u_py_os_env_get_default(const char *key,const char *fallback){_u_py_os_text(fallback);char *value=_u_py_os_env_get(key);return value?value:_u_py_os_copy(fallback);}
#endif
#endif
