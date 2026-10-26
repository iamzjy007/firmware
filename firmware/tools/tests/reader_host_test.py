"""Run the production reader C with host shims; no ESP hardware is required.

python3 -m unittest discover -s tools/tests -p 'reader_host_test.py' -v
"""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
import zipfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tools' / 'epb'))
from epb_tool import build_txt

SHIMS = {
    'esp_heap_caps.h': r'''#pragma once
#include <stdlib.h>
#include <stddef.h>
#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
#define MALLOC_CAP_INTERNAL 4
#define MALLOC_CAP_DMA 8
extern int reader_alloc_fail;
static inline void* heap_caps_malloc(size_t n, unsigned caps) { (void)caps; return reader_alloc_fail ? NULL : malloc(n); }
static inline void* heap_caps_calloc(size_t n, size_t s, unsigned caps) { (void)caps; return reader_alloc_fail ? NULL : calloc(n,s); }
static inline void* heap_caps_realloc(void* p, size_t n, unsigned caps) { (void)caps; return reader_alloc_fail ? NULL : realloc(p,n); }
static inline size_t heap_caps_get_free_size(unsigned c) { (void)c; return 8*1024*1024; }
static inline size_t heap_caps_get_largest_free_block(unsigned c) { return heap_caps_get_free_size(c); }
''',
    'esp_log.h': '#pragma once\n#define ESP_LOGI(...) ((void)0)\n#define ESP_LOGW(...) ((void)0)\n#define ESP_LOGE(...) ((void)0)\n#define ESP_LOGD(...) ((void)0)\n',
    'esp_timer.h': '#pragma once\n#include <stdint.h>\nstatic inline int64_t esp_timer_get_time(void) { static int64_t t; return t+=25000; }\n',
    'freertos/FreeRTOS.h': '#pragma once\n#define pdMS_TO_TICKS(n) (n)\n',
    'freertos/semphr.h': r'''#pragma once
#include <assert.h>
typedef int* SemaphoreHandle_t;
extern int reader_io_locked, reader_io_locks;
#define portMAX_DELAY 0xffffffffu
static inline SemaphoreHandle_t xSemaphoreCreateMutex(void) { static int m; return &m; }
static inline int xSemaphoreTake(SemaphoreHandle_t m, unsigned t) { (void)m; (void)t; assert(!reader_io_locked); reader_io_locked=1; reader_io_locks++; return 1; }
static inline int xSemaphoreGive(SemaphoreHandle_t m) { (void)m; assert(reader_io_locked); reader_io_locked=0; return 1; }
''',
    'freertos/task.h': '#pragma once\nstatic inline void vTaskDelay(unsigned n) { (void)n; }\nstatic inline unsigned uxTaskGetStackHighWaterMark(void* p) { (void)p; return 10000; }\n',
    'epdiy.h': r'''#pragma once
#include <stdint.h>
enum EpdRotation { EPD_ROT_LANDSCAPE=0 };
static inline int epd_width(void) { return 32; }
static inline int epd_height(void) { return 32; }
static inline enum EpdRotation epd_get_rotation(void) { return EPD_ROT_LANDSCAPE; }
static inline void epd_draw_pixel(int x,int y,uint8_t c,uint8_t* fb) { (void)x;(void)y;(void)c;(void)fb; }
''',
    'mbedtls/sha256.h': r'''#pragma once
#include <openssl/sha.h>
typedef SHA256_CTX mbedtls_sha256_context;
static inline void mbedtls_sha256_init(mbedtls_sha256_context* c) { (void)c; }
static inline void mbedtls_sha256_free(mbedtls_sha256_context* c) { (void)c; }
static inline int mbedtls_sha256_starts(mbedtls_sha256_context* c, int x) { (void)x; return SHA256_Init(c)==1?0:-1; }
static inline int mbedtls_sha256_update(mbedtls_sha256_context* c,const unsigned char* p,size_t n) { return SHA256_Update(c,p,n)==1?0:-1; }
static inline int mbedtls_sha256_finish(mbedtls_sha256_context* c,unsigned char* p) { return SHA256_Final(p,c)==1?0:-1; }
''',
}


class ReaderHostTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(prefix='reader-host-')
        cls.base = Path(cls.temp.name)
        for name, content in SHIMS.items():
            target = cls.base / name
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_text(content)
        cls.binaries = {}
        freetype_source = Path(os.environ.get(
            'FREETYPE_SOURCE_DIR',
            ROOT.parent / 'diy-esp32s3-epub-reader' / 'externals' / 'freetype-2.14.1',
        ))
        if not (freetype_source / 'include' / 'ft2build.h').is_file():
            raise RuntimeError('Prepare FreeType 2.14.1 in the documented dependency directory '
                               'or set FREETYPE_SOURCE_DIR to its source root')
        for component, source, extra in [
            ('epub_reader', 'epub_load.c', [str(ROOT / 'components' / 'epub_reader' / 'miniz' / 'miniz.c')]),
            ('epb_reader', 'epb_reader.c', ['-lcrypto']),
            ('font_render', 'font_ft.c', ['-I' + str(freetype_source / 'include')]),
            ('txt_reader', 'txt_source.c', []),
        ]:
            binary = cls.base / component
            harness = ROOT / 'tools' / 'tests' / f'reader_{component.split("_")[0]}_host.c'
            command = ['gcc', '-std=gnu11', '-O1', '-g', '-ffunction-sections', '-fdata-sections',
                       '-Werror=implicit-function-declaration', '-Wno-deprecated-declarations',
                       '-I' + str(cls.base), '-I' + str(ROOT / 'components' / component / 'include'),
                       '-I' + str(ROOT / 'components' / 'storage_txn' / 'include'),
                       '-I' + str(ROOT / 'components' / 'font_cn16' / 'include'),
                       '-I' + str(ROOT / 'components' / 'epub_reader' / 'miniz'),
                       '-DREADER_SOURCE="' + str(ROOT / 'components' / component / source) + '"',
                       str(harness), '-Wl,--gc-sections', '-o', str(binary)] + extra
            if os.environ.get('READER_SANITIZE') == '1':
                command += ['-fsanitize=address,undefined', '-fno-omit-frame-pointer']
            result = subprocess.run(command, capture_output=True, text=True)
            if result.returncode:
                raise RuntimeError(result.stderr)
            cls.binaries[component] = binary

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def test_epub_index_validation_and_psram_exhaustion(self):
        with tempfile.TemporaryDirectory(dir=self.base) as directory:
            subprocess.run([self.binaries['epub_reader'], directory], check=True, timeout=10)

    def test_font_capacity_recycles_and_rasterizes_once(self):
        subprocess.run([self.binaries['font_render']], check=True)

    def test_sd_chunk_lock_and_toc_cache_capacity(self):
        with tempfile.TemporaryDirectory(dir=self.base) as directory:
            subprocess.run([self.binaries['txt_reader'], directory], check=True, timeout=15)

    def test_epub_atomic_chapter_and_zip_crc(self):
        for corrupt in (False, True):
            with self.subTest(corrupt=corrupt), tempfile.TemporaryDirectory(dir=self.base) as directory:
                path = Path(directory) / 'book.epub'
                with zipfile.ZipFile(path, 'w', compression=zipfile.ZIP_DEFLATED) as archive:
                    archive.writestr('META-INF/container.xml', '<container><rootfiles><rootfile full-path="book.opf"/></rootfiles></container>')
                    archive.writestr('book.opf', '<package><manifest><item id="one" href="one.xhtml" media-type="application/xhtml+xml"/></manifest><spine><itemref idref="one"/></spine></package>')
                    archive.writestr('one.xhtml', '<html><body><h1>第一章</h1><p>测试正文。</p></body></html>')
                if corrupt:
                    data = bytearray(path.read_bytes())
                    pos = data.rfind(b'PK\x01\x02')
                    self.assertGreaterEqual(pos, 0)
                    data[pos + 16] ^= 1  # Corrupt only the stored CRC, leaving valid deflate data.
                    path.write_bytes(data)
                subprocess.run([self.binaries['epub_reader'], directory, str(int(corrupt))], check=True, timeout=15)

    def test_epub_cancel_chunk_aborts_and_same_book_retries(self):
        with tempfile.TemporaryDirectory(dir=self.base) as directory:
            path = Path(directory) / 'book.epub'
            with zipfile.ZipFile(path, 'w', compression=zipfile.ZIP_DEFLATED) as archive:
                archive.writestr('META-INF/container.xml', '<container><rootfiles><rootfile full-path="book.opf"/></rootfiles></container>')
                archive.writestr('book.opf', '<package><manifest><item id="one" href="one.xhtml" media-type="application/xhtml+xml"/></manifest><spine><itemref idref="one"/></spine></package>')
                archive.writestr('one.xhtml', '<html><body>' + '<p>正文测试文本。</p>' * 20000 + '</body></html>')
            subprocess.run([self.binaries['epub_reader'], directory, '2'], check=True, timeout=15)

    def run_epb(self, mode, corrupt=False):
        with tempfile.TemporaryDirectory(dir=self.base) as directory:
            base = Path(directory)
            package = bytearray(build_txt(('第一章 中文\n' + '内容。\n' * 200 + '第二章 结束\n正文。').encode(), '书'))
            if corrupt:
                package[-1] ^= 1
            (base / 'book.epb').write_bytes(package)
            subprocess.run([self.binaries['epb_reader'], base / 'book.epb', base / 'cache', mode], check=True)

    def test_epb_utf8_and_verified_materialization(self):
        self.run_epb('success')

    def test_epb_rejects_package_corruption(self):
        self.run_epb('corrupt', corrupt=True)

    def test_epb_cancel_verify_and_materialize(self):
        self.run_epb('cancel-verify')
        self.run_epb('cancel-materialize')


if __name__ == '__main__':
    unittest.main()
