// SPDX-License-Identifier: MIT
// SPDX-FileCopyrightText: 2022 Ryzee119

/* Uses jpegturbo to decompress a jpeg file. Decompression is run in a different thread to minimise blocking.
 * jpegs are queued with jpeg_decoder_queue(). A callback is made when the compression is complete.
 * Up to JPEG_DECODER_QUEUE_SIZE
 * files can be queued.
 * SDL2 is used for portable thread, mutex and atomic support
 */

#include <SDL.h>
#include <assert.h>
#include <stdbool.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <setjmp.h>
#include <jpeglib.h>
#include "jpg_decoder.h"

typedef enum
{
    STATE_FREE,          // Mempool item free and ready to use
    STATE_DECOMP_QUEUED, // Mempool item currently queued
    STATE_DECOMP_ABORTED // Mempool item had started decompression, but was aborted
} jpeg_image_state_t;

typedef struct jpeg
{
    char fn[256];       // Stores the filename for this jpeg
    SDL_atomic_t state; // jpeg_image_state_t. Track state of jpeg decompression
    void *user_data;    // User data to be returned on complete_cb;
    uint8_t *mem;
    uint8_t *decompressed_image;
    jpg_complete_cb_t complete_cb; // Callback for jpeg decompression complete. Warning: Called from decomp thread context.
    struct jpeg *next;             // Singley linked list for decompression queue
} jpeg_t;

static SDL_atomic_t jpeg_decoder_running;
static int jpeg_colour_depth;                      // What colour depth should the decompress jpeg be (16 (RGB565) or 32 (BGRA))
static int jpeg_max_dimension;                     // The maximum output dimension of the width or height (whichever is larger)
static SDL_mutex *jpegdecomp_qmutex;               // Mutex for the jpeg decompressor thread queue
static SDL_sem *jpegdecomp_queue;                  // Semaphore to track nubmer of items in decompressor queue
static SDL_Thread *jpegdecomp_thread;              // Thread for the jpeg decompressor
static jpeg_t jpeg_mpool[JPEG_DECODER_QUEUE_SIZE]; // Local mempool for jpeg objects
static jpeg_t *jpegdecomp_qhead;                   // Tracks a singly linked list of queued jpegs for decompression in thread

struct jpeg_decoder_error_mgr {
  struct jpeg_error_mgr pub;
  jmp_buf setjmp_buffer;
};

static void error_exit_stub(j_common_ptr cinfo)
{
    struct jpeg_decoder_error_mgr *myerr = (void *)cinfo->err;
    (*cinfo->err->output_message) (cinfo);
    longjmp(myerr->setjmp_buffer, 1);
}

static void* align_pointer(void* ptr, int align)
{
    uintptr_t address = (uintptr_t)ptr;
    const size_t alignment = align;
    const size_t mask = alignment - 1;
    if (address & mask) {
        address += alignment - (address & mask);
    }
    return (void*)address;
}

static bool decode_file(jpeg_t *jpeg, int *width, int *height)
{
    struct jpeg_decompress_struct jinfo = {0};
    struct jpeg_decoder_error_mgr jerr;
    FILE *file = fopen(jpeg->fn, "rb");
    if (!file) return false;

    jinfo.err = jpeg_std_error(&jerr.pub);
    jerr.pub.error_exit = error_exit_stub;
    if (setjmp(jerr.setjmp_buffer)) goto failed;
    jpeg_create_decompress(&jinfo);
    jpeg_stdio_src(&jinfo, file);
    if (jpeg_read_header(&jinfo, TRUE) != JPEG_HEADER_OK) goto failed;
    jinfo.out_color_space = jpeg_colour_depth == 16 ? JCS_RGB565 : JCS_EXT_BGRA;
    jinfo.scale_denom = 8;
    for (jinfo.scale_num = 8; jinfo.scale_num > 0; --jinfo.scale_num)
    {
        jpeg_calc_output_dimensions(&jinfo);
        if (jinfo.scale_num == 1 || (jinfo.output_width <= (unsigned)jpeg_max_dimension &&
                                     jinfo.output_height <= (unsigned)jpeg_max_dimension)) break;
    }
    jinfo.do_fancy_upsampling = FALSE;
    jinfo.do_block_smoothing = FALSE;
    jinfo.two_pass_quantize = FALSE;
    jinfo.dct_method = JDCT_FASTEST;
    jinfo.dither_mode = JDITHER_NONE;
    if (!jpeg_start_decompress(&jinfo)) goto failed;
    *width = jinfo.output_width;
    *height = jinfo.output_height;
    size_t stride = (size_t)*width * (jpeg_colour_depth / 8);
    if (!stride || !*height || stride > (SIZE_MAX - 16) / *height) goto failed;
    jpeg->mem = malloc(stride * *height + 16);
    if (!jpeg->mem) goto failed;
    jpeg->decompressed_image = align_pointer(jpeg->mem, 16);

    while (jinfo.output_scanline < jinfo.output_height)
    {
        if (SDL_AtomicGet(&jpeg->state) == STATE_DECOMP_ABORTED) goto failed;
        JSAMPROW row = jpeg->decompressed_image + jinfo.output_scanline * stride;
        if (jpeg_read_scanlines(&jinfo, &row, 1) != 1) goto failed;
        if (jinfo.output_scanline % 200 == 0) SDL_Delay(1);
    }
    if (!jpeg_finish_decompress(&jinfo)) goto failed;
    jpeg_destroy_decompress(&jinfo);
    fclose(file);
    return true;

failed:
    jpeg_destroy_decompress(&jinfo);
    fclose(file);
    return false;
}

