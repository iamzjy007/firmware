#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
int reader_alloc_fail, reader_io_locked, reader_io_locks;
static ssize_t reader_read(int fd,void* p,size_t n);
static ssize_t reader_write(int fd,const void* p,size_t n);
#define read reader_read
#define write reader_write
#include READER_SOURCE
#undef read
#undef write
static int fail_write;
static ssize_t reader_read(int fd,void* p,size_t n) {
    if (p==s_io) { assert(reader_io_locked); assert(n<=IO_CHUNK); }
    return read(fd,p,n);
}
static ssize_t reader_write(int fd,const void* p,size_t n) {
    assert(reader_io_locked && n<=IO_CHUNK);
    if (fail_write) return -1;
    /* Short writes must retain buffer ownership until the chunk is complete. */
    return write(fd,p,n>1024?1024:n);
}
bool storage_txn_recover_path(const char* p) { (void)p; return true; }

int main(int argc,char** argv) {
    assert(argc==2);
    txt_source_t src={.size=1000000,.mtime=7,.enc=TXT_ENC_UTF8};
    snprintf(src.path,sizeof(src.path),"%s/source.txt",argv[1]);
    uint32_t* pages=malloc(6000*sizeof(*pages)); assert(pages);
    for (unsigned i=0;i<6000;i++) pages[i]=i*10;
    assert(txt_pages_cache_save(&src,42,pages,6000));
    assert(reader_io_locks==4 && !reader_io_locked);
    memset(pages,0,6000*sizeof(*pages)); int n=0;
    reader_io_locks=0;
    assert(txt_pages_cache_load(&src,42,pages,6000,&n));
    assert(reader_io_locks==3 && !reader_io_locked && n==6000 && pages[5999]==59990);
    txt_chapter_t chapters[64]={0};
    for (int i=0;i<64;i++) { chapters[i].offset=i*100; strcpy(chapters[i].title,"章节"); }
    assert(txt_toc_cache_save(&src,chapters,64));
    assert(txt_toc_cache_count(&src)==64);
    assert(!txt_toc_cache_load(&src,chapters,8,&n)); /* Never write beyond the supplied capacity. */
    assert(txt_toc_cache_count(&src)==64);
    fail_write=1;
    assert(!txt_pages_cache_save(&src,43,pages,6000));
    assert(!reader_io_locked);
    free(s_io); s_io=NULL; free(pages);
    return 0;
}
