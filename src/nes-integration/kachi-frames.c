/* Decorative frames for Kachikachi on the SNES Classic.
 * Use Clover's installed image, mask and options; no bundled artwork.
 * Sample the native RGBA game upload and render only outside its quad.
 * The colour treatment is independent of the rewind and save machinery. */
#define _POSIX_C_SOURCE 200809L
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>
#include "kachi-frames.h"

#ifdef __arm__
extern void *frame_dlsym(void *,const char *);
__asm__(".symver frame_dlsym,dlsym@GLIBC_2.4");
#else
#define frame_dlsym dlsym
#endif

static char path[1024];
static int selected,hue,saturation,luminosity,pixel_perfect,frame_pixel_perfect;
static unsigned xy[2],valid_rect,colour,colour_ready;
static unsigned overscan[4];
static unsigned startup_ready, startup_uploads, startup_content_run;
static unsigned startup_presentations, startup_fade;
static float clamp(float v,float lo,float hi)
{
    return v<lo?lo:v>hi?hi:v;
}
static float minf(float a,float b){return a<b?a:b;}
static float maxf(float a,float b){return a>b?a:b;}

static void message(const char *msg)
{
    FILE *f=fopen("/tmp/kachi-frames.log","a");
    if(f){fprintf(f,"%s: %s\n",msg,path);fclose(f);}
}

/* Kachikachi documents these four arguments as black PPU pixels,
 * not a crop of the uploaded texture. Leave the native option alone;
 * simply exclude the known black padding from the visible-area fit. */
static void read_overscan(void)
{
    FILE *f=fopen("/proc/self/cmdline","rb");
    if(!f)return;
    char arg[1024];
    const char key[]="--guest-overscan-dimensions";
    int next=0,ch;
    do{
        size_t n=0;
        int truncated=0;
        while((ch=fgetc(f))!=EOF && ch!=0){
            if(n+1<sizeof arg)arg[n++]=(char)ch;
            else truncated=1;
        }
        arg[n]=0;
        const char *value=NULL;
        if(!truncated){
            if(next)value=arg;
            else if(!strncmp(arg,key,sizeof key-1) && arg[sizeof key-1]=='=')
                value=arg+sizeof key;
            if(value){
                unsigned l,r,t,b;char extra;
                if(sscanf(value,"%u,%u,%u,%u%c",&l,&r,&t,&b,&extra)==4 &&
                   l<=64 && r<=64 && t<=60 && b<=60){
                    overscan[0]=l;overscan[1]=r;overscan[2]=t;overscan[3]=b;
                }
            }
        }
        next=!truncated && !strcmp(arg,key);
    }while(ch!=EOF);
    fclose(f);
}

static int frame_flag(const char *name)
{
    const char *v=getenv(name);
    return v && !strcmp(v,"1");
}

void kachi_frame_configure(void)
{
    const char *p=getenv("KACHI_DECORATIVE_FRAME");
    if(!p || !*p || strlen(p)>=sizeof path-20)return;
    strcpy(path,p);
    /* For per-game files the selected artwork and native video mode can
       differ. Use the artwork name for its fallback opening and the
       actual video mode for integer guest fitting. Unnamed artwork
       follows the current display mode. */
    const char *mode=getenv("KACHI_DECORATIVE_FRAME_VIDEO_MODE");
    const char *name=strrchr(path,'/');
    name=name?name+1:path;
    int named_pp=strstr(name,"_pixel_perfect")!=NULL;
    int named_aspect=strstr(name,"_4_3")!=NULL;
    pixel_perfect=mode && *mode?!strcmp(mode,"pixel-perfect"):named_pp;
    frame_pixel_perfect=named_pp || (!named_aspect && pixel_perfect);
    /* Explicit Canoe-style switches can add effects to any selected
       artwork. The frame's own options remain active too. */
    hue=frame_flag("KACHI_DECORATIVE_FRAME_HUE");
    saturation=frame_flag("KACHI_DECORATIVE_FRAME_SATURATION");
    luminosity=frame_flag("KACHI_DECORATIVE_FRAME_LUMINOSITY");
    read_overscan();
    char file[sizeof path+20],line[128];
    snprintf(file,sizeof file,"%s_options.txt",path);
    FILE *f=fopen(file,"r");
    if(f){
        while(fgets(line,sizeof line,f)){
            line[strcspn(line,"\r\n")]=0;
            char *option=line+strspn(line," \t");
            size_t n=strlen(option);
            while(n && (option[n-1]==' ' || option[n-1]=='\t'))
                option[--n]=0;
            if(!strcmp(option,"hue"))hue=1;
            else if(!strcmp(option,"saturation"))saturation=1;
            else if(!strcmp(option,"luminosity"))luminosity=1;
        }
        fclose(f);
    }
    selected=1;
    message(hue||saturation||luminosity?"Dynamic frame selected":"Static frame selected");
}

