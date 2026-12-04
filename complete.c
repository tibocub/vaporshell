/*
 * complete.c -- tab completion candidates for the line editor (ledit.c). At
 * command position the
 * word is completed against shell builtins, tbx applets and the executables
 * in /bin and $PATH; anywhere else it is completed as a file name, with a
 * trailing '/' on directories. The word is unquoted as the shell would, and
 * what is inserted is escaped for the quote the cursor is in.
 */

#include <nuttx/config.h>

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "complete.h"
#include "parse.h"

#include "vaporshell.h"
#include "exec.h"
#include "expand.h"
#include "platform.h"

#ifdef VAPORSHELL_POSIX
static const char *const g_tbx_commands[] = { NULL };     /* no multicall table here */
#  define is_tbx_command(name) false
#else
bool is_tbx_command(const char *name);          /* dispatch.c */
extern const char *const g_tbx_commands[];      /* dispatch.c */
#endif

struct ent_s
{
  char *name;                   /* what gets listed */
  char *desc;                   /* one line about it, or NULL */
  char suffix;                  /* ' ' or '/' after the inserted name, or 0 */
};

struct cands_s
{
  int mode;                     /* 0 prefix, 1 prefix ignoring case, 2 anywhere in the name, ignoring case */
  struct ent_s *e;
  int cap;
  int n;
  bool oom;                     /* memory ran out: the list is not to be trusted */
  const char *rest;             /* what follows the cursor in the word: names must end with it */
  size_t restlen;
};

static void cands_free(struct cands_s *c)
{
  int i;

  for (i = 0; i < c->n; i++)
    {
      free(c->e[i].name);
      free(c->e[i].desc);
    }

  free(c->e);
  c->e = NULL;
  c->n = c->cap = 0;
}

/* Add `name` (completing `prefix`) unless it is a duplicate or the table is
 * full. `suffix` is appended to the inserted text only (' ' or '/').
 */

/* Does 'name' match what was typed, the way the current mode says? */

static bool matches(int mode, const char *name, const char *typed)
{
  size_t tl = strlen(typed);

  if (mode == 0)
    {
      return strncmp(name, typed, tl) == 0;
    }

  if (mode == 1)
    {
      return strncasecmp(name, typed, tl) == 0;
    }

  for (; *name != '\0'; name++)
    {
      if (strncasecmp(name, typed, tl) == 0)
        {
          return true;
        }
    }

  return tl == 0;
}

static void cands_add(struct cands_s *c, const char *prefix, const char *name,
                      char suffix, const char *desc)
{
  struct ent_s *e;

  if (c->oom || !matches(c->mode, name, prefix))
    {
      return;
    }

  if (c->restlen > 0)
    {
      size_t nl = strlen(name);

      if (nl < c->restlen || (c->mode < 2 && nl < strlen(prefix) + c->restlen) ||
          (c->mode == 0 ? strcmp : strcasecmp)(name + nl - c->restlen, c->rest) != 0)
        {
          return;
        }
    }

  if (c->n == c->cap)
    {
      /* A long list must not take the shell down with it: plain realloc, not vash_xrealloc. */

      e = realloc(c->e, (size_t)(c->cap > 0 ? c->cap * 2 : 32) * sizeof(c->e[0]));
      if (e == NULL)
        {
          c->oom = true;
          return;
        }

      c->e = e;
      c->cap = c->cap > 0 ? c->cap * 2 : 32;
    }

  e = &c->e[c->n];
  e->name = strdup(name);
  e->desc = desc != NULL ? strdup(desc) : NULL;
  e->suffix = suffix;
  if (e->name == NULL || (desc != NULL && e->desc == NULL))
    {
      free(e->name);
      free(e->desc);
      c->oom = true;
      return;
    }

  c->n++;
}

/* The text that completes a word with `name`: its first `skip` bytes (already
 * typed) left off, the rest escaped for `quote` (0, '\'', '"' or '$' for
 * $'...'; plus the VASH_Q_ flags), then the suffix, which closes the quote
 * unless the word goes on (a directory). malloc()'d, NULL if memory ran out.
 */

