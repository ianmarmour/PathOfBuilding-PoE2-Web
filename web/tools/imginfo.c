/*
** Prints the extent of image files, for the asset manifest (tools/pack.py).
** Reads file paths from stdin, one per line; prints for each
**   path<TAB>width<TAB>height<TAB>layers
** (0 0 0 if the file cannot be decoded). Built natively from the same
** decoder as the browser build (host/codec.c), so the sizes always agree.
*/
#include "codec.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(void)
{
	char path[4096];
	while (fgets(path, sizeof(path), stdin)) {
		path[strcspn(path, "\r\n")] = 0;
		if (!path[0]) continue;
		int w = 0, h = 0, layers = 0;
		FILE* f = fopen(path, "rb");
		if (f) {
			fseek(f, 0, SEEK_END);
			long n = ftell(f);
			fseek(f, 0, SEEK_SET);
			unsigned char* buf = malloc(n > 0 ? n : 1);
			size_t got = fread(buf, 1, n, f);
			fclose(f);
			codec_image_t img;
			const char* err = NULL;
			if (codec_load(buf, got, path, 1, &img, &err) == 0) {
				w = img.width;
				h = img.height;
				layers = img.layers;
				codec_free(&img);
			}
			free(buf);
		}
		printf("%s\t%d\t%d\t%d\n", path, w, h, layers);
	}
	return 0;
}
