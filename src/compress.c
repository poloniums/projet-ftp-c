#include "compress.h"

#include <errno.h>
#include <zlib.h>

int trf_compress_stream(FILE *input, FILE *output, bool encode) {
    z_stream stream = {0};
    int status = encode ? deflateInit(&stream, Z_DEFAULT_COMPRESSION)
                        : inflateInit(&stream);
    if (status != Z_OK) {
        return status == Z_MEM_ERROR ? -ENOMEM : -EIO;
    }

    unsigned char in[16384];
    unsigned char out[16384];
    int result = 0;
    do {
        stream.avail_in = (uInt)fread(in, 1, sizeof(in), input);
        if (ferror(input)) {
            result = -EIO;
            break;
        }
        stream.next_in = in;
        int flush = feof(input) ? Z_FINISH : Z_NO_FLUSH;

        do {
            stream.avail_out = sizeof(out);
            stream.next_out = out;
            status = encode ? deflate(&stream, flush) : inflate(&stream, Z_NO_FLUSH);
            if (status == Z_BUF_ERROR && !feof(input) && stream.avail_in == 0) {
                break;
            }
            if (status != Z_OK && status != Z_STREAM_END) {
                result = status == Z_MEM_ERROR ? -ENOMEM : -EBADMSG;
                break;
            }
            size_t written = sizeof(out) - stream.avail_out;
            if (fwrite(out, 1, written, output) != written) {
                result = -EIO;
                break;
            }
        } while (status != Z_STREAM_END
                 && (stream.avail_in != 0 || stream.avail_out == 0 || flush == Z_FINISH));

        if (!encode && status == Z_STREAM_END
            && (stream.avail_in != 0 || fgetc(input) != EOF)) {
            result = -EBADMSG;
        }
    } while (result == 0 && status != Z_STREAM_END);

    if (encode) {
        deflateEnd(&stream);
    } else {
        inflateEnd(&stream);
    }
    return result;
}
