#!/bin/sh
# Generate the test stream: 180 s of MPEG-TS whose PTS start at 600 s.
# The 600 s offset matches what Blu-ray m2ts clips look like when the clip does
# not start at PTS 0 (our test disc's feature clip has in_time = 54000000).
set -e
cd "$(dirname "$0")"
exec ffmpeg -hide_banner -loglevel error -y \
    -f lavfi -i "testsrc2=size=320x240:rate=25" -t 180 \
    -c:v mpeg2video -g 15 -output_ts_offset 600 -muxdelay 0 \
    -f mpegts test.ts
