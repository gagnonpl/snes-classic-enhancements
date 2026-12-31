/* Three-way JSON graft: merge the edits BASE -> PATCHED into LIVE.
 * The caller verifies BASE and PATCHED against the existing firmware recipe.
 * All source files are read-only. Write only to a staging file. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <stdint.h>
#include <stdarg.h>
#include <errno.h>
#include <math.h>

#define LIMIT (4u * 1024u * 1024u)
#define TOKEN_LIMIT (1 << 18)
#define DEPTH 128

typedef struct {
    size_t start, end;
    int next, first, last, count, key;
    char type;
} Token;
typedef struct {
    const char *name;
    char *s;
    size_t len, pos;
    Token *t;
    int n, cap;
} Doc;
typedef struct { Doc *d; int i; } Ref;
static FILE *out;
static int failed;
static char where[1024] = "$";
static size_t where_len = 1;

static void error(const char *fmt, ...) {
    if (failed) return;
    fprintf(stderr, "UI merge refused at %s: ", where);
    va_list ap;
    va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap);
    fputc('\n',stderr);
    failed = 1;
}
static int valid(Ref r) { return r.i >= 0; }
static Token *tok(Ref r) { return &r.d->t[r.i]; }
static Ref ref(Doc *d,int i) { Ref r={d,i}; return r; }
static Ref none(Doc *d) { return ref(d,-1); }
static Ref first(Ref r) { return ref(r.d,tok(r)->first); }
static Ref next(Ref r) { return ref(r.d,tok(r)->next); }
static Ref key(Ref r) { return ref(r.d,tok(r)->key); }
static int raw_eq(Ref a,Ref b) {
    if(!valid(a)||!valid(b)) return !valid(a)&&!valid(b);
    size_t n=tok(a)->end-tok(a)->start;
    return n==tok(b)->end-tok(b)->start &&
           !memcmp(a.d->s+tok(a)->start,b.d->s+tok(b)->start,n);
}
/* All structural names and IDs produced by the firmware and recipe use
 * plain ASCII. Refuse escaped object keys instead of treating alternate
 * spellings of the same key as independent keys. Strings used as values
 * can contain all standard JSON escapes. */
