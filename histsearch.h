/*
 * histsearch.h -- the matcher behind the fuzzy Ctrl-R (histsearch.c).
 */

#ifndef VAPORSHELL_HISTSEARCH_H
#define VAPORSHELL_HISTSEARCH_H

#include <stddef.h>

/* Does `line` match `query`? Returns a score (> 0, higher is better), or 0 if not.
 *
 * The query is words separated by blanks, and a line must match all of them:
 *   word    its letters in order, anywhere in the line (fuzzy); lower case matches
 *           either case, a capital makes the word case-sensitive
 *   'word   the text itself       ^word  at the start      word$  at the end
 *   !word   the line must not contain it
 *
 * If `mark` is not NULL, mark[0..marksz) is set to 1 for each byte that matched.
 */

int vash_hs_match(const char *query, const char *line, unsigned char *mark, size_t marksz);

#endif
