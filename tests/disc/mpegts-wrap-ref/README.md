# libavformat adds 1<<33 to timestamps after an external seek

Regression test for the bug that made disc playback report a 26:58 playback
time and duration right after a seek (see the "光盘 seek 会把时间轴打飞"
item in `AGENTS.md`).

Published as a standalone gist as well (for bug reports / release notes):
<https://gist.github.com/zhangmq/f85a7f91dc2f110df4f3be25f3c06111>

## What happens

mpv's disc demuxer seeks by moving the underlying stream itself and calling
`avformat_flush()`; it does not call `av_seek_frame()`. libavformat keeps a
per-stream PTS wrap reference across that flush: `update_wrap_reference()`
computes it once from the first packet (`first PTS masked to 33 bits, minus
60 s`) and `wrap_timestamp()` adds `1<<33` to every later timestamp below it.
So a disc that starts playing at a late position (e.g. selecting a chapter at
54:50) and is then seeked backwards gets all its timestamps shifted by
`1<<33` ticks = 95443.7 s.

## Running it

```
./gen.sh                        # writes test.ts (needs ffmpeg)
cc -O1 -std=c11 -o repro repro.c $(pkg-config --cflags --libs libavformat libavcodec libavutil)
./repro test.ts
```

The program opens a demuxer on `test.ts` at 83% of the file (a "late
position"), then repositions the AVIO context back to the start and calls
`avformat_flush()`, exactly like a disc seek. Expected output while the bug
exists:

```
stream 0: pts_wrap_bits=33 start_time=67392000
  late   pts=8643934592 (96043.718 s)     <- 600 s + 1<<33 / 90000
```

`96043.718 - 600 = 95443.718`, which is `(1<<33)/90000`. The correct value for
a packet 600 s into the stream is `54000000` (600.000 s).

## When it is fixed upstream

Run this after bumping mpv/FFmpeg. If the timestamps stay at 600 s, the
workaround in `src/mpv/demux/demux_disc.c` (`seek_needs_reopen`: reopen the
slave after a Blu-ray seek) can be dropped.
