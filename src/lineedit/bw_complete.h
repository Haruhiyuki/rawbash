#ifndef BW_COMPLETE_H
#define BW_COMPLETE_H
#include "lineedit/bw_lineedit.h"

bool bw_complete_apply(BwStrBuf *line, size_t *cursor, const BwLineEditOpts *opts,
                       bool list, int width, BwStrBuf *listing);
#endif