char *vash_comp_tail(const char *name, char suffix, size_t skip, int quote)
{
  size_t n = strlen(name);
  char q = (char)(quote & 0xff);
  char *full;
  char *d;
  size_t i = skip < n ? skip : n;

  full = d = malloc((n - i) * 4 + 3);
  if (full == NULL)
    {
      return NULL;
    }

  for (; i < n; i++)
    {
      char ch = name[i];

      if ((quote & VASH_Q_RAW) == 0)
        {
          if (q == '\'' && ch == '\'')
            {
              d = stpcpy(d, "'\\'");            /* close, \' , and the ch below reopens */
            }
          else if (q == '$' && ch == '\n')
            {
              d = stpcpy(d, "\\n");
              continue;
            }
          else if (q == '"' && ch == '!')
            {
              d = stpcpy(d, "\"\\!\"");         /* history expansion works inside "..." */
              continue;
            }
          else if ((q == '"' && strchr("$`\"\\", ch) != NULL) || (q == '$' && strchr("'\\", ch) != NULL))
            {
              *d++ = '\\';
            }
          else if (q == 0 && ch == '\n')
            {
              d = stpcpy(d, "'\n'");            /* a backslash would join the lines */
              continue;
            }
          else if (q == 0 && (strchr(" \t\\'\"`$&;|<>()*?[]{}!", ch) != NULL ||
                              (i == 0 && (ch == '#' || (ch == '~' && (quote & VASH_Q_TILDE) != 0)))))
            {
              *d++ = '\\';
            }
        }

      *d++ = ch;
    }

  if (suffix == ' ' && q != 0)
    {
      *d++ = q == '$' ? '\'' : q;
    }

  if (suffix != '\0')
    {
      *d++ = suffix;
    }

  *d = '\0';
  return full;
}

static int cmp_names(const void *a, const void *b)
{
  return strcmp(((const struct ent_s *)a)->name, ((const struct ent_s *)b)->name);
}

/* Command names found on $PATH (and /bin), kept sorted in one array so a Tab
 * is a binary search. The cache is valid while no directory on the path has
 * changed: g_sig lists each directory with its modification time, and is
 * rebuilt and compared on every Tab (one stat() per directory, no readdir()).
 * Shared by every shell task on NuttX, which is harmless: it only caches what
 * the filesystem says, and a different PATH just rebuilds it.
 */

static char *g_sig;
static char *g_pool;            /* every name, one after another, each ending in '\0' */
static size_t g_poolcap;
static size_t g_poollen;
static unsigned *g_off;         /* where each name starts in g_pool, sorted by name */
static int g_ncmds;
static int g_offcap;

#define CMD(i) (g_pool + g_off[i])

static int cmp_off(const void *a, const void *b)
{
  return strcmp(g_pool + *(const unsigned *)a, g_pool + *(const unsigned *)b);
}

/* Call fn(dir) for /bin and each directory of $PATH. */

static void each_path_dir(void (*fn)(const char *dir, void *arg), void *arg)
{
  const char *path = var_get("PATH");

  fn("/bin", arg);
  while (path != NULL && *path != '\0')
    {
      size_t len = strcspn(path, ":");
      char dir[VASH_PATH_MAX];

      if (len > 0 && len < sizeof(dir))
        {
          memcpy(dir, path, len);
          dir[len] = '\0';
          fn(dir, arg);
        }

      path += len;
      if (*path == ':')
        {
          path++;
        }
    }
}

static void sig_add(const char *dir, void *arg)
{
  struct sbuf_s *sig = arg;
  struct stat st;
  char t[48];

  sb_adds(sig, dir);
  if (stat(dir, &st) == 0)
    {
      snprintf(t, sizeof(t), "=%lld.%ld;", (long long)st.st_mtim.tv_sec,
               (long)st.st_mtim.tv_nsec);
      sb_adds(sig, t);
    }

  sb_addc(sig, '\n');
}

static void scan_dir(const char *dir, void *arg)
{
  DIR *d = opendir(dir);
  struct dirent *e;

  (void)arg;
  if (d == NULL)
    {
      return;
    }

  while ((e = readdir(d)) != NULL)
    {
      size_t n = strlen(e->d_name) + 1;

      if (e->d_name[0] == '.')
        {
          continue;
        }

      if (g_poollen + n > g_poolcap || g_ncmds == g_offcap)
        {
          size_t pcap = g_poolcap > 0 ? g_poolcap * 2 : 1024;
          int ocap = g_offcap > 0 ? g_offcap * 2 : 64;
          char *p;
          unsigned *o;

          while (pcap < g_poollen + n)
            {
              pcap *= 2;
            }

          p = realloc(g_pool, pcap);                    /* out of memory: keep what we have */
          g_pool = p != NULL ? p : g_pool;
          g_poolcap = p != NULL ? pcap : g_poolcap;
          o = realloc(g_off, (size_t)ocap * sizeof(unsigned));
          g_off = o != NULL ? o : g_off;
          g_offcap = o != NULL ? ocap : g_offcap;
          if (g_poollen + n > g_poolcap || g_ncmds == g_offcap)
            {
              break;
            }
        }

      memcpy(g_pool + g_poollen, e->d_name, n);
      g_off[g_ncmds++] = (unsigned)g_poollen;
      g_poollen += n;
    }

  closedir(d);
}

