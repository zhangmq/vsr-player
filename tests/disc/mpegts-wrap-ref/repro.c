// Minimal reproducer: libavformat adds 1<<33 to timestamps after the AVIO
// context is repositioned backwards and avformat_flush() is called (this is
// what mpv's disc demuxer does for a seek: the stream is repositioned
// externally, then avformat_flush(), then reading continues).
#include <libavformat/avformat.h>
#include <libavutil/opt.h>
#include <stdio.h>
#include <stdlib.h>

static unsigned char *g_data;
static long long g_size, g_pos;

static int read_pkt(void *opaque, uint8_t *buf, int size)
{
    int n = size;
    if (g_pos + n > g_size) n = g_size - g_pos;
    memcpy(buf, g_data + g_pos, n);
    g_pos += n;
    return n;
}

static int64_t seek_pkt(void *opaque, int64_t offset, int whence)
{
    if (whence == AVSEEK_SIZE) return g_size;
    if (whence == SEEK_CUR) offset += g_pos;
    else if (whence == SEEK_END) offset += g_size;
    if (offset < 0 || offset > g_size) return -1;
    g_pos = offset;
    return offset;
}

int main(int argc, char **argv)
{
    if (argc < 2) { fprintf(stderr, "usage: %s file.ts\n", argv[0]); return 2; }
    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror("open"); return 2; }
    fseek(f, 0, SEEK_END); g_size = ftell(f); fseek(f, 0, SEEK_SET);
    g_data = (unsigned char *)malloc(g_size);
    if (fread(g_data, 1, g_size, f) != (size_t)g_size) return 2;
    fclose(f);

    g_pos = (long long)(g_size * 0.83);   // open the demuxer at a LATE position
                                          // (like mpv opening the disc slave after a
                                          //  chapter jump into the middle of a title)
    AVFormatContext *s = avformat_alloc_context();
    unsigned char *iobuf = (unsigned char *)av_malloc(4096);
    AVIOContext *pb = avio_alloc_context(iobuf, 4096, 0, NULL, read_pkt, NULL, seek_pkt);
    s->pb = pb;
    s->flags |= AVFMT_FLAG_CUSTOM_IO;
    if (avformat_open_input(&s, "x.ts", NULL, NULL) < 0) { fprintf(stderr, "open_input failed\n"); return 1; }
    avformat_find_stream_info(s, NULL);

    AVStream *st = s->streams[0];
    printf("stream 0: pts_wrap_bits=%d start_time=%lld\n", st->pts_wrap_bits, (long long)st->start_time);

    // 1) read at the late position (this sets the PTS wrap reference)
    AVPacket *pkt = av_packet_alloc();
    int shown = 0;
    while (av_read_frame(s, pkt) >= 0) {
        if (pkt->stream_index == 0 && shown < 3)
            printf("  late   pts=%lld (%.3f s)\n", (long long)pkt->pts, pkt->pts / 90000.0), shown++;
        av_packet_unref(pkt);
        if (shown >= 3) break;
    }

    // 2) mpv disc-seek emulation: reposition the stream BACKWARDS externally and
    //    call avformat_flush() -- no av_seek_frame(), exactly what mpv does for a
    //    disc seek (stream_bluray repositions, demux_lavf flushes + avio_seek).
    g_pos = 0;
    avformat_flush(s);
    shown = 0;
    while (av_read_frame(s, pkt) >= 0 && shown < 3) {
        if (pkt->stream_index == 0)
            printf("  back   pts=%lld (%.3f s) %s\n", (long long)pkt->pts, pkt->pts / 90000.0,
                   pkt->pts > (1LL << 40) ? "<<< WRAPPED (+2^33)" : ""), shown++;
        av_packet_unref(pkt);
    }
    return 0;
}
