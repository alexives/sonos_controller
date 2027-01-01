// Built into JPEGDEC for the tests: its malloc is one that can say no.
#pragma once

#include <stddef.h>

void *test_jpeg_malloc(size_t size);
#define JPEG_MALLOC(size) test_jpeg_malloc(size)