static void refresh_commands(void)
{
  struct sbuf_s sig;
  int i;
  int u;

  sb_init(&sig);
  each_path_dir(sig_add, &sig);
  if (g_sig != NULL && sig.s != NULL && strcmp(g_sig, sig.s) == 0)
    {
      sb_free(&sig);
      return;
    }

  g_ncmds = 0;
  g_poollen = 0;
  free(g_sig);
  g_sig = sig.s != NULL ? sb_take(&sig) : vash_xstrdup("");
  each_path_dir(scan_dir, NULL);
  qsort(g_off, (size_t)g_ncmds, sizeof(unsigned), cmp_off);
  for (i = 1, u = 0; i < g_ncmds; i++)          /* the same name in several directories */
    {
      if (strcmp(CMD(i), CMD(u)) != 0)
        {
          g_off[++u] = g_off[i];
        }
    }

  g_ncmds = g_ncmds > 0 ? u + 1 : 0;

  /* Keep only what is used: the names that survived, in order, in a block of
   * exactly their size (the scan left duplicates and spare room behind).
   */

  {
    size_t total = 0;
    char *pool;
    unsigned *off;
    size_t at = 0;

    for (i = 0; i < g_ncmds; i++)
      {
        total += strlen(CMD(i)) + 1;
      }

    pool = malloc(total > 0 ? total : 1);
    off = realloc(g_off, (size_t)(g_ncmds > 0 ? g_ncmds : 1) * sizeof(unsigned));
    g_off = off != NULL ? off : g_off;
    if (pool != NULL && off != NULL)
      {
        for (i = 0; i < g_ncmds; i++)
          {
            size_t n = strlen(CMD(i)) + 1;

            memcpy(pool + at, CMD(i), n);
            g_off[i] = (unsigned)at;
            at += n;
          }

        free(g_pool);
        g_pool = pool;
        g_poolcap = g_poollen = total;
        g_offcap = g_ncmds;
      }
    else
      {
        free(pool);
      }
  }
}

/* Call fn for every name in the (refreshed) $PATH table, sorted, once each. */

void vash_each_path_command(void (*fn)(const char *name, void *arg), void *arg)
{
  int i;

  refresh_commands();
  for (i = 0; i < g_ncmds; i++)
    {
      fn(CMD(i), arg);
    }
}

static void complete_command(struct cands_s *c, const char *prefix)
{
  const struct builtin_s *b;
  const struct alias_s *a;
  const struct func_s *f;
  size_t pl = strlen(prefix);
  int lo = 0;
  int hi;
  int i;

  for (b = g_vash_builtins; b->name != NULL; b++)
    {
      cands_add(c, prefix, b->name, ' ', NULL);
    }

  for (a = g_sh.aliases; a != NULL; a = a->next)
    {
      cands_add(c, prefix, a->name, ' ', NULL);
    }

  for (f = g_sh.funcs; f != NULL; f = f->next)
    {
      cands_add(c, prefix, f->name, ' ', NULL);
    }

  for (i = 0; g_tbx_commands[i] != NULL; i++)
    {
      cands_add(c, prefix, g_tbx_commands[i], ' ', NULL);
    }

  refresh_commands();
  hi = g_ncmds;
  while (lo < hi)                       /* first name >= prefix */
    {
      int mid = (lo + hi) / 2;

      if (strcmp(CMD(mid), prefix) < 0)
        {
          lo = mid + 1;
        }
      else
        {
          hi = mid;
        }
    }

  for (i = lo; i < g_ncmds && strncmp(CMD(i), prefix, pl) == 0; i++)
    {
      cands_add(c, prefix, CMD(i), ' ', NULL);
    }
}

/* dir with its $NAME and ${NAME} replaced, for looking up only (nothing is run). */

static bool expand_vars(const char *dir, char *out, size_t size)
{
  size_t o = 0;

  while (*dir != '\0')
    {
      bool brace = dir[0] == '$' && dir[1] == '{';
      const char *p = dir + (brace ? 2 : 1);
      size_t n = 0;
      char name[128];

      while (*dir == '$' && (isalnum((unsigned char)p[n]) || p[n] == '_'))
        {
          n++;
        }

      if (n > 0 && n < sizeof(name) && (!brace || p[n] == '}'))
        {
          const char *v;

          memcpy(name, p, n);
          name[n] = '\0';
          v = var_get(name);
          if (v == NULL || o + strlen(v) >= size)
            {
              return false;
            }

          o += (size_t)(stpcpy(out + o, v) - (out + o));
          dir = p + n + (brace ? 1 : 0);
        }
      else
        {
          if (o + 1 >= size)
            {
              return false;
            }

          out[o++] = *dir++;
        }
    }

  out[o] = '\0';
  return true;
}

