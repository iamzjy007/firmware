#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
int reader_alloc_fail;
#include READER_SOURCE

struct storage_txn { FILE* f; char final[512]; char temporary[520]; };
static int transactions, callback_calls;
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
bool storage_cache_use_acquire(void) { return true; }
void storage_cache_use_release(void) {}

static bool progress(void* user, epb_open_phase_t phase,uint64_t done,uint64_t total) {
    assert(done<=total); callback_calls++;
    const char* mode=user;
    if (!strcmp(mode,"cancel-verify") && phase==EPB_OPEN_PHASE_VERIFY && done>0) return false;
    if (!strcmp(mode,"cancel-materialize") && phase==EPB_OPEN_PHASE_MATERIALIZE && done>0) return false;
    return true;
}

int main(int argc,char** argv) {
    assert(argc==4);
    /* Exercise the same verifier/materializer as epb_open_ex, with a host path. */
    epb_book_t book={0}; book.file=fopen(argv[1],"rb"); assert(book.file);
    fseek(book.file,0,SEEK_END); book.file_size=ftell(book.file);
    book.progress=progress; book.progress_user=argv[3];
    snprintf(book.cache_path,sizeof(book.cache_path),"%s",argv[2]);
    assert(parse_header(&book) && parse_directory(&book) && load_chapters(&book));
    bool ok=verify_package(&book);
    uint32_t cache_size=0;
    if (ok) ok=materialize(&book,&cache_size);
    assert(ok==(!strcmp(argv[3],"success")));
    assert(transactions==0);
    if (ok) {
        assert(cache_size>0 && book.chapter_count==2);
        assert(!strcmp(book.chapters[0].title,"第一章 中文"));
        assert(!strcmp(book.chapters[1].title,"第二章 结束"));
        assert(callback_calls>4);
    } else {
        assert(access(argv[2],F_OK)!=0);
        if (strncmp(argv[3],"cancel",6)==0) assert(strstr(epb_last_error(),"cancelled"));
    }
    char title[128]="中文"; size_t length=strlen(title); title_finish(title,&length);
    assert(!strcmp(title,"中文"));
    memcpy(title,"中文",6); length=5; title_finish(title,&length); assert(!strcmp(title,"中"));
    free(book.chapters); fclose(book.file); return 0;
}
