#!/usr/bin/env python3
"""Compile the real transaction implementation against host filesystem/mutex shims."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
SOURCE = ROOT / 'components/storage_txn/storage_txn.c'
HARNESS = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "storage_txn.h"
static void put(const char* p, const char* text) { FILE* f=fopen(p,"wb"); assert(f); assert(fwrite(text,1,strlen(text),f)==strlen(text)); assert(fclose(f)==0); }
static int exists(const char* p) { return access(p,F_OK)==0; }
int main(int argc,char**argv) {
 assert(argc==2); char cache[512], books[512], final[512], temp[512], stale[512], old[512];
 snprintf(cache,sizeof(cache),"%s/.epdiy",argv[1]); assert(mkdir(cache,0700)==0);
 snprintf(books,sizeof(books),"%s/books",argv[1]); assert(mkdir(books,0700)==0);
 snprintf(final,sizeof(final),"%s/books/a.txt",argv[1]);
 snprintf(temp,sizeof(temp),"%s/books/a.txt.tmp",argv[1]);
 snprintf(stale,sizeof(stale),"%s/.epdiy/unfinished.tmp",argv[1]); put(stale,"temporary must survive quota eviction");
 snprintf(old,sizeof(old),"%s/.epdiy/old.cache",argv[1]); put(old,"old cache exceeding quota");
 uint32_t recovered=999,evicted=999;
 storage_txn_t* txn=storage_txn_begin(final); assert(txn); assert(storage_txn_write(txn,"first",5));
 assert(!storage_txn_begin(final)); /* no recovery may delete an active writer's temp */
 assert(!storage_txn_recover_path(final)); assert(exists(temp));
 assert(storage_txn_maintain(argv[1],1,&recovered,&evicted)); assert(!recovered&&!evicted); assert(exists(old));
 assert(storage_txn_commit(txn)); assert(exists(final)&&!exists(temp));
 assert(storage_cache_use_acquire()); assert(storage_cache_use_acquire());
 assert(storage_txn_maintain(argv[1],1,&recovered,&evicted)); assert(!evicted&&exists(old));
 storage_cache_use_release(); assert(storage_txn_maintain(argv[1],1,0,&evicted)); assert(!evicted);
 storage_cache_use_release(); assert(storage_txn_maintain(argv[1],1,0,&evicted)); assert(evicted==1&&!exists(old)&&!exists(stale));
 txn=storage_txn_begin(final); assert(txn); assert(storage_txn_write(txn,"replacement",11)); storage_txn_abort(txn);
 char content[32]={0}; FILE* f=fopen(final,"rb"); assert(f); assert(fread(content,1,sizeof(content)-1,f)==5); fclose(f); assert(!strcmp(content,"first"));
 char backup[520]; snprintf(backup,sizeof(backup),"%s.bak",final); assert(rename(final,backup)==0); put(temp,"partial");
 assert(storage_txn_recover_path(final)); assert(exists(final)&&!exists(temp)&&!exists(backup));
 puts("PASS: concurrent writer rejection, active transaction/reference maintenance exclusion, stale temp recovery, commit/abort/recovery");
 return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='http-storage-host-') as directory:
    work = Path(directory)
    (work / 'freertos').mkdir()
    (work / 'esp_log.h').write_text('#define ESP_LOGE(...) ((void)0)\n#define ESP_LOGW(...) ((void)0)\n#define ESP_LOGI(...) ((void)0)\n')
    (work / 'freertos/FreeRTOS.h').write_text('#include <stdint.h>\n#include <stdbool.h>\n#include <pthread.h>\ntypedef pthread_mutex_t portMUX_TYPE;\n#define portMUX_INITIALIZER_UNLOCKED PTHREAD_MUTEX_INITIALIZER\n#define taskENTER_CRITICAL(p) pthread_mutex_lock(p)\n#define taskEXIT_CRITICAL(p) pthread_mutex_unlock(p)\n')
    (work / 'freertos/task.h').write_text('')
    (work / 'test.c').write_text(HARNESS)
    subprocess.run(['cc', '-std=gnu11', '-pthread', '-Wall', '-Wextra', '-Wno-unused-variable', '-I', str(work), '-I', str(ROOT/'components/storage_txn/include'), str(SOURCE), str(work/'test.c'), '-o', str(work/'test')], check=True)
    (work / 'fs').mkdir()
    subprocess.run([str(work/'test'), str(work/'fs')], check=True)