static void complete_path(struct cands_s *c, const char *word)
{
  const char *slash = strrchr(word, '/');
  const char *base = slash != NULL ? slash + 1 : word;
  char dir[VASH_PATH_MAX];
  char fbuf[VASH_PATH_MAX];
  char child[VASH_PATH_MAX];
  DIR *d;
  struct dirent *e;
  size_t dlen = slash != NULL ? (size_t)(slash - word) + 1 : 0;

  if (dlen >= sizeof(dir))
    {
      return;
    }

  memcpy(dir, word, dlen);
  dir[dlen] = '\0';
  if (strcmp(word, "~") == 0)
    {
      cands_add(c, word, "~", '/', NULL);
      return;
    }

  if (dir[0] == '~' && dir[1] == '/' && var_get("HOME") != NULL)    /* only the lookup is expanded */
    {
      char home[VASH_PATH_MAX];

      if (snprintf(home, sizeof(home), "%s%s", var_get("HOME"), dir + 1) >= (int)sizeof(home))
        {
          return;
        }

      strcpy(dir, home);
      dlen = strlen(dir);
    }

  d = opendir(vash_plat_fspath(dlen > 0 ? dir : ".", fbuf, sizeof(fbuf)));    /* NuttX rejects a bare "." */
  if (d == NULL && strchr(dir, '$') != NULL)
    {
      /* shortcut: a directory really called "$X" wins over the variable */

      char exp[VASH_PATH_MAX];

      if (expand_vars(dir, exp, sizeof(exp)))
        {
          strcpy(dir, exp);
          dlen = strlen(dir);
          d = opendir(vash_plat_fspath(dir, fbuf, sizeof(fbuf)));
        }
    }

  if (d == NULL)
    {
      return;
    }

  while ((e = readdir(d)) != NULL)
    {
      char suffix = ' ';

      if (e->d_name[0] == '.' && base[0] != '.')
        {
          continue;
        }

      if (!matches(c->mode, e->d_name, base))
        {
          continue;
        }

      if (dlen + strlen(e->d_name) + 1 < sizeof(child))
        {
          memcpy(child, dir, dlen);
          strcpy(child + dlen, e->d_name);
          if (vash_dirent_isdir(e, child))
            {
              suffix = '/';
            }
        }

      cands_add(c, base, e->d_name, suffix, NULL);
    }

  closedir(d);
}

struct spec_ctx_s
{
  struct cands_s *c;
  const char *word;
};

static void spec_cand(void *ctx, const char *name, const char *desc)
{
  struct spec_ctx_s *sc = ctx;
  size_t n = strlen(name);
  char suffix = vash_comp_nospace() ? '\0' : ' ';
  char *bare = NULL;

  /* compgen's file generators end a directory's name in '/' (it knows from the
   * directory entry, with no stat): that becomes the suffix. A function's
   * "word " likewise ends in the suffix space.
   */

  if (n > 1 && (name[n - 1] == '/' || name[n - 1] == ' '))
    {
      suffix = name[n - 1] == '/' ? '/' : suffix;
      bare = strndup(name, n - 1);
      name = bare;
    }

  if (vash_comp_filenames() && suffix != '/' && name != NULL)
    {
      struct stat st;
      char path[VASH_PATH_MAX];
      const char *home = var_get("HOME");

      if (name[0] == '~' && name[1] == '/' && home != NULL)
        {
          snprintf(path, sizeof(path), "%s%s", home, name + 1);
        }
      else
        {
          snprintf(path, sizeof(path), "%s", name);
        }

      if (stat(VASH_FS(path), &st) == 0 && S_ISDIR(st.st_mode))
        {
          suffix = '/';                        /* -o filenames: a directory gets its slash */
        }
    }

  if (name != NULL)
    {
      cands_add(sc->c, sc->word, name, suffix, desc);
    }

  free(bare);
}

struct word_ctx_s
{
  struct cands_s *c;
  const char *word;             /* what was typed: candidates are matched against it whole */
};

static void job_cand(const char *spec, const char *cmd, void *arg)
{
  struct word_ctx_s *x = arg;

  cands_add(x->c, x->word, spec, ' ', cmd);
}

static void user_cand(const char *name, void *arg)
{
  struct word_ctx_s *x = arg;
  char buf[160];

  snprintf(buf, sizeof(buf), "~%s", name);
  cands_add(x->c, x->word, buf, '/', NULL);
}

/* What the generators need to know about the word being completed. */

struct gen_s
{
  const char *line;
  int len;
  const char *word;             /* unescaped */
  const char *prev;             /* start of the blanks before the word */
  const char *cmd;              /* where the word's command starts */
  bool is_cmd;                  /* in command position */
  bool var;                     /* the word is a $NAME being typed */
  bool tilde;                   /* it starts with a '~' that expands */
  bool whole_word;              /* candidates stand for the whole word (variables, specs) */
  bool by_spec;                 /* a spec answered: no looser matching */
};

