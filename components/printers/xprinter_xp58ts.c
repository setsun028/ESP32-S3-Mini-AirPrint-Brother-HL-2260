// XP-58TS USB receipt trial: fit each phone page to the 48 mm printhead.
// Keep A4 available for phone print services that filter out custom media.
#include <stdlib.h>
#include <string.h>

#include "printer_driver.h"

#define RECEIPT_WIDTH 384
#define RECEIPT_MAX_ROWS 800
#define ROW_BYTES (RECEIPT_WIDTH / 8)
#define BAND_ROWS 64

typedef struct {
    printer_io_t io;
    int src_width, src_height, bytes_pp;
    int width, height, next_row, ink_rows;
    uint8_t bitmap[RECEIPT_MAX_ROWS][ROW_BYTES];
} receipt_job_t;

static void *job_begin(const printer_driver_t *driver, const printer_io_t *io, int dpi, int paper, int sides)
{
    receipt_job_t *job = malloc(sizeof(*job));
    if (job)
        job->io = *io;
    return job;
}

static int page_begin(void *opaque, int width, int height, int bytes_pp)
{
    receipt_job_t *job = opaque;
    if (width <= 0 || height <= 0 || (bytes_pp != 1 && bytes_pp != 3))
        return -1;
    job->src_width = width;
    job->src_height = height;
    job->bytes_pp = bytes_pp;
    job->width = width < RECEIPT_WIDTH ? width : RECEIPT_WIDTH;
    int64_t scaled_height = (int64_t)height * job->width / width;
    if (scaled_height > RECEIPT_MAX_ROWS) {
        job->width = (int64_t)width * RECEIPT_MAX_ROWS / height;
        scaled_height = RECEIPT_MAX_ROWS;
    }
    if (job->width == 0)
        job->width = 1;
    job->height = scaled_height ? (int)scaled_height : 1;
    job->next_row = 0;
    job->ink_rows = 0;
    memset(job->bitmap, 0, (size_t)job->height * ROW_BYTES);
    return 0;
}

static int source_pixel(int dest, int output_size, int input_size)
{
    return (int)(((int64_t)2 * dest + 1) * input_size / (2 * output_size));
}

static int page_line(void *opaque, int y, const uint8_t *pixels)
{
    receipt_job_t *job = opaque;
    while (job->next_row < job->height) {
        int row = job->next_row;
        int src_y = source_pixel(row, job->height, job->src_height);
        if (src_y > y)
            break;
        job->next_row++;
        if (!pixels || src_y != y)
            continue;
        for (int x = 0; x < job->width; x++) {
            int src_x = source_pixel(x, job->width, job->src_width);
            const uint8_t *p = pixels + (size_t)src_x * job->bytes_pp;
            int gray = job->bytes_pp == 3 ? (77 * p[0] + 150 * p[1] + 29 * p[2]) >> 8 : p[0];
            if (gray < 128) {
                job->bitmap[row][x / 8] |= 0x80 >> (x % 8);
                job->ink_rows = row + 1;
            }
        }
    }
    return 0;
}

static int page_end(void *opaque)
{
    receipt_job_t *job = opaque;
    const printer_io_t *io = &job->io;
    if (io->write(io->ctx, (const uint8_t *)"\x1b@", 2) < 0)
        return -1;
    int line_bytes = (job->width + 7) / 8;
    uint8_t band[8 + BAND_ROWS * ROW_BYTES] = {0x1d, 0x76, 0x30, 0, line_bytes, 0, 0, 0};
    for (int start = 0; start < job->ink_rows; start += BAND_ROWS) {
        int rows = job->ink_rows - start;
        if (rows > BAND_ROWS)
            rows = BAND_ROWS;
        band[6] = rows;
        for (int y = 0; y < rows; y++)
            memcpy(band + 8 + y * line_bytes, job->bitmap[start + y], line_bytes);
        if (io->write(io->ctx, band, 8 + rows * line_bytes) < 0)
            return -1;
    }
    if (io->write(io->ctx, (const uint8_t *)"\n\n", 2) < 0)
        return -1;
    return io->sync && io->sync(io->ctx, NULL) < 0 ? -1 : 0;
}

static int job_end(void *opaque)
{
    free(opaque);
    return 0;
}

static int test_page(const printer_driver_t *driver, const printer_io_t *io, int dpi, const char *label)
{
    static const uint8_t sample[] = "\x1b@Xprinter XP-58TS\nESP32 USB test\n\n";
    if (io->write(io->ctx, sample, sizeof(sample) - 1) < 0)
        return -1;
    return io->sync && io->sync(io->ctx, NULL) < 0 ? -1 : 0;
}

static const printer_paper_t PAPERS[] = {
    {"A4", "iso_a4_210x297mm", 21000, 29700},
    {"58x100mm", "om_receipt_58x100mm", 5800, 10000},
};

const printer_driver_t xprinter_xp58ts_driver = {
    .id = "xprinter-xp58ts",
    .make_model = "Xprinter XP-58TS",
    .usb_mfg = "Xprinter",
    .usb_mdl = "XP-58TS",
    // The attached XP-58TS reports generic USB strings. This ID is also
    // used by other receipt printers, so use the narrower 58 mm geometry.
    .usb_vid = 0x0483,
    .usb_pid = 0x070b,
    .resolutions = {300},
    .nresolutions = 1,
    .papers = PAPERS,
    .npapers = sizeof(PAPERS) / sizeof(PAPERS[0]),
    .job_begin = job_begin,
    .page_begin = page_begin,
    .page_line = page_line,
    .page_end = page_end,
    .job_end = job_end,
    .job_abort = job_end,
    .test_page = test_page,
};