/* Use two 32-bit words (lock-free on ARM) rather than an atomic float or
 * a 64-bit atomic that might add a dependency on libatomic. */
static unsigned coord(float v){return (unsigned)(clamp(v,-1,1)*32767.5f+32767.5f+0.5f);}
static float ndc(unsigned v){return (float)v/32767.5f-1.0f;}
void kachi_frame_quad(const void *data)
{
    if(!selected || !data)return;
    float q[16];
    memcpy(q,data,sizeof q);
    float l=1,r=-1,b=1,t=-1;
    for(int i=0;i<4;i++){
        float x=q[4*i],y=q[4*i+1];
        if(!(x>=-1.001f && x<=1.001f && y>=-1.001f && y<=1.001f))return;
        l=minf(l,x);r=maxf(r,x);b=minf(b,y);t=maxf(t,y);
    }
    if(r-l<0.2f || t-b<0.2f)return;
    /* Exact layout is identified in kachi-rewind.c; also validate that
     * the four positions define a rectangle. */
    unsigned corners=0;
    for(int i=0;i<4;i++){
        int x=q[4*i]==l?0:q[4*i]==r?1:-1;
        int y=q[4*i+1]==b?0:q[4*i+1]==t?1:-1;
        if(x<0 || y<0)return;
        corners|=1u<<(2*y+x);
    }
    if(corners!=15)return;
    __atomic_store_n(&xy[0],coord(l)|(coord(r)<<16),__ATOMIC_RELEASE);
    __atomic_store_n(&xy[1],coord(b)|(coord(t)<<16),__ATOMIC_RELEASE);
    __atomic_store_n(&valid_rect,1,__ATOMIC_RELEASE);
}

/* A sparse grid of at most 32x32 samples. Weight chromatic pixels so
 * black margins and neutral backgrounds don't overwhelm the scene hue.
 * Keep a separate, unweighted scene luminance for brightness. The four
 * tested Kachikachi builds all upload GL_RGBA / GL_UNSIGNED_BYTE. */
void kachi_frame_sample(int w,int h,unsigned format,unsigned type,const void *pixels)
{
    if(!selected || !pixels ||
       format!=0x1908u || type!=0x1401u || w<1 || h<1 || w>2048 || h>2048)return;
    /* The first native textures can contain a blank/solid field before
     * the game is ready. Wait for several uploads and two consecutive
     * nonuniform images, excluding the known black PPU borders. A
     * bounded fallback still lets games intentionally starting with a
     * solid colour appear. The test runs only during startup. */
    if(!__atomic_load_n(&startup_ready,__ATOMIC_ACQUIRE)){
        unsigned n=__atomic_add_fetch(&startup_uploads,1,__ATOMIC_RELAXED);
        int l=(int)(overscan[0]*w/256),r=w-(int)(overscan[1]*w/256);
        int t=(int)(overscan[2]*h/240),b=h-(int)(overscan[3]*h/240);
        int dx=(r-l+15)/16,dy=(b-t+15)/16;
        unsigned lo[3]={255,255,255},hi[3]={0,0,0};
        const unsigned char *p=pixels;
        if(dx>0 && dy>0){
            for(int y=t+dy/2;y<b;y+=dy)for(int x=l+dx/2;x<r;x+=dx){
                const unsigned char *v=p+4*((size_t)y*w+x);
                for(int i=0;i<3;i++){
                    if(v[i]<lo[i])lo[i]=v[i];
                    if(v[i]>hi[i])hi[i]=v[i];
                }
            }
        }
        int content=hi[0]>lo[0]+16 || hi[1]>lo[1]+16 || hi[2]>lo[2]+16;
        unsigned run=content?__atomic_add_fetch(&startup_content_run,1,__ATOMIC_RELAXED):0;
        if(!content)__atomic_store_n(&startup_content_run,0,__ATOMIC_RELAXED);
        if((n>=4 && run>=2) || n>=30)
            __atomic_store_n(&startup_ready,1,__ATOMIC_RELEASE);
        else return; /* leave the decorative tint at its initial colour */
    }
    if(!(hue||saturation||luminosity))return;
    static unsigned tick;
    if((__atomic_add_fetch(&tick,1,__ATOMIC_RELAXED)&3u)!=1u)return;
    unsigned rs=0,gs=0,bs=0,weights=0,ls=0,count=0;
    const unsigned char *p=pixels;
    int dx=(w+31)/32,dy=(h+31)/32;
    for(int y=dy/2;y<h;y+=dy)for(int x=dx/2;x<w;x+=dx){
        const unsigned char *v=p+4*((size_t)y*w+x);
        unsigned r=v[0],g=v[1],b=v[2];
        unsigned hi=r>g?r:g,lo=r<g?r:g;
        if(b>hi)hi=b;
        if(b<lo)lo=b;
        unsigned weight=8+hi-lo;
        rs+=r*weight;gs+=g*weight;bs+=b*weight;weights+=weight;
        ls+=(77*r+150*g+29*b)>>8;
        count++;
    }
    if(!count || !weights)return;
    unsigned packed=rs/weights|((gs/weights)<<8)|((bs/weights)<<16)|((ls/count)<<24);
    __atomic_store_n(&colour,packed,__ATOMIC_RELEASE);
    __atomic_store_n(&colour_ready,1,__ATOMIC_RELEASE);
}

