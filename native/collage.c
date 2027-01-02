// In-memory, lossless vertical join for PenChat's 8-bit gray scan PNGs.
// The caller owns the buffers. This module never opens the camera or a path.
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <png.h>
#ifndef COLLAGE_TEST
#include "quickjs.h"
extern void registerCModuleLoader(const char *, JSModuleDef *(*)(JSContext *, const char *));
_Static_assert(sizeof(JSValue) == 16, "QuickJS ABI mismatch");
#endif
#define GAP 8u
#define LIMIT 8
#define MIB (1024u * 1024u)
#define MAX_DIM 32768u

typedef struct { const uint8_t *bytes; size_t len; unsigned w,h; } Input;
typedef struct {
    png_structp png;
    png_infop info;
    uint8_t *row, *pixels, *out;
    size_t length, cap;
    const char *err;
    int index;
} Join;
static void write_chunk(png_structp png, png_bytep bytes, png_size_t n) {
    Join *j = png_get_io_ptr(png);
    if (n > 16u * MIB - j->length) {
        j->err = "拼图超过 16 MB，请减少张数";
        png_error(png, "output limit");
    }
    if (j->length+n > j->cap) {
        size_t cap = j->cap ? j->cap : 65536;
        while (cap < j->length+n) cap *= 2;
        void *p = realloc(j->out, cap);
        if (!p) png_error(png, "allocation failed");
        j->out = p; j->cap = cap;
    }
    memcpy(j->out+j->length,bytes,n); j->length += n;
}
static void no_flush(png_structp png) { (void)png; }
static int compose(Join *j, Input *parts, int n) {
    unsigned width=0, height=GAP*(n-1);
    size_t compressed=0;
    for (int i=0;i<n;i++) {
        Input *p = parts+i;
        j->index=i+1;
        if (p->len > 24u*MIB-compressed) { j->err="图片文件过大，请减少张数"; return 0; }
        compressed += p->len;
        if (p->len<33 || png_sig_cmp(p->bytes,0,8) || p->bytes[24]!=8 || p->bytes[25]!=0) {
            j->err="请选择扫描生成的灰度 PNG"; return 0;
        }
        png_image im={0}; im.version=PNG_IMAGE_VERSION;
        if (!png_image_begin_read_from_memory(&im,p->bytes,p->len)) {
            png_image_free(&im); j->err="无法读取图片"; return 0;
        }
        p->w=im.width; p->h=im.height; png_image_free(&im);
        if (width<p->w) width=p->w;
        if (!p->w || !p->h || width>MAX_DIM || p->h>MAX_DIM-height ||
            (uint64_t)width*(height+p->h)>24u*MIB) {
            j->err="拼图尺寸过大，请分批合成"; return 0;
        }
        height+=p->h;
    }
    j->index=0; j->err="拼图内存不足或编码失败";
    j->png=png_create_write_struct(PNG_LIBPNG_VER_STRING,NULL,NULL,NULL);
    if (!j->png) return 0;
    if (setjmp(png_jmpbuf(j->png))) return 0;
    j->info=png_create_info_struct(j->png); j->row=malloc(width);
    if (!j->info || !j->row) return 0;
    png_set_write_fn(j->png,j,write_chunk,no_flush);
    png_set_filter(j->png,PNG_FILTER_TYPE_BASE,PNG_FILTER_SUB);
    png_set_compression_level(j->png,1);
    png_set_IHDR(j->png,j->info,width,height,8,PNG_COLOR_TYPE_GRAY,0,0,0);
    png_write_info(j->png,j->info);
    for (int i=0;i<n;i++) {
        Input *p=parts+i;
        j->index=i+1;
        memset(j->row,255,width);
        if (i) for (unsigned k=0;k<GAP;k++) png_write_row(j->png,j->row);
        png_image im={0}; im.version=PNG_IMAGE_VERSION;
        j->pixels=malloc((size_t)p->w*p->h);
        if (!j->pixels) return 0;
        int ok=png_image_begin_read_from_memory(&im,p->bytes,p->len);
        im.format=PNG_FORMAT_GRAY;
        ok=ok && im.width==p->w && im.height==p->h && png_image_finish_read(&im,NULL,j->pixels,0,NULL);
        png_image_free(&im);
        if (!ok) { j->err="图片损坏，请重新扫描"; return 0; }
        for (unsigned y=0;y<p->h;y++) {
            memcpy(j->row,j->pixels+(size_t)y*p->w,p->w);
            png_write_row(j->png,j->row);
        }
        free(j->pixels); j->pixels=NULL;
    }
    j->index=0; png_write_end(j->png,j->info); return 1;
}
#ifndef COLLAGE_TEST
static JSValue join_png(JSContext *ctx,JSValueConst self,int n,JSValueConst *args) {
    (void)self;
    if(n<2 || n>LIMIT) return JS_ThrowInternalError(ctx,"一次可拼 2–8 张扫描图");
    Input parts[LIMIT]={0};
    for(int i=0;i<n;i++) {
        parts[i].bytes=JS_GetArrayBuffer(ctx,&parts[i].len,args[i]);
        if(!parts[i].bytes) return JS_EXCEPTION;
    }
    Join j={0}; int ok=compose(&j,parts,n);
    if(j.png) png_destroy_write_struct(&j.png,&j.info);
    free(j.pixels); free(j.row);
    JSValue ret = ok ? JS_NewArrayBufferCopy(ctx,j.out,j.length) :
        j.index ? JS_ThrowInternalError(ctx,"第 %d 张：%s",j.index,j.err) : JS_ThrowInternalError(ctx,"%s",j.err);
    free(j.out); return ret;
}
static int init_collage(JSContext *ctx, JSModuleDef *m) {
    return JS_SetModuleExport(ctx,m,"joinPng",JS_NewCFunction(ctx,join_png,"joinPng",2));
}
static JSModuleDef *collage_loader(JSContext *ctx,const char *name) {
    JSModuleDef *m=JS_NewCModule(ctx,name,init_collage);
    if(m) JS_AddModuleExport(ctx,m,"joinPng");
    return m;
}
__attribute__((visibility("default"))) void custom_init_jsapis(void) { registerCModuleLoader("pencollage",collage_loader); }
__attribute__((visibility("default"))) void custom_init_jsmodules(void) { custom_init_jsapis(); }
#endif
