#define COLLAGE_TEST
#include "collage.c"
#include <assert.h>
static Input fixture(unsigned w,unsigned h,unsigned char *data,unsigned char *buf) {
    png_image im={0}; im.version=PNG_IMAGE_VERSION;
    im.width=w; im.height=h; im.format=PNG_FORMAT_GRAY;
    size_t size=1024;
    assert(png_image_write_to_memory(&im,buf,&size,0,data,0,0));
    return (Input){buf,size,0,0};
}
int main(void) {
    unsigned char a[1024], b[1024], out[36];
    Input parts[]={fixture(3,2,(unsigned char[]){0,1,2,3,4,5},a),fixture(2,2,(unsigned char[]){50,80,110,200},b)};
    Join j={0}; assert(compose(&j,parts,2));
    png_image im={0}; im.version=PNG_IMAGE_VERSION;
    assert(png_image_begin_read_from_memory(&im,j.out,j.length));
    assert(im.width==3 && im.height==12); im.format=PNG_FORMAT_GRAY;
    assert(png_image_finish_read(&im,NULL,out,0,NULL));
    assert(!memcmp(out,(unsigned char[]){0,1,2,3,4,5},6));
    for(int i=6;i<30;i++) assert(out[i]==255);
    assert(!memcmp(out+30,(unsigned char[]){50,80,255,110,200,255},6));
    png_destroy_write_struct(&j.png,&j.info); free(j.row); free(j.out);
    parts[1].len=0; Join bad={0}; assert(!compose(&bad,parts,2) && bad.index==2 && !bad.out);
    puts("Collage: pixel order, padding, gap and invalid input passed");
}