static void generate(struct cands_s *c, struct gen_s *g)
{
  const char *word = g->word;

  g->whole_word = false;
  g->by_spec = false;
  if (g->var)
    {
      /* $NAME or ${NAME: the names of the shell's variables */

      bool brace = word[1] == '{';
      const struct var_s *v;
      char buf[160];

      for (v = g_sh.vars; v != NULL; v = v->next)
        {
          if (v->value != NULL || v->arr != NULL)
            {
              snprintf(buf, sizeof(buf), brace ? "${%s}" : "$%s", v->name);
              cands_add(c, word, buf, brace ? '\0' : ' ', NULL);
            }
        }

      g->whole_word = true;
    }
  else if (word[0] == '%' && strchr(word, '/') == NULL)
    {
      vash_each_job(job_cand, &(struct word_ctx_s){ c, word });    /* %1 %2 ...: with the job's command shown */
      g->whole_word = true;
    }
  else if (g->tilde && strchr(word, '/') == NULL)
    {
      cands_add(c, word, "~", '/', NULL);
      vash_each_user(user_cand, &(struct word_ctx_s){ c, word });  /* ~name/ */
      g->whole_word = true;
    }
  else if (g->is_cmd && strchr(word, '/') == NULL)
    {
      complete_command(c, word);
    }
  else
    {
      if (!g->is_cmd && c->mode == 0)
        {
          /* The command this word belongs to */

          const char *cs = g->cmd;
          char cmd[128];
          size_t cl;

          while (*cs == ' ' || *cs == '\t')
            {
              cs++;
            }

          cl = strcspn(cs, " \t");
          if (cl > 0 && cl < sizeof(cmd))
            {
              struct spec_ctx_s sc = { c, word };
              const char *lim = var_get("VASH_COMPLETION_TIMEOUT");
              long ms = lim != NULL ? strtol(lim, NULL, 10) : 300;
              int r;

              memcpy(cmd, cs, cl);
              cmd[cl] = '\0';
              int status = g_sh.last_status;
              int pipest[64];
              int npipest = g_sh.nps;

              memcpy(pipest, g_sh.ps, sizeof(pipest));
              g_sh.comp_expired = false;
              g_sh.comp_deadline = ms > 0 ? vash_now_ms() + ms : 0;
              r = vash_comp_from_spec(cmd, g->line, g->len, word, spec_cand, &sc);
              g_sh.comp_deadline = 0;
              g_sh.last_status = status;               /* spec files and -F functions must not change $? */
              g_sh.nps = npipest;
              memcpy(g_sh.ps, pipest, sizeof(pipest));
              if (g_sh.comp_expired)
                {
                  g_sh.unwind = UW_NONE;         /* what was running is abandoned; the candidates so far stay */
                }

              if ((r & VASH_SPEC_FOUND) != 0 && (c->n > 0 || (r & VASH_SPEC_EXCLUSIVE) != 0))
                {
                  g->whole_word = true;
                  g->by_spec = true;
                }
            }
        }

      if (!g->whole_word)
        {
          complete_path(c, word);
        }
    }
}

static void stat_tilde(const char *name, struct stat *st)
{
  char path[VASH_PATH_MAX];

  if (name[0] == '~' && name[1] == '/' && var_get("HOME") != NULL)
    {
      snprintf(path, sizeof(path), "%s%s", var_get("HOME"), name + 1);
      name = path;
    }

  st->st_mode = 0;
  stat(VASH_FS(name), st);
}

/* A word with an unquoted glob in it ("rm *.sh"), not in command position:
 * offer what the pattern matches, each replacing the word, like fish. Returns
 * the number of matches, or 0 to complete the word as a name instead.
 */

static int complete_glob(const char *line, int len, const char *raw, const char *word,
                         char *ins, int inslen, int *del, vash_comp_cand_f list, void *ctx)
{
  struct fieldv_s fv;
  struct stat st;
  int i;
  int n;

  size_t rawlen = (size_t)(line + len - raw);

  if (memchr(raw, '"', rawlen) != NULL || memchr(raw, '\'', rawlen) != NULL ||
      memchr(raw, '\\', rawlen) != NULL ||
      !pat_has_glob(word, NULL, strlen(word)))
    {
      return 0;
    }

  fv_init(&fv);
  if (word[0] == '~' && word[1] == '/' && var_get("HOME") != NULL)
    {
      /* "~/" and a glob: the pattern is looked up under $HOME, the matches keep the "~" */

      size_t hl = strlen(var_get("HOME"));
      char *pat = vash_xmalloc(hl + strlen(word));

      sprintf(pat, "%s%s", var_get("HOME"), word + 1);
      n = glob_expand(pat, NULL, strlen(pat), &fv);
      free(pat);
      for (i = 0; i < fv.n; i++)
        {
          char *t = vash_xmalloc(strlen(fv.v[i]) + 2);

          sprintf(t, "~%s", fv.v[i] + hl);
          free(fv.v[i]);
          fv.v[i] = t;
        }
    }
  else
    {
      n = glob_expand(word, NULL, strlen(word), &fv);
    }

  if (n <= 0)
    {
      fv_free(&fv);
      return 0;
    }

  *del = (int)(line + len - raw);            /* the pattern goes, as for a looser match */
  if (n == 1)
    {
      char *tail;

      stat_tilde(fv.v[0], &st);
      tail = vash_comp_tail(fv.v[0], S_ISDIR(st.st_mode) ? '/' : ' ', 0,
                            word[0] == '~' ? 0 : VASH_Q_TILDE);
      if (tail != NULL)
        {
          snprintf(ins, (size_t)inslen, "%s", tail);
          free(tail);
        }
    }
  else
    {
      for (i = 0; i < n; i++)
        {
          stat_tilde(fv.v[i], &st);
          list(ctx, fv.v[i], NULL, S_ISDIR(st.st_mode) ? '/' : ' ');
          fv.v[i] = NULL;                    /* the callback keeps the string */
        }
    }

  fv_free(&fv);
  return n;
}

