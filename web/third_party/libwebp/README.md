The decoder of libwebp 1.6.0 (https://github.com/webmproject/libwebp,
tag v1.6.0, commit 4fa21912338357f89e4fd51cf2368325b59e9bd9): the sources
of `LIBWEBPDECODER_OBJS` in its makefile.unix, plus src/dsp/lossless_avx2.c
(a decoder source in its autotools and CMake builds, called when the
compiler targets AVX2), and the headers they include, unchanged. Decodes the WebP images of the passive tree
(TreeData/*/*.webp) in host/codec.c.
