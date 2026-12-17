#ifndef TRF_COMPRESS_H
#define TRF_COMPRESS_H

#include <stdbool.h>
#include <stdio.h>

int trf_compress_stream(FILE *input, FILE *output, bool encode);

#endif