/* The word under the cursor, found by reading line[0..len) from the start the
 * way the shell would: quotes and backslashes are removed from it, and $( starts
 * over until its ')'.
 * shortcut: case patterns inside $(...) and here-document bodies are not understood; use the lexer's word rules (wordscan.c) if that ever matters.
 */

struct scan_s
{
  size_t start;                 /* where the word starts in the line */
  size_t head;                  /* the same, past an opening quote */
  size_t base;                  /* past its last '/' (and a quote opening there) */
  size_t eqraw;                 /* past its first '=' */
  size_t cmd;                   /* where its command starts: after the last ; & | ( */
  size_t from;                  /* where it is unquoted to in the buffer */
  size_t len;                   /* of the unquoted word */
  size_t eq;                    /* how much of that is up to the first '=', 0 if none */
  int parens;                   /* open inside this $( */
  char closer;                  /* what ends it: ')' for $(, '`', 0 at the top */
  char headq;                   /* the quote open at head, base, eqraw and the cursor */
  char baseq;
  char eqq;
  char q;                       /* 0, '\'', '"' or '$' for $'...' */
  bool toolong;
};

#define SCAN_NEST 8

static void scan_word(const char *line, size_t len, char *word, size_t size, struct scan_s *s)
{
  struct scan_s outer[SCAN_NEST];
  int depth = 0;
  size_t i;

  memset(s, 0, sizeof(*s));
  for (i = 0; i < len; i++)
    {
      char ch = line[i];
      char next = i + 1 < len ? line[i + 1] : '\0';
      size_t width = 0;         /* of a quote opening or closing here */
      char newq = 0;

      if (ch == '\\' && s->q != '\'')
        {
          if (i + 1 >= len)
            {
              break;
            }

          if (s->q == 0 || (s->q == '"' && strchr("$`\"\\\n", next) != NULL) ||
              (s->q == '$' && strchr("'\"\\nt", next) != NULL))
            {
              ch = line[++i];
              if (s->q == '$')
                {
                  ch = ch == 'n' ? '\n' : ch == 't' ? '\t' : ch;
                }
              else if (ch == '\n')
                {
                  continue;
                }
            }
        }
      else if (s->q != 0 && ch == (s->q == '$' ? '\'' : s->q))
        {
          width = 1;
        }
      else if (s->q == 0 && (ch == '\'' || ch == '"'))
        {
          width = 1;
          newq = ch;
        }
      else if (s->q == 0 && ch == '$' && (next == '\'' || next == '"'))
        {
          width = 2;
          newq = next == '\'' ? '$' : '"';
        }
      else if ((s->q == 0 || s->q == '"') && ch == '`' && s->closer == '`' && s->q == 0 && depth > 0)
        {
          *s = outer[--depth];
          ch = '\001';
        }
      else if ((s->q == 0 || s->q == '"') && ((ch == '$' && next == '(') || ch == '`') && depth < SCAN_NEST)
        {
          outer[depth++] = *s;
          s->closer = ch == '`' ? '`' : ')';
          s->from += s->len;
          s->len = s->eq = 0;
          s->parens = 0;
          s->q = s->headq = s->baseq = 0;
          s->start = s->head = s->base = s->cmd = i + (ch == '`' ? 1 : 2);
          i += ch == '`' ? 0 : 1;
          continue;
        }
      else if (s->q == 0 && ch == ')' && depth > 0 && s->closer == ')' && s->parens == 0)
        {
          *s = outer[--depth];
          ch = '\001';          /* in the outer word: something no name matches */
        }
      else if (s->q == 0 && ch == '#' && i == s->start && memchr(line + i, '\n', len - i) != NULL)
        {
          i = (size_t)((const char *)memchr(line + i, '\n', len - i) - line) - 1;    /* a comment */
          continue;
        }
      else if (s->q == 0 && strchr(" \t\n;&|<>()", ch) != NULL)
        {
          s->parens += ch == '(' ? 1 : ch == ')' ? -1 : 0;
          s->len = s->eq = 0;
          s->toolong = false;
          s->start = s->head = s->base = i + 1;
          s->headq = s->baseq = 0;
          if (strchr(";&|(\n", ch) != NULL)
            {
              s->cmd = i + 1;
            }

          continue;
        }

      if (width > 0)
        {
          if (s->head == i)
            {
              s->head = i + width;
              s->headq = newq;
            }

          if (s->base == i)
            {
              s->base = i + width;
              s->baseq = newq;
            }

          if (s->eq > 0 && s->eqraw == i)
            {
              s->eqraw = i + width;
              s->eqq = newq;
            }

          s->q = newq;
          i += width - 1;
          continue;
        }

      if (s->from + s->len + 1 >= size)
        {
          s->toolong = true;
          continue;
        }

      word[s->from + s->len++] = ch;
      if (ch == '/')
        {
          s->base = i + 1;
          s->baseq = s->q;
        }
      else if (ch == '=' && s->eq == 0)
        {
          s->eq = s->len;
          s->eqraw = i + 1;
          s->eqq = s->q;
        }
    }

  memmove(word, word + s->from, s->len);
  word[s->len] = '\0';
}

