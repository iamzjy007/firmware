#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
int reader_alloc_fail;
static int read_number, fail_read;
static size_t fault_read(void* p, size_t s, size_t n, FILE* f) {
    if (++read_number == fail_read) return 0;
    return fread(p,s,n,f);
}
#define fread fault_read
#include READER_SOURCE
#undef fread

bool storage_txn_recover_path(const char* path) { (void)path; return true; }
static int cache_users, transactions;
bool storage_cache_use_acquire(void) { cache_users++; return true; }
void storage_cache_use_release(void) { assert(cache_users>0); cache_users--; }
struct storage_txn { FILE* f; char final[512]; char temporary[520]; };
storage_txn_t* storage_txn_begin(const char* path) {
    storage_txn_t* t=calloc(1,sizeof(*t)); assert(t);
    snprintf(t->final,sizeof(t->final),"%s",path);
    snprintf(t->temporary,sizeof(t->temporary),"%s.tmp",path);
    t->f=fopen(t->temporary,"wb"); assert(t->f); transactions++; return t;
}
bool storage_txn_write(storage_txn_t* t,const void* p,size_t n) { return fwrite(p,1,n,t->f)==n; }
bool storage_txn_commit(storage_txn_t* t) {
    bool ok=fclose(t->f)==0 && rename(t->temporary,t->final)==0;
    free(t); transactions--; return ok;
}
void storage_txn_abort(storage_txn_t* t) { fclose(t->f); remove(t->temporary); free(t); transactions--; }

static void write_index(epub_book_t* book, int mode) {
    FILE* f = fopen(book->idx_path,"wb"); assert(f);
    struct stat st; assert(stat(book->path,&st)==0);
    idx_hdr_t h = {.epub_size=1,.epub_mtime=(uint32_t)st.st_mtime,.nspine=1,.ntoc=1,
                   .href_off=sizeof(idx_hdr_t)+sizeof(idx_toc_t)};
    memcpy(h.magic,"EPDIX06",8);
    idx_toc_t toc = {.spine=mode==2?2:0}; strcpy(toc.title,"中文");
    if (mode==1) memset(toc.title,'X',sizeof(toc.title));
    char href[160]="chapter.xhtml";
    assert(fwrite(&h,sizeof(h),1,f)==1); assert(fwrite(&toc,sizeof(toc),1,f)==1);
    if (mode!=3) assert(fwrite(href,sizeof(href),1,f)==1);
    fclose(f);
}

typedef struct { unsigned calls, cancel_after; } cancel_context_t;
static bool cancel_chunk(void* user) {
    cancel_context_t* ctx=user;
    return ++ctx->calls >= ctx->cancel_after;
}

int main(int argc,char** argv) {
    assert(argc==2 || argc==3);
    if (argc==3) {
        char source[512], output[240];
        snprintf(source,sizeof(source),"%s/book.epub",argv[1]);
        epub_book_t* book=epub_open(source); assert(book);
        uint32_t length=0;
        if (atoi(argv[2])==2) {
            cancel_context_t ctx={.cancel_after=3};
            assert(!epub_spine_file_ex(book,0,output,sizeof(output),&length,cancel_chunk,&ctx));
            assert(ctx.calls==3 && transactions==0 && cache_users==1 && length==0);
            FILE* f=fopen(output,"rb"); assert(!f);
            char temporary[260]; snprintf(temporary,sizeof(temporary),"%s.tmp",output);
            f=fopen(temporary,"rb"); assert(!f);
            /* A legacy cancellation from another session must not poison this callback operation. */
            epub_cancel_extract();
            ctx.calls=0; ctx.cancel_after=~0u;
            assert(epub_spine_file_ex(book,0,output,sizeof(output),&length,cancel_chunk,&ctx));
            assert(ctx.calls>3 && length>32768 && transactions==0 && cache_users==1);
            assert(remove(output)==0);
            epub_cancel_extract();
            assert(epub_spine_file(book,0,output,sizeof(output),&length));
            epub_close(book); assert(cache_users==0 && transactions==0); return 0;
        }
        bool ok=epub_spine_file(book,0,output,sizeof(output),&length);
        assert(ok==(atoi(argv[2])==0));
        if (ok) { assert(length>0); FILE* f=fopen(output,"rb"); assert(f); fclose(f); }
        else { FILE* f=fopen(output,"rb"); assert(!f); }
        epub_close(book); assert(cache_users==0 && transactions==0); return 0;
    }
    epub_book_t book = {.epub_size=1};
    snprintf(book.path,sizeof(book.path),"%s/source",argv[1]);
    snprintf(book.idx_path,sizeof(book.idx_path),"%s/index",argv[1]);
    FILE* f=fopen(book.path,"wb"); assert(f); fputc('X',f); fclose(f);
    for (int mode=0;mode<5;mode++) {
        write_index(&book,mode); read_number=0; fail_read=mode==4?2:0;
        bool ok=load_idx(&book);
        assert(ok==(mode==0));
        if (ok) { assert(strcmp(book.toc[0].title,"中文")==0); free(book.toc); book.toc=NULL; }
        else assert(book.toc==NULL);
    }
    reader_alloc_fail=1;
    assert(psram_alloc(100)==NULL);
    assert(zip_alloc(NULL,4,25)==NULL);
    assert(zip_realloc(NULL,NULL,4,25)==NULL);
    toc_build_t toc={0};
    assert(!toc_push(&toc,0,"chapter"));
    reader_alloc_fail=0;
    remove(book.path);
    return 0;
}