static int str_eq(Ref r,const char *s) {
    return valid(r)&&tok(r)->type=='"' &&
           tok(r)->end-tok(r)->start==strlen(s)+2 &&
           !memcmp(r.d->s+tok(r)->start+1,s,strlen(s));
}
static Ref member(Ref r,Ref k) {
    if(!valid(r)||tok(r)->type!='{')return none(r.d);
    for(Ref v=first(r);valid(v);v=next(v))
        if(raw_eq(key(v),k))return v;
    return none(r.d);
}
static Ref named(Ref r,const char *k) {
    if(!valid(r)||tok(r)->type!='{')return none(r.d);
    for(Ref v=first(r);valid(v);v=next(v))
        if(str_eq(key(v),k))return v;
    return none(r.d);
}
static void ws(Doc *d) {
    while(d->pos<d->len && strchr(" \t\r\n",d->s[d->pos]) && d->s[d->pos])d->pos++;
}
static char peek(Doc *d) { return d->pos<d->len?d->s[d->pos]:0; }
static int alloc_tok(Doc *d,char type) {
    if(d->n==TOKEN_LIMIT){error("too many JSON tokens in %s",d->name);return -1;}
    if(d->n==d->cap) {
        int cap=d->cap?d->cap*2:1024;
        Token *t=realloc(d->t,(size_t)cap*sizeof(*t));
        if(!t){error("out of memory");return -1;}
        d->t=t;d->cap=cap;
    }
    int i=d->n++;
    d->t[i]=(Token){.start=d->pos,.type=type,.next=-1,.first=-1,.last=-1,.key=-1};
    return i;
}
static int parse(Doc *d,int depth,int iskey) {
    if(failed)return -1;
    ws(d);
    if(depth>DEPTH||d->pos==d->len){error("invalid or too deeply nested JSON in %s",d->name);return -1;}
    char c=peek(d);
    int i=alloc_tok(d,c);
    if(i<0)return -1;
    if(c=='"' ) {
        d->pos++;
        while(d->pos<d->len && peek(d)!='"') {
            unsigned char ch=(unsigned char)d->s[d->pos++];
            if(ch<32)goto bad;
            if(ch=='\\') {
                if(iskey){error("escaped object key in %s",d->name);return -1;}
                if(d->pos==d->len)goto bad;
                ch=(unsigned char)d->s[d->pos++];
                if(ch=='u') {
                    for(int j=0;j<4;j++)if(d->pos==d->len||
                         !isxdigit((unsigned char)d->s[d->pos++]))goto bad;
                } else if(!ch||!strchr("\"\\/bfnrt",ch)) goto bad;
            }
        }
        if(peek(d)!='"')goto bad;
        d->pos++;
    } else if(c=='{'||c=='[') {
        char end=c=='{'?'}':']';
        d->pos++;ws(d);
        if(peek(d)!=end)for(;;) {
            int k=-1;
            if(c=='{') {
                if(peek(d)!='"')goto bad;
                k=parse(d,depth+1,1); if(k<0)return -1;
                ws(d); if(peek(d)!=':')goto bad;
                d->pos++;
                if(valid(member(ref(d,i),ref(d,k)))){error("duplicate object key in %s",d->name);return -1;}
            }
            int child=parse(d,depth+1,0);if(child<0)return -1;
            d->t[child].key=k;
            if(d->t[i].last>=0)d->t[d->t[i].last].next=child;
            else d->t[i].first=child;
            d->t[i].last=child;d->t[i].count++;
            ws(d);if(peek(d)==end)break;
            if(peek(d)!=',')goto bad;
            d->pos++;ws(d);
        }
        d->pos++;
    } else if(c=='t'||c=='f'||c=='n') {
        const char *s=c=='t'?"true":c=='f'?"false":"null";size_t n=strlen(s);
        if(d->len-d->pos<n||memcmp(d->s+d->pos,s,n))goto bad;
        d->pos+=n;
    } else {
        d->t[i].type='0';
        if(peek(d)=='-')d->pos++;
        if(peek(d)=='0')d->pos++;
        else {
            if(peek(d)<'1'||peek(d)>'9')goto bad;
            do {d->pos++;}while(isdigit((unsigned char)peek(d)));
        }
        if(peek(d)=='.') {
            d->pos++;if(!isdigit((unsigned char)peek(d)))goto bad;
            while(isdigit((unsigned char)peek(d)))d->pos++;
        }
        if(peek(d)=='e'||peek(d)=='E') {
            d->pos++;if(peek(d)=='+'||peek(d)=='-')d->pos++;
            if(!isdigit((unsigned char)peek(d)))goto bad;
            while(isdigit((unsigned char)peek(d)))d->pos++;
        }
    }
    d->t[i].end=d->pos;
    return i;
bad:
    error("invalid JSON in %s at byte %lu",d->name,(unsigned long)d->pos);return -1;
}
static int load(Doc *d,const char *path) {
    d->name=path;
    FILE *f=fopen(path,"rb");
    if(!f){perror(path);return 0;}
    long size;
    if(fseek(f,0,SEEK_END)||(size=ftell(f))<0||(unsigned long)size>LIMIT||fseek(f,0,SEEK_SET)) {
        fprintf(stderr,"Invalid or oversized input: %s\n",path);fclose(f);return 0;
    }
    d->len=(size_t)size;
    d->s=malloc(d->len+1);
    if(!d->s||fread(d->s,1,d->len,f)!=d->len){fclose(f);return 0;}
    fclose(f);d->s[d->len]=0;
    if(parse(d,0,0)!=0)return 0;
    ws(d);
    if(d->pos!=d->len){error("extra content in %s",path);return 0;}
    return 1;
}
static int equal(Ref a,Ref b) {
    if(raw_eq(a,b))return 1;
    if(!valid(a)||!valid(b)||tok(a)->type!=tok(b)->type)return 0;
    if(tok(a)->type=='{') {
        if(tok(a)->count!=tok(b)->count)return 0;
        for(Ref x=first(a);valid(x);x=next(x))
            if(!equal(x,member(b,key(x))))return 0;
        return 1;
    }
    if(tok(a)->type=='[') {
        if(tok(a)->count!=tok(b)->count)return 0;
        Ref x=first(a),y=first(b);
        for(;valid(x);x=next(x),y=next(y))if(!equal(x,y))return 0;
        return 1;
    }
    if(tok(a)->type=='0') {
        /* The stock exporter and host JSON serializer use different
         * exponent spellings (e.g. -2.4e-7 vs -2.4e-07). */
        errno=0;
        long double av=strtold(a.d->s+tok(a)->start,NULL);
        if(errno||!isfinite(av))return 0;
        long double bv=strtold(b.d->s+tok(b)->start,NULL);
        return !errno&&isfinite(bv)&&av==bv;
    }
    return 0;
}
/* Output compact JSON, including untouched subtrees. The NES integration
 * still uses a few exact compact-JSON patterns on its private UI copy. */