/* Complete the word before the cursor. If nothing starts with it, names that
 * start with it in another case are tried, then names that contain it (in either
 * case): those replace what was typed, which is *del bytes before the cursor.
 */

int vash_complete(const char *line, int len, char *ins, int inslen, int *del,
                size_t *skip, int *quote, int *after, vash_comp_cand_f list, void *ctx)
{
  struct scan_s s;
  char rest[256];
  size_t restraw = 0;
  size_t restlen = 0;
  struct cands_s c;
  struct gen_s g;
  size_t have;
  char word[VASH_PATH_MAX];
  const char *w;
  size_t wlen;
  size_t base_off;
  int i;
  int u;
  int n;

  memset(&c, 0, sizeof(c));
  ins[0] = '\0';
  *del = 0;
  *skip = 0;

  *quote = 0;
  *after = 0;
  scan_word(line, (size_t)len, word, sizeof(word), &s);
  if (s.toolong)
    {
      return 0;
    }

  w = line + s.start;
  wlen = s.len;

  /* What follows the cursor in this word, up to a '/' (the next path component): a
   * candidate has to end with it, and replaces it, so "docu|.txt" becomes "document.txt".
   */

  {
    char q = s.q;
    size_t e = (size_t)len;

    for (; line[e] != '\0' && restlen + 1 < sizeof(rest); e++)
      {
        char ch = line[e];

        if (ch == '/' || (q == 0 && strchr(" \t\n;&|<>()", ch) != NULL))
          {
            break;
          }

        if (ch == '\\' && q != '\'' && line[e + 1] != '\0')
          {
            ch = line[++e];
          }
        else if (q != 0 ? ch == (q == '$' ? '\'' : q) : (ch == '\'' || ch == '"'))
          {
            q = q != 0 ? 0 : ch;
            continue;
          }

        rest[restlen++] = ch;
      }

    rest[restlen] = '\0';
    restraw = e - (size_t)len;
    c.rest = rest;
    c.restlen = restlen;
  }

  /* Command position: first word, or right after | ; & ( */

  g.prev = w;
  while (g.prev > line && (g.prev[-1] == ' ' || g.prev[-1] == '\t'))
    {
      g.prev--;
    }

  g.line = line;
  g.len = len;
  g.word = word;
  g.cmd = line + s.cmd;
  g.var = word[0] == '$' && strchr(word, '/') == NULL && line[s.head] == '$' &&
          s.headq != '\'' && s.headq != '$';
  g.tilde = word[0] == '~' && line[s.head] == '~' && s.headq == 0;
  g.is_cmd = g.prev <= g.cmd;
  if (!g.is_cmd)                           /* after "then", "do", "if"...: a command again */
    {
      static const char *const kw[] = { "if", "then", "else", "elif", "do", "while", "until",
                                         "!", "{", "time", "coproc", NULL };
      const char *b = g.prev;
      size_t q;

      while (b > line && !strchr(" \t\n|;&(", b[-1]))
        {
          b--;
        }

      if (b == line || strchr("|;&(\n", b[-1]) != NULL || b[-1] == ' ' || b[-1] == '\t')
        {
          for (q = 0; kw[q] != NULL; q++)
            {
              g.is_cmd = g.is_cmd || (strlen(kw[q]) == (size_t)(g.prev - b) &&
                                      strncmp(b, kw[q], g.prev - b) == 0);
            }
        }
    }

  if (!g.is_cmd)
    {
      n = complete_glob(line, len, w, word, ins, inslen, del, list, ctx);
      if (n > 0)
        {
          return n;
        }
    }

  for (;;)
    {
      for (c.mode = 0; c.mode < 3; c.mode++)
        {
          generate(&c, &g);
          if (c.n > 0 || g.by_spec)
            {
              break;
            }

          cands_free(&c);
        }

      if (c.n == 0 && c.restlen > 0 && !c.oom && !g.by_spec)
        {
          c.restlen = restraw = 0;               /* nothing ends like that: complete up to the cursor only */
          continue;
        }

      if (c.n > 0 || c.oom || g.by_spec || s.eq == 0 || g.word != word)
        {
          break;
        }

      /* Nothing for "--file=na" or "if=na" as a whole: complete what follows the '=' */

      g.word = word + s.eq;
      g.is_cmd = g.var = g.tilde = false;
      wlen -= s.eq;
      if (s.base < s.eqraw)
        {
          s.base = s.head = s.eqraw;
          s.baseq = s.headq = s.eqq;
        }
    }

  if (c.mode == 3)
    {
      c.mode = 2;
    }

  if (c.oom)                               /* too many for the memory there is: offer none */
    {
      cands_free(&c);
      return 0;
    }

  n = c.n;
  if (n > 1)
    {
      qsort(c.e, n, sizeof(c.e[0]), cmp_names);
      for (i = 1, u = 0; i < n; i++)            /* the same name from several sources */
        {
          if (strcmp(c.e[i].name, c.e[u].name) == 0)
            {
              free(c.e[i].name);
              free(c.e[i].desc);
            }
          else
            {
              c.e[++u] = c.e[i];
            }
        }

      c.n = n = u + 1;
    }

  /* How much of the word the names are matched against: all of it, or what
   * follows the last '/' when a path is completed.
   */

  {
    const char *slash = strrchr(g.word, '/');

    base_off = slash != NULL && !g.whole_word ? (size_t)(slash + 1 - g.word) : 0;
    have = wlen - base_off;
  }

  *quote = s.q;
  if (c.mode > 0 && n > 0)
    {
      /* Looser matches replace the typed text, from where the names go */

      *del = len - (int)(g.whole_word ? s.head : s.base);
      *quote = g.whole_word ? s.headq : s.baseq;
      have = 0;
    }

  *after = (int)restraw;                /* these bytes of the line go, the candidate has them */
  if (n == 1 && c.e[0].suffix != '\0' && (line[len + *after] == c.e[0].suffix ||
      (c.e[0].suffix == ' ' && line[len + *after] == '\t')))
    {
      (*after)++;                       /* the space or '/' that follows is the one it adds */
    }

  if (g.var)
    {
      *quote |= VASH_Q_RAW;             /* "$NAME" is meant to expand */
    }

  if (g.word[0] != '~')
    {
      *quote |= VASH_Q_TILDE;           /* a name that starts with '~' */
    }

  if (n == 1)
    {
      char *tail = vash_comp_tail(c.e[0].name, c.e[0].suffix, have, *quote);

      if (tail != NULL)
        {
          snprintf(ins, (size_t)inslen, "%s", tail);
          free(tail);
        }
    }
  else if (n > 1)
    {
      /* Longest common prefix of the (unescaped) names, when they all start with the word */

      size_t common = strlen(c.e[0].name);

      for (i = 1; i < n; i++)
        {
          size_t k = 0;

          while (k < common && c.e[i].name[k] == c.e[0].name[k])
            {
              k++;
            }

          common = k;
        }

      common = common > c.restlen ? common - c.restlen : 0;   /* the rest is in the line already */
      while (common > 0 && (c.e[0].name[common] & 0xc0) == 0x80)
        {
          common--;                             /* not in the middle of a UTF-8 character */
        }

      if (c.mode == 0 && common > have)
        {
          char *name = strndup(c.e[0].name, common);
          char *tail = name != NULL ? vash_comp_tail(name, '\0', have, *quote) : NULL;

          if (tail != NULL && strlen(tail) < (size_t)inslen)
            {
              strcpy(ins, tail);
            }

          free(tail);
          free(name);
        }

      *skip = have;
      for (i = 0; i < n; i++)               /* the callback keeps the strings */
        {
          list(ctx, c.e[i].name, c.e[i].desc, c.e[i].suffix);
          c.e[i].name = c.e[i].desc = NULL;
        }
    }

  cands_free(&c);
  return n;
}

void vash_commands_refresh(void)
{
  refresh_commands();
}

/* Does 'name' run something: a keyword, alias, function, builtin, a program in
 * the cached $PATH table, or a path to an executable file? For highlighting.
 */

bool vash_is_command(const char *name)
{
  struct stat st;
  int lo = 0;
  int hi;

  if (vash_parser_reserved_word(name) || alias_find(name) != NULL ||
      func_find(name) != NULL || builtin_find(name) != NULL || is_tbx_command(name))
    {
      return true;
    }

  if (strchr(name, '/') != NULL)
    {
      return stat(VASH_FS(name), &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0111) != 0;
    }

  hi = g_ncmds;                         /* the table was refreshed by vash_commands_refresh() */
  while (lo < hi)
    {
      int mid = (lo + hi) / 2;
      int r = strcmp(CMD(mid), name);

      if (r == 0)
        {
          return true;
        }

      if (r < 0)
        {
          lo = mid + 1;
        }
      else
        {
          hi = mid;
        }
    }

  return false;
}
