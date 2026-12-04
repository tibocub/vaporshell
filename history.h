/*
 * history.h -- command history (history.c): the in-memory list the line
 * editor walks, HISTFILE persistence, and the `history` builtin.
 */

#ifndef VAPORSHELL_HISTORY_H
#define VAPORSHELL_HISTORY_H

#include <stdbool.h>

/* Load HISTFILE (default ~/.vash_history) if the shell is interactive. */

#ifdef VASH_NO_HISTORY
/* No history in this build (config/Kconfig). */
static inline void vash_hist_init(void) {}
static inline void vash_hist_add(const char *line) { (void)line; }
static inline int vash_hist_count(void) { return 0; }
static inline const char *vash_hist_get(int i) { (void)i; return NULL; }
static inline char *vash_hist_expand(const char *line) { (void)line; return NULL; }
static inline char *vash_hist_expand_ex(const char *line, bool *failed, bool *print_only)
{ (void)line; *failed = *print_only = false; return NULL; }
static inline void vash_hist_save(void) {}
static inline void vash_hist_fini(void) {}
#else
void vash_hist_init(void);

/* Record a command (no trailing newline), honouring HISTCONTROL / HISTSIZE. */

void vash_hist_add(const char *line);

int vash_hist_count(void);
const char *vash_hist_get(int i);            /* 0 is the oldest */

/* The line with its `!` events expanded (malloc'd), NULL if it has none, "" if an event is unknown. */

char *vash_hist_expand(const char *line);

/* The same, but an error sets *failed (and gives NULL), and *print_only says a :p was in the line:
 * show it and put it in the history, but do not run it.
 */

char *vash_hist_expand_ex(const char *line, bool *failed, bool *print_only);

/* Append the entries not yet saved to HISTFILE. */

void vash_hist_save(void);

/* Free the list. */

void vash_hist_fini(void);
#endif

#endif