static void emit(Ref r) {
    if(!valid(r)||failed)return;
    char type=tok(r)->type;
    if(type=='{'||type=='[') {
        int n=0;
        fputc(type,out);
        for(Ref v=first(r);valid(v);v=next(v)) {
            if(n++)fputc(',',out);
            if(type=='{'){emit(key(v));fputc(':',out);}
            emit(v);
        }
        fputc(type=='{'?'}':']',out);
    } else fwrite(r.d->s+tok(r)->start,1,tok(r)->end-tok(r)->start,out);
}
static void comma(int *n) { if((*n)++)fputc(',',out); }
static void pop(size_t n) {where_len=n;where[n]=0;}
static size_t push(Ref r,int index) {
    size_t old=where_len;
    if(valid(r)&&tok(r)->type=='"') {
        size_t n=tok(r)->end-tok(r)->start-2;
        if(n+2<sizeof(where)-where_len) {
            where[where_len++]='.';
            memcpy(where+where_len,r.d->s+tok(r)->start+1,n);
            where_len+=n;where[where_len]=0;
        }
    } else {
        int n=snprintf(where+where_len,sizeof(where)-where_len,"[%d]",index);
        if(n>=0&&(size_t)n<sizeof(where)-where_len)where_len+=(size_t)n;
        else where[where_len]=0;
    }
    return old;
}
static Ref identity(Ref r,int mode) {
    if(mode==1)return named(r,"id");
    if(mode==2&&tok(r)->type=='"')return r;
    return none(r.d);
}
static Ref byid(Ref arr,Ref id,int mode) {
    for(Ref r=first(arr);valid(r);r=next(r))if(raw_eq(identity(r,mode),id))return r;
    return none(arr.d);
}
static int plain_string(Ref r) {
    return valid(r)&&tok(r)->type=='"'&&
        !memchr(r.d->s+tok(r)->start+1,'\\',tok(r)->end-tok(r)->start-2);
}
static int unique_ids(Ref r,int mode) {
    for(Ref x=first(r);valid(x);x=next(x)) {
        Ref id=identity(x,mode);
        if(!plain_string(id))return 0;
        for(Ref y=next(x);valid(y);y=next(y))
            if(raw_eq(id,identity(y,mode)))return 0;
    }
    return 1;
}
static int integer_string(Ref r) {
    if(!valid(r)||tok(r)->type!='"')return -1;
    int n=0;
    size_t end=tok(r)->end-1;
    for(size_t i=tok(r)->start+1;i<end;i++) {
        char c=r.d->s[i];
        if(c<'0'||c>'9'||n>100000000)return -1;
        n=n*10+c-'0';
    }
    return n;
}
static void emit_resource(Ref r,int group) {
    if(group<0){emit(r);return;}
    int n=0;
    fputc('{',out);
    for(Ref v=first(r);valid(v);v=next(v)) {
        comma(&n);emit(key(v));fputc(':',out);
        if(str_eq(key(v),"groupId"))fprintf(out,"\"%d\"",group);
        else emit(v);
    }
    fputc('}',out);
}
static void merge(Ref b,Ref p,Ref l);
static void merge_obj(Ref b,Ref p,Ref l) {
    int n=0;
    fputc('{',out);
    for(Ref v=first(l);valid(v)&&!failed;v=next(v)) {
        Ref bv=member(b,key(v)),pv=member(p,key(v));
        size_t old=push(key(v),0);
        comma(&n);emit(key(v));fputc(':',out);
        if(!valid(bv)&&valid(pv))error("key added by both mods");
        else if(!valid(bv))emit(v);
        else if(!valid(pv))error("recipe deletes an object key");
        else merge(bv,pv,v);
        pop(old);
    }
    for(Ref v=first(p);valid(v)&&!failed;v=next(v)) {
        Ref bv=member(b,key(v));
        if(valid(member(l,key(v))))continue;
        size_t old=push(key(v),0);
        if(!valid(bv)){comma(&n);emit(key(v));fputc(':',out);emit(v);}
        else if(!equal(bv,v))error("modified key is missing from live UI");
        pop(old);
    }
    for(Ref v=first(b);valid(v)&&!failed;v=next(v))
        if(!valid(member(p,key(v))))error("recipe deletes an object key");
    fputc('}',out);
}
static void merge_array(Ref b,Ref p,Ref l) {
    int bn=tok(b)->count,pn=tok(p)->count,ln=tok(l)->count;
    int mode=0;
    if(unique_ids(b,1)&&unique_ids(p,1))mode=1;
    else if(unique_ids(b,2)&&unique_ids(p,2))mode=2;
    if(mode&&!unique_ids(l,mode)){error("live array has missing or duplicate identities");return;}
    int n=0;
    fputc('[',out);
    if(mode) {
        /* Only expected edits to identified arrays: keep existing order in
         * recipe, with optional appends. Preserve the live order and extras. */
        Ref x=first(b),y=first(p);
        for(;valid(x);x=next(x),y=next(y)) {
            if(!valid(y)||!raw_eq(identity(x,mode),identity(y,mode))) {
                error("recipe reorders or deletes identified entries");break;
            }
        }
        /* Added/reordered top-bar buttons are not unrelated modifications:
         * blindly placing our button there might overlap another button. */
        Ref added=y;
        if(valid(added)&&str_eq(named(added,"name"),"controller_config")) {
            if(ln!=bn)error("another mod changed the controller menu's button list");
            Ref bv=first(b),lv=first(l);
            for(;valid(bv)&&valid(lv);bv=next(bv),lv=next(lv))
                if(!raw_eq(identity(bv,mode),identity(lv,mode)) ||
                   !raw_eq(named(bv,"name"),named(lv,"name")))
                    error("another mod reordered or renamed the controller menu");
        }
        int resource_groups=0,max_group=0;
        int scene_dependencies=valid(added)&&valid(named(added,"refCount"));
        if(valid(added)&&valid(named(added,"groupId"))) {
            resource_groups=1;
            for(Ref v=first(l);valid(v);v=next(v)){
                int g=integer_string(named(v,"groupId"));
                Ref path=named(v,"path");
                if(g<0){error("invalid resource groupId");break;}
                if(valid(path)&&!plain_string(path)){error("ambiguous resource path");break;}
                if(g>max_group)max_group=g;
            }
        }
        for(Ref v=first(l);valid(v)&&!failed;v=next(v)) {
            Ref id=identity(v,mode),bv=byid(b,id,mode),pv=byid(p,id,mode);
            size_t old=push(id,n);
            comma(&n);
            if(!valid(bv)&&valid(pv))error("recipe entry already present in live UI");
            else if(!valid(bv))emit(v);
            else merge(bv,pv,v);
            pop(old);
        }
        for(Ref v=first(p);valid(v)&&!failed;v=next(v)) {
            Ref id=identity(v,mode),bv=byid(b,id,mode);
            if(valid(byid(l,id,mode)))continue;
            size_t old=push(id,n);
            if(valid(bv)) {
                if(resource_groups||scene_dependencies)
                    error("stock resource or scene dependency missing from live UI");
                else if(!equal(bv,v))error("modified entry missing from live UI");
            } else {
                /* New resource paths must not collide even under distinct IDs. */
                Ref path=named(v,"path");
                if(valid(path))for(Ref z=first(l);valid(z);z=next(z))
                    if(raw_eq(path,named(z,"path")))error("resource path collision");
                comma(&n);emit_resource(v,resource_groups?++max_group:-1);
            }
            pop(old);
        }
    } else if(bn==pn&&bn==ln) {
        Ref bv=first(b),pv=first(p),lv=first(l);
        for(;valid(bv)&&!failed;bv=next(bv),pv=next(pv),lv=next(lv)){
            size_t old=push(none(b.d),n);comma(&n);merge(bv,pv,lv);pop(old);
        }
    } else error("array entries lack unique identities or length changed");
    fputc(']',out);
}
static void merge(Ref b,Ref p,Ref l) {
    if(failed)return;
    if(equal(b,p)){emit(l);return;}
    if(!valid(l)||!valid(p)||tok(b)->type!=tok(p)->type||tok(b)->type!=tok(l)->type) {
        error("incompatible value type or missing entry");return;
    }
    if(tok(b)->type=='{')merge_obj(b,p,l);
    else if(tok(b)->type=='[')merge_array(b,p,l);
    else if(equal(b,l))emit(p);
    else error("another mod changed a field required by our UI");
}
int main(int argc,char **argv) {
    if(argc!=5){fprintf(stderr,"Usage: %s STOCK PATCHED LIVE OUTPUT\n",argv[0]);return 2;}
    /* Refuse accidental direct in-place edits by spelling. The installer
     * always passes a fresh temporary path on tmpfs. */
    for(int i=1;i<4;i++)if(!strcmp(argv[i],argv[4])){
        fprintf(stderr,"Output must be separate from input\n");return 2;
    }
    Doc docs[3]={{0}};
    for(int i=0;i<3;i++)if(!load(&docs[i],argv[i+1]))return 1;
    out=fopen(argv[4],"wbx");
    if(!out){perror(argv[4]);return 1;}
    merge(ref(&docs[0],0),ref(&docs[1],0),ref(&docs[2],0));
    if(ferror(out))failed=1;
    if(fclose(out))failed=1;
    if(failed){remove(argv[4]);return 1;}
    return 0;
}
