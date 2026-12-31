#ifndef FLAC_EXACT_H
#define FLAC_EXACT_H

#include "zvell.h"

/* Internal to the CLI. Append the FLAC coding decisions to the metadata. */
int flac_capture_exact(const char *path, zvell_info *info, unsigned blocks);
int flac_copy_metadata(FILE *out, const zvell_info *info, uint64_t pos, unsigned n);

/* 1 restored, 0 invalid, -1 ordinary ZVELL input. */
int flac_restore_exact(FILE *out, zvell_stream *reader, const zvell_info *info);

#endif