static int decomp_thread(void *ptr)
{
    (void)ptr;
    for (;;)
    {
        SDL_SemWait(jpegdecomp_queue);
        SDL_LockMutex(jpegdecomp_qmutex);
        jpeg_t *jpeg = jpegdecomp_qhead;
        if (jpeg) jpegdecomp_qhead = jpeg->next;
        SDL_UnlockMutex(jpegdecomp_qmutex);
        if (!jpeg) return 0;

        int width = 0, height = 0;
        jpeg->mem = NULL;
        jpeg->decompressed_image = NULL;
        bool ok = SDL_AtomicGet(&jpeg_decoder_running) &&
                  SDL_AtomicGet(&jpeg->state) != STATE_DECOMP_ABORTED &&
                  decode_file(jpeg, &width, &height);

        /* Every accepted request has exactly one completion, including
         * cancellation and read errors. The callback owns any output. */
        if (ok && SDL_AtomicGet(&jpeg->state) != STATE_DECOMP_ABORTED)
            jpeg->complete_cb(jpeg->decompressed_image, jpeg->mem, width, height, jpeg->user_data);
        else
        {
            free(jpeg->mem);
            jpeg->complete_cb(NULL, NULL, 0, 0, jpeg->user_data);
        }
        SDL_AtomicSet(&jpeg->state, STATE_FREE);
    }
}

void jpeg_decoder_init(int colour_depth, int max_dimension)
{
    assert(colour_depth == 16 || colour_depth == 32);

    if (!SDL_AtomicCAS(&jpeg_decoder_running, 0, 1)) return;

    memset(jpeg_mpool, 0, sizeof(jpeg_mpool));
    jpeg_colour_depth = colour_depth;
    jpeg_max_dimension = max_dimension;
    jpegdecomp_qhead = NULL;
    jpegdecomp_qmutex = SDL_CreateMutex();
    jpegdecomp_queue = SDL_CreateSemaphore(0);
    jpegdecomp_thread = SDL_CreateThread(decomp_thread, "jpegdecomp_thread", (void *)NULL);

    assert(jpegdecomp_qmutex != NULL);
    assert(jpegdecomp_thread != NULL);
    assert(jpegdecomp_queue != NULL);
}

void jpeg_decoder_deinit()
{
    int thread_status;
    if (!SDL_AtomicCAS(&jpeg_decoder_running, 1, 0)) return;
    SDL_SemPost(jpegdecomp_queue); // Force thread run.
    SDL_WaitThread(jpegdecomp_thread, &thread_status);
    SDL_DestroyMutex(jpegdecomp_qmutex);
    SDL_DestroySemaphore(jpegdecomp_queue);
}

void *jpeg_decoder_queue(const char *fn, jpg_complete_cb_t complete_cb, void *user_data)
{

    if (!fn || !complete_cb || strlen(fn) >= sizeof(jpeg_mpool[0].fn) ||
        !SDL_AtomicGet(&jpeg_decoder_running))
        return NULL;

    jpeg_t *jpeg = NULL;
    SDL_LockMutex(jpegdecomp_qmutex);
    for (int i = 0; i < JPEG_DECODER_QUEUE_SIZE; ++i)
    {
        if (SDL_AtomicGet(&jpeg_mpool[i].state) == STATE_FREE)
        {
            jpeg = &jpeg_mpool[i];
            break;
        }
    }
    if (!jpeg)
    {
        SDL_UnlockMutex(jpegdecomp_qmutex);
        return NULL;
    }

    strcpy(jpeg->fn, fn);
    jpeg->user_data = user_data;
    jpeg->complete_cb = complete_cb;
    SDL_AtomicSet(&jpeg->state, STATE_DECOMP_QUEUED);
    jpeg->next = jpegdecomp_qhead;
    jpegdecomp_qhead = jpeg;
    SDL_UnlockMutex(jpegdecomp_qmutex);
    SDL_SemPost(jpegdecomp_queue);

    return jpeg;
}

void jpeg_decoder_abort(void *handle)
{
    SDL_LockMutex(jpegdecomp_qmutex);
    jpeg_t *jpeg = (jpeg_t *)handle;
    if (jpeg)
    {
        SDL_AtomicCAS(&jpeg->state, STATE_DECOMP_QUEUED, STATE_DECOMP_ABORTED);
    }
    SDL_UnlockMutex(jpegdecomp_qmutex);
}