/* Resolve GLES2 and libpng from the emulator's own libraries. */
struct frame_api {
    void (*GetIntegerv)(unsigned,int *);
    void (*GetBooleanv)(unsigned,unsigned char *);
    unsigned char (*IsEnabled)(unsigned);
    void (*Enable)(unsigned);
    void (*Disable)(unsigned);
    void (*ColorMask)(unsigned char,unsigned char,unsigned char,unsigned char);
    void (*Viewport)(int,int,int,int);
    void (*BindFramebuffer)(unsigned,unsigned);
    unsigned (*CreateShader)(unsigned);
    void (*ShaderSource)(unsigned,int,const char *const *,const int *);
    void (*CompileShader)(unsigned);
    void (*GetShaderiv)(unsigned,unsigned,int *);
    void (*DeleteShader)(unsigned);
    unsigned (*CreateProgram)(void);
    void (*AttachShader)(unsigned,unsigned);
    void (*BindAttribLocation)(unsigned,unsigned,const char *);
    void (*LinkProgram)(unsigned);
    void (*GetProgramiv)(unsigned,unsigned,int *);
    void (*DeleteProgram)(unsigned);
    void (*UseProgram)(unsigned);
    int (*GetUniformLocation)(unsigned,const char *);
    void (*Uniform1i)(int,int);
    void (*Uniform1f)(int,float);
    void (*BlendFuncSeparate)(unsigned,unsigned,unsigned,unsigned);
    void (*BlendEquationSeparate)(unsigned,unsigned);
    void (*Uniform3f)(int,float,float,float);
    void (*GenBuffers)(int,unsigned *);
    void (*DeleteBuffers)(int,const unsigned *);
    void (*BindBuffer)(unsigned,unsigned);
    void (*BufferData)(unsigned,intptr_t,const void *,unsigned);
    void (*EnableVertexAttribArray)(unsigned);
    void (*DisableVertexAttribArray)(unsigned);
    void (*VertexAttribPointer)(unsigned,int,unsigned,unsigned char,int,const void *);
    void (*GetVertexAttribiv)(unsigned,unsigned,int *);
    void (*GetVertexAttribPointerv)(unsigned,unsigned,void **);
    void (*DrawArrays)(unsigned,int,int);
    void (*ActiveTexture)(unsigned);
    void (*GenTextures)(int,unsigned *);
    void (*DeleteTextures)(int,const unsigned *);
    void (*BindTexture)(unsigned,unsigned);
    void (*TexParameteri)(unsigned,unsigned,int);
    void (*TexImage2D)(unsigned,int,int,int,int,int,unsigned,unsigned,const void *);
    void (*PixelStorei)(unsigned,int);
    void (*DrawableSize)(void *,int *,int *);
    void *(*CurrentContext)(void);
    void *(*CurrentWindow)(void);
};
static struct frame_api gl;
static int resolve(void)
{
    static int result;
    if(result)return result>0;
    result=-1;
#define GL(n) do { gl.n=(__typeof__(gl.n))frame_dlsym(RTLD_NEXT,"gl" #n); \
    if(!gl.n){message("Missing gl" #n);return 0;} }while(0)
    GL(GetIntegerv);GL(GetBooleanv);GL(IsEnabled);GL(Enable);GL(Disable);
    GL(ColorMask);GL(Viewport);GL(BindFramebuffer);GL(CreateShader);
    GL(ShaderSource);GL(CompileShader);GL(GetShaderiv);GL(DeleteShader);
    GL(CreateProgram);GL(AttachShader);GL(BindAttribLocation);GL(LinkProgram);
    GL(GetProgramiv);GL(DeleteProgram);GL(UseProgram);GL(GetUniformLocation);
    GL(Uniform1i);GL(Uniform1f);GL(Uniform3f);GL(BlendFuncSeparate);GL(BlendEquationSeparate);
    GL(GenBuffers);GL(DeleteBuffers);GL(BindBuffer);
    GL(BufferData);GL(EnableVertexAttribArray);GL(DisableVertexAttribArray);
    GL(VertexAttribPointer);GL(GetVertexAttribiv);GL(GetVertexAttribPointerv);
    GL(DrawArrays);GL(ActiveTexture);GL(GenTextures);GL(DeleteTextures);
    GL(BindTexture);GL(TexParameteri);GL(TexImage2D);GL(PixelStorei);
#undef GL
    gl.DrawableSize=frame_dlsym(RTLD_NEXT,"SDL_GL_GetDrawableSize");
    gl.CurrentContext=frame_dlsym(RTLD_NEXT,"SDL_GL_GetCurrentContext");
    gl.CurrentWindow=frame_dlsym(RTLD_NEXT,"SDL_GL_GetCurrentWindow");
    if(!gl.DrawableSize || !gl.CurrentContext){message("Missing SDL GL API");return 0;}
    result=1;
    return 1;
}

struct png_image_v1 {
    void *opaque;
    uint32_t version,width,height,format,flags,colormap_entries,warning_or_error;
    char message[64];
};
static unsigned char *read_png(const char *file,int *w,int *h)
{
    int (*begin)(struct png_image_v1 *,const char *)=frame_dlsym(RTLD_DEFAULT,"png_image_begin_read_from_file");
    int (*finish)(struct png_image_v1 *,const void *,void *,int32_t,void *)=frame_dlsym(RTLD_DEFAULT,"png_image_finish_read");
    void (*release)(struct png_image_v1 *)=frame_dlsym(RTLD_DEFAULT,"png_image_free");
    if(!begin || !finish || !release)return NULL;
    struct png_image_v1 p={0};
    p.version=1;
    unsigned char *buf=NULL;
    if(begin(&p,file) && p.width>0 && p.height>0 && p.width<=2048 && p.height<=2048){
        p.format=3; /* RGBA */
        buf=malloc((size_t)p.width*p.height*4);
        if(buf && !finish(&p,NULL,buf,0,NULL)){free(buf);buf=NULL;}
        if(buf){*w=(int)p.width;*h=(int)p.height;}
    }
    release(&p);
    return buf;
}

static unsigned program,vbo,tex[2];
static int u_image,u_mask,u_adjust,u_veil;
static float src_x[4],src_y[4],dst_x[4],dst_y[4];
static void *context;
static int failed,game_fitted,surface_w,surface_h;
static int fit_reported;

/* Find the actual transparent opening from the centre scan lines.
 * For an opaque background or a non-rectangular opening, use the
 * conventional Clover opening for the selected aspect ratio. */
static void opening(const unsigned char *p,int w,int h)
{
    int x0=w/2,x1=x0,y0=h/2,y1=y0;
    if(p[4*((size_t)y0*w+x0)+3]==0){
        while(x0>0 && p[4*((size_t)(h/2)*w+x0-1)+3]==0)x0--;
        while(x1<w && p[4*((size_t)(h/2)*w+x1)+3]==0)x1++;
        while(y0>0 && p[4*((size_t)(y0-1)*w+w/2)+3]==0)y0--;
        while(y1<h && p[4*((size_t)y1*w+w/2)+3]==0)y1++;
    }
    if(x1-x0<w/3 || y1-y0<h/3 || (x0==0 && x1==w && y0==0 && y1==h)){
        x0=w*(frame_pixel_perfect?256:201)/1280;
        x1=w-x0;
        y0=h/30;y1=h-y0;
    }
    src_x[0]=src_y[0]=0;
    src_x[1]=(float)x0/w;src_x[2]=(float)x1/w;
    src_y[1]=(float)y0/h;src_y[2]=(float)y1/h;
    src_x[3]=src_y[3]=1;
    memcpy(dst_x,src_x,sizeof dst_x);memcpy(dst_y,src_y,sizeof dst_y);
}

static const char *vertex_shader=
    "attribute vec4 vertex; varying vec2 uv;"
    "void main(){gl_Position=vec4(vertex.xy,0.0,1.0);uv=vertex.zw;}";
/* HSV treatment independent of Canoe's shader. Mask strength controls
 * how much of each pixel is affected. A neutral adjustment preserves
 * the original image exactly, including for static frames. */
static const char *fragment_shader=
    "precision mediump float; varying vec2 uv;"
    "uniform sampler2D image; uniform sampler2D maskImage;"
    "uniform vec3 adjust; uniform float veil;"
    "vec3 transform(vec3 c){"
    "float v=max(max(c.r,c.g),c.b);float l=min(min(c.r,c.g),c.b);"
    "float d=v-l;float h=0.0;"
    "if(d>0.001){"
    "if(v==c.r)h=(c.g-c.b)/d;"
    "else if(v==c.g)h=2.0+(c.b-c.r)/d;"
    "else h=4.0+(c.r-c.g)/d;}"
    "float s=v>0.001?d/v:0.0;"
    "vec3 k=clamp(abs(fract(h/6.0+adjust.x+vec3(0.0,0.666667,0.333333))*6.0-3.0)-1.0,0.0,1.0);"
    "return clamp(v*adjust.z,0.0,1.0)*mix(vec3(1.0),k,clamp(s*adjust.y,0.0,1.0));}"
    "void main(){if(veil>0.0){gl_FragColor=vec4(0.0,0.0,0.0,veil);return;}"
    "vec4 c=texture2D(image,uv);float m=texture2D(maskImage,uv).r;"
    "vec3 rgb=c.rgb;"
    "if(m>0.0)rgb=mix(rgb,transform(rgb),m);"
    "gl_FragColor=vec4(rgb*c.a,1.0);}";

static unsigned compile(unsigned type,const char *source)
{
    unsigned id=gl.CreateShader(type);int ok=0;
    if(!id)return 0;
    gl.ShaderSource(id,1,&source,NULL);
    gl.CompileShader(id);gl.GetShaderiv(id,0x8b81,&ok);
    if(!ok){gl.DeleteShader(id);return 0;}
    return id;
}
static void texture(unsigned id,int w,int h,const void *p,unsigned format)
{
    gl.BindTexture(0x0de1,id);
    gl.TexParameteri(0x0de1,0x2800,0x2601);
    gl.TexParameteri(0x0de1,0x2801,0x2601);
    gl.TexParameteri(0x0de1,0x2802,0x812f);
    gl.TexParameteri(0x0de1,0x2803,0x812f);
    gl.TexImage2D(0x0de1,0,(int)format,w,h,0,format,0x1401,p);
}

static int initialize(void)
{
    char file[sizeof path+20];
    int w=0,h=0,mw=0,mh=0,ok=0;
    snprintf(file,sizeof file,"%s.png",path);
    unsigned char *image=read_png(file,&w,&h),*mask=NULL;
    if(!image){message("Cannot decode frame PNG");return 0;}
    opening(image,w,h);
    unsigned char strength=hue||saturation||luminosity?255:0;
    if(strength){
        snprintf(file,sizeof file,"%s_mask.png",path);
        mask=read_png(file,&mw,&mh);
        if(mask){
            /* Pack the mask to one byte per pixel, reducing GPU memory.
             * PNGs are interpreted as luminance times alpha. */
            for(size_t i=0;i<(size_t)mw*mh;i++){
                unsigned char *p=mask+4*i;
                mask[i]=(unsigned char)((77u*p[0]+150u*p[1]+29u*p[2])*p[3]/(256u*255u));
            }
        }
    }
    unsigned vs=compile(0x8b31,vertex_shader),fs=compile(0x8b30,fragment_shader);
    if(vs && fs){
        program=gl.CreateProgram();
        if(program){
            gl.AttachShader(program,vs);gl.AttachShader(program,fs);
            gl.BindAttribLocation(program,0,"vertex");
            gl.LinkProgram(program);gl.GetProgramiv(program,0x8b82,&ok);
        }
    }
    if(vs)gl.DeleteShader(vs);
    if(fs)gl.DeleteShader(fs);
    if(ok){
        u_image=gl.GetUniformLocation(program,"image");
        u_mask=gl.GetUniformLocation(program,"maskImage");
        u_adjust=gl.GetUniformLocation(program,"adjust");
        u_veil=gl.GetUniformLocation(program,"veil");
        gl.GenBuffers(1,&vbo);gl.GenTextures(2,tex);
        ok=vbo && tex[0] && tex[1] && u_image>=0 && u_mask>=0 && u_adjust>=0 && u_veil>=0;
    }
    if(ok){
        gl.ActiveTexture(0x84c0);
        texture(tex[0],w,h,image,0x1908);
        gl.ActiveTexture(0x84c1);
        texture(tex[1],mask?mw:1,mask?mh:1,mask?mask:&strength,0x1909);
        message(mask?"Rendering frame with mask":"Rendering frame");
    }else{
        if(program)gl.DeleteProgram(program);
        if(vbo)gl.DeleteBuffers(1,&vbo);
        if(tex[0] || tex[1])gl.DeleteTextures(2,tex);
        program=vbo=tex[0]=tex[1]=0;
        message("Frame GLES initialization failed");
    }
    free(image);free(mask);
    return ok;
}

/* Allocate the frame resources before the first native guest draw,
 * not between drawing the game and presenting that backbuffer. Resource
 * creation changes only the texture bindings and unpack alignment. */
static int prepare_frame(void *window)
{
    if(!selected || !__atomic_load_n(&valid_rect,__ATOMIC_ACQUIRE) || !resolve())return 0;
    void *current=gl.CurrentContext();
    int w=0,h=0;
    if(!current)return 0;
    if(!window && gl.CurrentWindow)window=gl.CurrentWindow();
    if(window)gl.DrawableSize(window,&w,&h);
    else{
        int vp[4];
        gl.GetIntegerv(0x0ba2,vp);
        if(vp[0] || vp[1])return 0;
        w=vp[2];h=vp[3];
    }
    if(w<320 || h<180 || w>3840 || h>2160)return 0;
    if(current!=context){
        context=current;program=vbo=tex[0]=tex[1]=0;failed=0;
        game_fitted=0;fit_reported=0;
    }
    surface_w=w;surface_h=h;
    if(failed)return 0;
    if(!program){
        int active,binding[2],unpack;
        gl.GetIntegerv(0x84e0,&active);gl.GetIntegerv(0x0cf5,&unpack);
        for(int i=0;i<2;i++){gl.ActiveTexture(0x84c0u+i);gl.GetIntegerv(0x8069,&binding[i]);}
        gl.PixelStorei(0x0cf5,1);
        if(!initialize())failed=1;
        gl.PixelStorei(0x0cf5,unpack);
        for(int i=0;i<2;i++){gl.ActiveTexture(0x84c0u+i);gl.BindTexture(0x0de1,(unsigned)binding[i]);}
        gl.ActiveTexture((unsigned)active);
    }
    return !failed && program!=0;
}

/* Prefer the native viewport size in every display mode, fitting the
 * decorative opening to the visible guest instead of resampling the
 * guest. Only translate by whole output pixels when it needs centering.
 * Fall back to a uniform fit for substantially mismatched custom frames.
 * Rewind never uses this viewport. */
int kachi_frame_begin_guest(int old_viewport[4])
{
    if(!prepare_frame(NULL))return 0;
    gl.GetIntegerv(0x0ba2,old_viewport);
    if(old_viewport[0] || old_viewport[1] ||
       old_viewport[2]!=surface_w || old_viewport[3]!=surface_h)return 0;

    unsigned xx=__atomic_load_n(&xy[0],__ATOMIC_ACQUIRE);
    unsigned yy=__atomic_load_n(&xy[1],__ATOMIC_ACQUIRE);
    float l=ndc(xx&65535u),r=ndc(xx>>16),b=ndc(yy&65535u),t=ndc(yy>>16);
    float full_w=(r-l)*surface_w*0.5f,full_h=(t-b)*surface_h*0.5f;
    float vl=l+(r-l)*overscan[0]/256.0f,vr=r-(r-l)*overscan[1]/256.0f;
    float vt=t-(t-b)*overscan[2]/240.0f,vb=b+(t-b)*overscan[3]/240.0f;
    float gw=(vr-vl)*surface_w*0.5f,gh=(vt-vb)*surface_h*0.5f;
    memcpy(dst_x,src_x,sizeof dst_x);memcpy(dst_y,src_y,sizeof dst_y);
    float ow=(dst_x[2]-dst_x[1])*surface_w,oh=(dst_y[2]-dst_y[1])*surface_h;
    if(gw<1 || gh<1 || ow<1 || oh<1)return 0;
    float scale=minf(1,minf(ow/gw,oh/gh));
    /* All standard Mini modes draw the 240-line NES guest at 3x
     * vertically; four more visible lines than Canoe's 224-line image
     * need twelve extra output pixels in the opening. Keep the native
     * horizontal scaling as well (4:3/CRT ~878 pixels, pixel-perfect 768).
     * The stock 4:3 artwork can be one pixel narrower than its guest.
     * Adapt both opening dimensions by small amounts, resampling only
     * the artwork and leaving the native game's viewport size alone. */
    int need_w=(int)(gw+0.5f),need_h=(int)(gh+0.5f);
    float frame_cx=(src_x[1]+src_x[2])*0.5f*surface_w;
    float frame_cy=(src_y[1]+src_y[2])*0.5f*surface_h;
    int left=(int)(frame_cx-need_w*0.5f+0.5f),right=left+need_w;
    int top=(int)(frame_cy-need_h*0.5f+0.5f),bottom=top+need_h;
    float min_border=surface_h/60.0f;
    if(need_w>0 && need_h>0 &&
       need_w-ow<=surface_w/60.0f && ow-need_w<=surface_w/60.0f &&
       need_h-oh<=surface_h/30.0f && oh-need_h<=surface_h/30.0f &&
       left>=min_border && right<=surface_w-min_border &&
       top>=min_border && bottom<=surface_h-min_border){
        dst_x[1]=(float)left/surface_w;dst_x[2]=(float)right/surface_w;
        dst_y[1]=(float)top/surface_h;dst_y[2]=(float)bottom/surface_h;
        ow=(float)need_w;oh=(float)need_h;
        scale=1;
    }else if(pixel_perfect && scale<0.999f){
        int native_zoom=(int)(full_w/256.0f+0.5f);
        /* A nonstandard/custom frame that cannot be adapted to the
         * full integer-sized guest retains the integer fit fallback. */
        if(native_zoom>=1 && full_w>native_zoom*256-1.0f && full_w<native_zoom*256+1.0f &&
           full_h>native_zoom*240-1.0f && full_h<native_zoom*240+1.0f){
            int zoom=(int)minf((ow+0.01f)/(256-overscan[0]-overscan[1]),
                               (oh+0.01f)/(240-overscan[2]-overscan[3]));
            if(zoom>=1 && zoom<native_zoom)scale=(float)zoom/native_zoom;
        }
    }
    int w=(int)(surface_w*scale+0.5f),h=(int)(surface_h*scale+0.5f);
    float cx=(dst_x[1]+dst_x[2])*0.5f*surface_w;
    float cy=(2-dst_y[1]-dst_y[2])*0.5f*surface_h;
    float fx=cx-(vl+vr+2)*0.25f*w,fy=cy-(vb+vt+2)*0.25f*h;
    int x=(int)(fx+(fx>=0?0.5f:-0.5f));
    int y=(int)(fy+(fy>=0?0.5f:-0.5f));
    if(w<1 || h<1)return 0;
    gl.Viewport(x,y,w,h);
    if(!fit_reported){
        FILE *f=fopen("/tmp/kachi-frames.log","a");
        if(f){fprintf(f,"Guest viewport %d,%d %dx%d (opening %.0fx%.0f, overscan %u,%u,%u,%u)\n",
            x,y,w,h,ow,oh,overscan[0],overscan[1],overscan[2],overscan[3]);fclose(f);}
        fit_reported=1;
    }
    game_fitted=1;
    return 1;
}

void kachi_frame_end_guest(const int old_viewport[4])
{
    gl.Viewport(old_viewport[0],old_viewport[1],old_viewport[2],old_viewport[3]);
}
void kachi_frame_skip(void)
{
    game_fitted=0;
    startup_fade=12;
    __atomic_store_n(&startup_ready,1,__ATOMIC_RELEASE);
}

struct vertex {float x,y,u,v;};
static int geometry(struct vertex out[54])
{
    float x[4],y[4];
    for(int i=0;i<4;i++){
        x[i]=2*dst_x[i]-1;
        y[i]=1-2*dst_y[i];
    }
    int n=0;
    for(int j=0;j<3;j++)for(int i=0;i<3;i++){
        if(i==1 && j==1)continue; /* leave the opening untouched */
        if(x[i+1]<=x[i] || y[j]<=y[j+1])continue;
        struct vertex a={x[i],y[j],src_x[i],src_y[j]};
        struct vertex b={x[i+1],y[j],src_x[i+1],src_y[j]};
        struct vertex c={x[i+1],y[j+1],src_x[i+1],src_y[j+1]};
        struct vertex d={x[i],y[j+1],src_x[i],src_y[j+1]};
        out[n++]=a;out[n++]=b;out[n++]=c;
        out[n++]=a;out[n++]=c;out[n++]=d;
    }
    /* Add six vertices for the temporary black startup veil. They are
     * never drawn during ordinary gameplay. */
    struct vertex a={x[1],y[1],0,0},b={x[2],y[1],0,0};
    struct vertex c={x[2],y[2],0,0},d={x[1],y[2],0,0};
    out[n]=a;out[n+1]=b;out[n+2]=c;
    out[n+3]=a;out[n+4]=c;out[n+5]=d;
    return n;
}

/* Start at the identity transform, not at the first sampled hue.
 * Interpolate the actual adjustments so the first meaningful sample
 * and all later scenes produce a continuous transition. Hue wraps
 * around the circle along the shortest path. */
static void adjustment(float *h,float *s,float *l)
{
    static float current_h,current_s=1,current_l=1,target_h;
    static int started;
    *h=current_h;*s=current_s;*l=current_l;
    if(!__atomic_load_n(&colour_ready,__ATOMIC_ACQUIRE))return;
    unsigned c=__atomic_load_n(&colour,__ATOMIC_ACQUIRE);
    if(!started && !c)return; /* wait for the first nonblack image */
    started=1;
    float r=(c&255u)/255.0f,g=((c>>8)&255u)/255.0f,b=((c>>16)&255u)/255.0f;
    float hi=maxf(maxf(r,g),b),lo=minf(minf(r,g),b),d=hi-lo;
    if(d>0.035f){
        float v=hi==r?(g-b)/d:hi==g?2+(b-r)/d:4+(r-g)/d;
        target_h=v/6;
    }
    const float rate=0.035f;
    if(hue){
        float delta=target_h-current_h;
        while(delta>0.5f)delta-=1;
        while(delta<-.5f)delta+=1;
        current_h+=rate*delta;
        if(current_h>0.5f)current_h-=1;
        if(current_h<-.5f)current_h+=1;
    }
    if(saturation){
        float target_s=0.4f+0.85f*(hi>0.001f?d/hi:0);
        current_s+=rate*(target_s-current_s);
    }
    if(luminosity){
        float target_l=0.55f+1.3f*(c>>24)/255.0f;
        current_l+=rate*(target_l-current_l);
    }
    *h=current_h;*s=current_s;*l=current_l;
}

void kachi_frame_draw(void *window)
{
    if(!selected)return;
    if(!prepare_frame(window)){game_fitted=0;return;}
    int fitted=game_fitted,w=surface_w,h=surface_h;
    game_fitted=0;
    if(!fitted)return;
    /* Fade from an opaque black opening after the startup textures
     * settle. Always release after a bounded number of presentations,
     * even if an emulator upload path is unexpectedly unavailable. */
    float veil=0;
    if(startup_fade<12){
        if(!__atomic_load_n(&startup_ready,__ATOMIC_ACQUIRE) &&
           ++startup_presentations<60)veil=1;
        else{
            __atomic_store_n(&startup_ready,1,__ATOMIC_RELEASE);
            veil=1.0f-(float)++startup_fade/12;
        }
    }
    /* Preserve all state changed by the frame draw, including initialization. */
    int old_program,buffer,fbo,viewport[4],asize,atype,anorm,astride,abuffer,aenabled;
    int active,binding[2];
    unsigned char rgba[4],enabled[5];
    void *pointer=NULL;
    static const unsigned caps[]={0x0be2,0x0b71,0x0b44,0x0c11,0x0b90};
    gl.GetIntegerv(0x8b8d,&old_program);gl.GetIntegerv(0x8894,&buffer);
    gl.GetIntegerv(0x8ca6,&fbo);gl.GetIntegerv(0x0ba2,viewport);
    gl.GetBooleanv(0x0c23,rgba);
    gl.GetVertexAttribiv(0,0x8622,&aenabled);gl.GetVertexAttribiv(0,0x8623,&asize);
    gl.GetVertexAttribiv(0,0x8625,&atype);gl.GetVertexAttribiv(0,0x886a,&anorm);
    gl.GetVertexAttribiv(0,0x8624,&astride);gl.GetVertexAttribiv(0,0x889f,&abuffer);
    gl.GetVertexAttribPointerv(0,0x8645,&pointer);
    if(asize<1 || asize>4 || astride<0)return;
    gl.GetIntegerv(0x84e0,&active);
    for(int i=0;i<2;i++){
        gl.ActiveTexture(0x84c0u+i);gl.GetIntegerv(0x8069,&binding[i]);
    }
    {
        struct vertex verts[54];
        int n=geometry(verts);
        if(n){
            for(int i=0;i<5;i++){enabled[i]=gl.IsEnabled(caps[i]);if(enabled[i])gl.Disable(caps[i]);}
            gl.BindFramebuffer(0x8d40,0);gl.Viewport(0,0,w,h);gl.ColorMask(1,1,1,1);
            gl.UseProgram(program);
            for(int i=0;i<2;i++){gl.ActiveTexture(0x84c0u+i);gl.BindTexture(0x0de1,tex[i]);}
            gl.Uniform1i(u_image,0);gl.Uniform1i(u_mask,1);gl.Uniform1f(u_veil,0);
            float dh,ds,dl;adjustment(&dh,&ds,&dl);gl.Uniform3f(u_adjust,dh,ds,dl);
            gl.BindBuffer(0x8892,vbo);
            gl.BufferData(0x8892,(intptr_t)((n+(veil>0?6:0))*sizeof verts[0]),verts,0x88e8);
            gl.EnableVertexAttribArray(0);gl.VertexAttribPointer(0,4,0x1406,0,sizeof verts[0],NULL);
            gl.DrawArrays(0x0004,0,n);
            if(veil>0){
                gl.Uniform1f(u_veil,veil);
                if(veil<1){
                    int sr,dr,sa,da,er,ea;
                    gl.GetIntegerv(0x80c9,&sr);gl.GetIntegerv(0x80c8,&dr);
                    gl.GetIntegerv(0x80cb,&sa);gl.GetIntegerv(0x80ca,&da);
                    gl.GetIntegerv(0x8009,&er);gl.GetIntegerv(0x883d,&ea);
                    gl.Enable(0x0be2);
                    gl.BlendEquationSeparate(0x8006,0x8006);
                    gl.BlendFuncSeparate(0x0302,0x0303,1,0x0303);
                    gl.DrawArrays(0x0004,n,6);
                    gl.Disable(0x0be2);
                    gl.BlendFuncSeparate((unsigned)sr,(unsigned)dr,(unsigned)sa,(unsigned)da);
                    gl.BlendEquationSeparate((unsigned)er,(unsigned)ea);
                }else gl.DrawArrays(0x0004,n,6);
                gl.Uniform1f(u_veil,0);
            }
            gl.BindBuffer(0x8892,(unsigned)abuffer);
            gl.VertexAttribPointer(0,asize,(unsigned)atype,(unsigned char)anorm,astride,pointer);
            if(!aenabled)gl.DisableVertexAttribArray(0);
            gl.BindBuffer(0x8892,(unsigned)buffer);gl.UseProgram((unsigned)old_program);
            gl.ColorMask(rgba[0],rgba[1],rgba[2],rgba[3]);
            gl.Viewport(viewport[0],viewport[1],viewport[2],viewport[3]);
            gl.BindFramebuffer(0x8d40,(unsigned)fbo);
            for(int i=0;i<5;i++)if(enabled[i])gl.Enable(caps[i]);
        }
    }
    for(int i=0;i<2;i++){gl.ActiveTexture(0x84c0u+i);gl.BindTexture(0x0de1,(unsigned)binding[i]);}
    gl.ActiveTexture((unsigned)active);
}
