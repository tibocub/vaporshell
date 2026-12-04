/*
 * history.c -- command history.
 *
 * The list is plain malloc()'d strings, oldest first, trimmed to $HISTSIZE.
 * $HISTFILE is read once at startup and the new entries are appended to it
 * on exit, so shells running side by side merge their histories instead of
 * overwriting each other's.
 */

#include <nuttx/config.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "vaporshell.h"
#include "exec.h"
#include "history.h"
#include "expand.h"
#include "mode.h"

#ifdef VAPORSHELL_POSIX
#  define HIST_DEFAULT_SIZE 500
#else
#  define HIST_DEFAULT_SIZE 100         /* a few KB of RAM matter on a microcontroller */
#endif

static char **g_hist;
static int g_n;
static int g_cap;
static long g_base;             /* entries dropped from the front: numbering continues */
static int g_saved;             /* g_hist[0..g_saved) are in HISTFILE already */
static bool g_rewrite;          /* the file is longer than HISTSIZE: rewrite it on save */

static long limit_var(const char *name, long dflt)
{
  const char *v = var_get(name);
  char *end;
  long n;

  if (v == NULL || *v == '\0')
    {
      return dflt;
    }

  n = strtol(v, &end, 10);
  return (*end == '\0' && n >= 0) ? n : dflt;
}

static const char *histfile(void)
{
  return var_get("HISTFILE");
}

static void drop_front(int k)
{
  int i;

  for (i = 0; i < k && i < g_n; i++)
    {
      free(g_hist[i]);
    }

  memmove(g_hist, g_hist + k, (size_t)(g_n - k) * sizeof(char *));
  g_n -= k;
  g_saved = g_saved > k ? g_saved - k : 0;
  g_base += k;
}

static void push(char *owned)
{
  long max = limit_var("HISTSIZE", HIST_DEFAULT_SIZE);

  if (g_n == g_cap)
    {
      g_cap = g_cap > 0 ? g_cap * 2 : 32;
      g_hist = vash_xrealloc(g_hist, (size_t)g_cap * sizeof(char *));
    }

  g_hist[g_n++] = owned;
  if (g_n > max)
    {
      drop_front(g_n - (int)max);
    }

  g_sh.hist_num = g_base + g_n;
}

void vash_hist_init(void)
{
  const char *home = var_get("HOME");
  const char *file = histfile();
  FILE *f;
  char *line = NULL;
  size_t cap = 0;
  ssize_t len;
  long nread = 0;

  if (file == NULL && home != NULL && *home != '\0')
    {
      char *def = vash_xmalloc(strlen(home) + 16);

      sprintf(def, "%s/.vash_history", home);
      var_set("HISTFILE", def);
      free(def);
      file = histfile();
    }

  if (file == NULL || (f = fopen(file, "r")) == NULL)
    {
      return;
    }

  while ((len = getline(&line, &cap, f)) >= 0)
    {
      if (len > 0 && line[len - 1] == '\n')
        {
          line[--len] = '\0';
        }

      if (len > 0)
        {
          push(vash_xstrdup(line));
          nread++;
        }
    }

  free(line);
  fclose(f);
  g_saved = g_n;
  g_rewrite = nread > limit_var("HISTSIZE", HIST_DEFAULT_SIZE);
}

/* HISTCONTROL: ignorespace, ignoredups, ignoreboth, erasedups. */

void vash_hist_add(const char *line)
{
  const char *ctl = var_get("HISTCONTROL");
  int i;

  if (line[0] == '\0')
    {
      return;
    }

  if (ctl != NULL)
    {
      if ((strstr(ctl, "ignorespace") != NULL || strstr(ctl, "ignoreboth") != NULL) &&
          line[0] == ' ')
        {
          return;
        }

      if ((strstr(ctl, "ignoredups") != NULL || strstr(ctl, "ignoreboth") != NULL) &&
          g_n > 0 && strcmp(g_hist[g_n - 1], line) == 0)
        {
          return;
        }

      if (strstr(ctl, "erasedups") != NULL)
        {
          for (i = g_n - 1; i >= 0; i--)
            {
              if (strcmp(g_hist[i], line) == 0)
                {
                  free(g_hist[i]);
                  memmove(g_hist + i, g_hist + i + 1,
                          (size_t)(g_n - i - 1) * sizeof(char *));
                  g_n--;
                  if (i < g_saved)
                    {
                      g_saved--;
                    }
                }
            }
        }
    }

  push(vash_xstrdup(line));
}

int vash_hist_count(void)
{
  return g_n;
}

const char *vash_hist_get(int i)
{
  return (i >= 0 && i < g_n) ? g_hist[i] : NULL;
}

static int write_entries(const char *file, int from, bool truncate)
{
  int fd = open(file, O_WRONLY | O_CREAT | (truncate ? O_TRUNC : O_APPEND), 0600);
  FILE *f = fd >= 0 ? fdopen(fd, "w") : NULL;       /* typed commands often hold secrets: owner only */
  int i;

  if (f == NULL)
    {
      return -1;
    }

  for (i = from; i < g_n; i++)
    {
      fputs(g_hist[i], f);
      fputc('\n', f);
    }

  return fclose(f) == 0 ? 0 : -1;
}

void vash_hist_save(void)
{
  const char *file = histfile();

  if (file != NULL && *file != '\0' &&
      write_entries(file, g_rewrite ? 0 : g_saved, g_rewrite) == 0)
    {
      g_saved = g_n;
      g_rewrite = false;
    }
}

void vash_hist_fini(void)
{
  int i;

  for (i = 0; i < g_n; i++)
    {
      free(g_hist[i]);
    }

  free(g_hist);
  g_hist = NULL;
  g_n = g_cap = g_saved = 0;
  g_base = 0;
}

/* history [n] | -c | -d offset | -a | -w | -r | -s arg... | -p arg... */

int bi_history(int argc, char **argv)
{
  const char *file = histfile();
  int i;

  if (argc >= 2 && argv[1][0] == '-' && argv[1][1] != '\0')
    {
      switch (argv[1][1])
        {
          case 'c':
            for (i = 0; i < g_n; i++)
              {
                free(g_hist[i]);
              }

            g_base = 0;                  /* bash starts numbering again */
            g_n = g_saved = 0;
            g_sh.hist_num = 0;
            return 0;

          case 'd':
            {
              long off = argc > 2 ? strtol(argv[2], NULL, 10) : 0;
              long idx = off < 0 ? g_n + off : off - g_base - 1;

              if (idx < 0 || idx >= g_n)
                {
                  vash_err("history: %s: history position out of range", argc > 2 ? argv[2] : "");
                  return 1;
                }

              free(g_hist[idx]);
              memmove(g_hist + idx, g_hist + idx + 1,
                      (size_t)(g_n - idx - 1) * sizeof(char *));
              g_n--;
              if (idx < g_saved)
                {
                  g_saved--;
                }

              return 0;
            }

          case 'a':
            vash_hist_save();
            return 0;

          case 'w':
            if (file != NULL && write_entries(file, 0, true) == 0)
              {
                g_saved = g_n;
                return 0;
              }

            return 1;

          case 'r':
            {
              FILE *f = file != NULL ? fopen(file, "r") : NULL;
              char *line = NULL;
              size_t cap = 0;
              ssize_t len;

              if (f == NULL)
                {
                  return 1;
                }

              while ((len = getline(&line, &cap, f)) >= 0)
                {
                  if (len > 0 && line[len - 1] == '\n')
                    {
                      line[--len] = '\0';
                    }

                  if (len > 0)
                    {
                      push(vash_xstrdup(line));
                    }
                }

              free(line);
              fclose(f);
              return 0;
            }

          case 's':
            {
              struct sbuf_s b;

              sb_init(&b);
              for (i = 2; i < argc; i++)
                {
                  if (i > 2)
                    {
                      sb_addc(&b, ' ');
                    }

                  sb_adds(&b, argv[i]);
                }

              if (b.s != NULL)
                {
                  push(sb_take(&b));
                }

              return 0;
            }

          case 'p':                          /* the expansion of each argument, printed, nothing stored */
            for (i = 2; i < argc; i++)
              {
                bool failed;
                bool print;
                char *x = vash_hist_expand_ex(argv[i], &failed, &print);

                if (failed)
                  {
                    return 1;                /* the error is printed already */
                  }

                printf("%s\n", x != NULL ? x : argv[i]);
                free(x);
              }

            return 0;

          default:
            vash_err("history: %s: invalid option", argv[1]);
            return 2;
        }
    }

  {
    long show = g_n;

    if (argc > 1)
      {
        char *end;

        show = strtol(argv[1], &end, 10);
        if (*end != '\0' || show < 0)
          {
            vash_err("history: %s: numeric argument required", argv[1]);
            return 1;
          }
      }

    for (i = g_n > show ? g_n - (int)show : 0; i < g_n; i++)
      {
        printf("%5ld  %s\n", g_base + i + 1, g_hist[i]);
      }
  }

  return 0;
}

/* ---- Word designators and modifiers: !!:2-3 !$ !-2:^ !str:s/a/b/ :gs/a/b/ :h :t :r :e :q ----
 * shortcut: words split on blanks and quotes ('..' ".." and backslash keep a word together);
 * :p and :x are not done, and a missing event or word is an error, as in bash.
 */

static const char *find_event(const char *p, size_t *len);

struct hw_s { const char *s; size_t n; };

static int hist_words(const char *ev, struct hw_s *w, int max)
{
  const char *p = ev;
  int k = 0;

  for (; k < max; )
    {
      char q = 0;

      p += strspn(p, " \t");
      if (*p == '\0')
        {
          break;
        }

      w[k].s = p;
      for (; *p != '\0' && (q != 0 || (*p != ' ' && *p != '\t')); p++)
        {
          if (*p == '\\' && p[1] != '\0')
            {
              p++;
            }
          else if (q == 0 && (*p == '\'' || *p == '"'))
            {
              q = *p;
            }
          else if (*p == q)
            {
              q = 0;
            }
        }

      w[k].n = (size_t)(p - w[k].s);
      k++;
    }

  return k;
}

static char *g_search;                 /* the string of the last !?str? */
static char *g_match_text;             /* the word the last !?str? found: what % stands for */
static char g_want_quote;              /* a :q or :x seen: applied once, after the other modifiers */
static bool g_hist_print;              /* a :p was seen in this line */
static char *g_sub_old;
static char *g_sub_new;

/* Applies one :modifier (p points after the colon) to the text in 'o' from 'from'. Returns the
 * length consumed, or 0 if it is not a modifier (or failed: *bad is set).
 */

static size_t hist_modify(struct sbuf_s *o, size_t from, const char *p, bool *bad)
{
  size_t used = 0;
  bool global = false;
  char *text = vash_xstrndup(o->s + from, o->len - from);
  struct sbuf_s r;
  char m;

  if (*p == 'g' || *p == 'a')           /* :a is :g */
    {
      global = true;
      used++;
    }

  m = p[used++];
  sb_init(&r);
  if (m == 'h' || m == 't' || m == 'r' || m == 'e')
    {
      const char *slash = strrchr(text, '/');
      const char *dot = strrchr(slash != NULL ? slash : text, '.');

      if (m == 'h')
        {
          sb_addn(&r, text, slash != NULL ? (size_t)(slash - text) : strlen(text));
        }
      else if (m == 't')
        {
          sb_adds(&r, slash != NULL ? slash + 1 : text);
        }
      else if (m == 'r')
        {
          sb_addn(&r, text, dot != NULL && dot != (slash != NULL ? slash + 1 : text) ? (size_t)(dot - text) : strlen(text));
        }
      else
        {
          sb_adds(&r, dot != NULL ? dot : text);        /* bash: no suffix, no change */
        }
    }
  else if (m == 'q' || m == 'x')         /* quote the whole (q) or each word (x), once, at the end */
    {
      g_want_quote = m;
      sb_adds(&r, text);
    }
  else if (m == 'p')                     /* show it, do not run it */
    {
      g_hist_print = true;
      sb_adds(&r, text);
    }
  else if (m == 's' || m == '&')
    {
      if (m == 's')
        {
          char d = p[used];
          const char *a = p + used + 1;
          const char *e1 = a;
          const char *e2;
          const char *k;
          struct sbuf_s so;
          struct sbuf_s sn;

          if (d == '\0')                 /* a bare :s does nothing */
            {
              sb_adds(&r, text);
              goto done;
            }

          for (; *e1 != '\0' && *e1 != d; e1++)       /* \d is the delimiter itself */
            {
              e1 += *e1 == '\\' && e1[1] != '\0' ? 1 : 0;
            }

          if (*e1 == '\0')
            {
              *bad = true;
              goto out;
            }

          for (e2 = e1 + 1; *e2 != '\0' && *e2 != d; e2++)
            {
              e2 += *e2 == '\\' && e2[1] != '\0' ? 1 : 0;
            }

          sb_init(&so);
          sb_init(&sn);
          for (k = a; k < e1; k++)
            {
              k += *k == '\\' && k[1] == d && k + 1 < e1 ? 1 : 0;
              sb_addc(&so, *k);
            }

          sb_addn(&sn, e1 + 1, (size_t)(e2 - e1 - 1));
          e2 = *e2 == '\0' ? NULL : e2;
          free(g_sub_old);
          free(g_sub_new);
          g_sub_old = sb_take(&so);
          g_sub_new = sb_take(&sn);
          used = (size_t)((e2 != NULL ? e2 + 1 : e1 + 1 + strlen(e1 + 1)) - p);
        }

      if ((g_sub_old == NULL || g_sub_old[0] == '\0') && g_search != NULL)
        {
          free(g_sub_old);
          g_sub_old = vash_xstrdup(g_search);          /* an empty old string: the last !?str? */
        }

      if (g_sub_old == NULL || g_sub_old[0] == '\0')
        {
          *bad = true;
          goto out;
        }

      {
        const char *t = text;
        bool done = false;
        const char *hit;

        while ((hit = strstr(t, g_sub_old)) != NULL && (global || !done))
          {
            const char *nw;

            sb_addn(&r, t, (size_t)(hit - t));
            for (nw = g_sub_new; *nw != '\0'; nw++)
              {
                if (*nw == '&')
                  {
                    sb_adds(&r, g_sub_old);
                  }
                else
                  {
                    if (*nw == '\\' && nw[1] != '\0')
                      {
                        nw++;
                      }

                    sb_addc(&r, *nw);
                  }
              }

            t = hit + strlen(g_sub_old);
            done = true;
          }

        if (!done)
          {
            *bad = true;
            goto out;
          }

        sb_adds(&r, t);
      }
    }
  else
    {
      used = 0;
      goto out;
    }

done:
  o->len = from;
  sb_adds(o, r.s != NULL ? r.s : "");
  if (o->s != NULL)
    {
      o->s[o->len] = '\0';
    }

out:
  sb_free(&r);
  free(text);
  return *bad ? 0 : used;
}

/* Expands the event at p (a '!'): appends to o, sets *len to what it covered. false: error. */

static const char *hist_event(struct sbuf_s *o, const char *p, size_t *len)
{
  const char *ev;
  const char *q;
  struct hw_s w[128];
  int nw;
  int first = 0;
  int last = -1;
  bool have_spec = false;
  bool empty_ok = false;
  size_t from = o->len;
  const char *msg = "event not found";

  static char *sofar;                   /* !#'s text, kept until the next event */

  free(sofar);
  sofar = NULL;
  if (p[1] == '#')
    {
      sofar = vash_xstrndup(o->s != NULL ? o->s : "", o->len);      /* !#: the line typed so far */
      ev = sofar;
      *len = 2;
    }
  else if (strchr(":$^*%", p[1]) != NULL)
    {
      ev = g_n > 0 ? g_hist[g_n - 1] : NULL;
      *len = 1;
    }
  else
    {
      ev = find_event(p, len);
    }

  if (ev == NULL)
    {
      return msg;
    }

  q = p + *len;
  nw = hist_words(ev, w, 128);
  if (*q == ':' && (isdigit((unsigned char)q[1]) || (q[1] != '\0' && strchr("^$*-%", q[1]) != NULL)))
    {
      q++;
      have_spec = true;
    }
  else if (*q != '\0' && strchr("^$*%-", *q) != NULL)
    {
      have_spec = true;
    }

  if (have_spec)
    {
      msg = "bad word specifier";
      if (isdigit((unsigned char)*q))
        {
          char *e;

          first = (int)strtol(q, &e, 10);
          last = first;
          q = e;
          if (*q == '-')
            {
              q++;
              if (isdigit((unsigned char)*q))
                {
                  last = (int)strtol(q, &e, 10);
                  q = e;
                }
              else if (*q == '$')
                {
                  last = nw - 1;
                  q++;
                }
              else
                {
                  last = nw - 2;                 /* "n-": up to, not including, the last word */
                  empty_ok = true;
                }
            }
          else if (*q == '*')
            {
              last = nw - 1;
              q++;
            }
        }
      else if (*q == '-')
        {
          char *e;

          q++;
          first = 0;
          if (isdigit((unsigned char)*q))
            {
              last = (int)strtol(q, &e, 10);
              q = e;
            }
          else if (*q == '$')
            {
              last = nw - 1;
              q++;
            }
          else
            {
              last = nw - 2;                     /* ":-": all but the last word */
              empty_ok = true;
            }
        }
      else if (*q == '^')
        {
          first = last = 1;
          q++;
          if (*q == '*')                   /* ^* is 1* */
            {
              last = nw - 1;
              q++;
            }
          else if (*q == '^')              /* bash takes one more ^ along: !^^ is !^ */
            {
              q++;
            }
        }
      else if (*q == '$')
        {
          first = last = nw - 1;
          q++;
          if (nw == 0)
            {
              empty_ok = true;             /* nothing to take a last word from: empty, not an error */
              first = 1;
              last = 0;
            }
        }
      else if (*q == '*')
        {
          first = 1;
          last = nw - 1;
          q++;
          if (nw < 2)
            {
              empty_ok = true;         /* "!*" with no arguments is empty, not an error */
              first = 1;
              last = 0;
            }
        }
      else if (*q == '%')
        {
          q++;                           /* the word the last !?str? matched; none: empty */
          sb_adds(o, g_match_text != NULL ? g_match_text : "");
          goto modifiers;
        }
      else
        {
          return msg;
        }

      if (first < 0 || (last >= nw && !empty_ok) || last < first - 1 || (last == first - 1 && !empty_ok))
        {
          *len = (size_t)(q - p);
          return msg;
        }

      {
        int k;

        for (k = first; k <= last; k++)
          {
            sb_adds(o, k > first ? " " : "");
            sb_addn(o, w[k].s, w[k].n);
          }
      }
    }
  else
    {
      sb_adds(o, ev);
    }

modifiers:
  for (; *q == ':'; )
    {
      bool bad = false;
      size_t u = hist_modify(o, from, q + 1, &bad);

      if (u == 0)
        {
          *len = (size_t)(q - p);
          return bad ? "modifier failed" : "unrecognized history modifier";
        }

      q += 1 + u;
    }

  if (g_want_quote != 0)
    {
      char *text = vash_xstrndup(o->s + from, o->len - from);
      struct sbuf_s r;
      char *qd;

      sb_init(&r);
      if (g_want_quote == 'q')
        {
          qd = vash_quote_word(text);
          sb_adds(&r, qd);
          free(qd);
        }
      else                              /* x: each blank-separated field, empty ones too, like bash */
        {
          const char *t = text;

          for (; ; )
            {
              size_t n = strcspn(t, " \t\n");
              char *word = vash_xstrndup(t, n);

              qd = vash_quote_word(word);
              sb_adds(&r, qd);
              free(qd);
              free(word);
              t += n;
              if (*t == '\0')
                {
                  break;
                }

              sb_addc(&r, ' ');
              t++;
            }
        }

      o->len = from;
      sb_adds(o, r.s != NULL ? r.s : "");
      sb_free(&r);
      free(text);
      g_want_quote = 0;
    }

  *len = (size_t)(q - p);
  return NULL;
}

/* The entry an event names: !! !n !-n !prefix !?text?; NULL if none. *len gets the event's length. */

static const char *find_event(const char *p, size_t *len)
{
  const char *q = p + 1;
  char *pat;
  size_t n;
  int i;

  if (*q == '!')
    {
      *len = 2;
      return g_n > 0 ? g_hist[g_n - 1] : NULL;
    }

  if (isdigit((unsigned char)*q) || (*q == '-' && isdigit((unsigned char)q[1])))
    {
      char *end;
      long v = strtol(q, &end, 10);

      *len = (size_t)(end - p);
      v = v < 0 ? g_n + v : v - g_base - 1;
      return v >= 0 && v < g_n ? g_hist[v] : NULL;
    }

  if (*q == '?')
    {
      const char *close = strchr(q + 1, '?');

      n = close != NULL ? (size_t)(close - q - 1) : strlen(q + 1);
      *len = n + (close != NULL ? 3 : 2);
      q++;
    }
  else
    {
      n = strcspn(q, " \t\n;|&()<>'\"$^*:%-");
      *len = n + 1;
    }

  pat = vash_xstrndup(q, n);
  for (i = g_n - 1; n > 0 && i >= 0; i--)
    {
      if (p[1] == '?' ? strstr(g_hist[i], pat) != NULL : strncmp(g_hist[i], pat, n) == 0)
        {
          break;
        }
    }

  if (p[1] == '?' && n > 0)
    {
      free(g_search);
      g_search = vash_xstrdup(pat);
    }

  if (i >= 0 && n > 0 && p[1] == '?')
    {
      struct hw_s hw[128];
      const char *hit = strstr(g_hist[i], pat);
      int nwords = hist_words(g_hist[i], hw, 128);
      int k;

      free(g_match_text);
      g_match_text = NULL;
      for (k = 0; k < nwords; k++)
        {
          if (hit >= hw[k].s && hit < hw[k].s + hw[k].n)
            {
              g_match_text = vash_xstrndup(hw[k].s, hw[k].n);
            }
        }
    }

  free(pat);
  return i >= 0 && n > 0 ? g_hist[i] : NULL;
}

/* bash's history expansion: !! !$ !^ !* !n !-n !prefix !?text? (each with :$ :^ :* :n) and
 * ^old^new^. NULL when the line holds none; an unknown event prints an error and gives "".
 * Single quotes and a backslash turn it off.
 */

char *vash_hist_expand_ex(const char *line, bool *failed, bool *print_only);

char *vash_hist_expand(const char *line)
{
  bool failed;
  bool print;
  char *x = vash_hist_expand_ex(line, &failed, &print);

  if (failed)
    {
      free(x);
      return vash_xstrdup("");
    }

  return x;
}

/* The same, with the error and :p told apart from an expansion that is empty. */

char *vash_hist_expand_ex(const char *line, bool *failed, bool *print_only)
{
  struct sbuf_s o;
  bool sq = false;
  bool dq = false;
  bool changed = false;
  const char *p = line;
  const char *ev_end = line;                  /* where the last event ended: its $ or * is not text */

  *failed = false;
  g_hist_print = false;
  g_want_quote = 0;
  sb_init(&o);
  if (line[0] == '^' && g_n > 0)             /* ^old^new^rest is !!:s^old^new^ and rest */
    {
      char *q = vash_xmalloc(strlen(line) + 5);
      bool f2;
      bool p2;
      char *x;

      sprintf(q, "!!:s%s", line);
      x = vash_hist_expand_ex(q, &f2, &p2);
      free(q);
      *failed = f2;
      *print_only = p2;
      sb_free(&o);
      return x;
    }

  while (*p != '\0')
    {
      char c = *p;
      size_t len;

      if (c == '\\' && p[1] != '\0')
        {
          sb_addn(&o, p, 2);
          p += 2;
          continue;
        }

      if (c == '#' && !sq && !dq && (p == line || p[-1] == ' ' || p[-1] == '\t'))
        {
          size_t k = strcspn(p, "\n");          /* a comment: no expansion in it */

          sb_addn(&o, p, k);
          p += k;
          continue;
        }

      if (c == '\'' && !dq)
        {
          sq = !sq;
        }
      else if (c == '"' && !sq)
        {
          dq = !dq;
        }

      if (c != '!' || sq || p[1] == '\0' || strchr(" \t\n\r=;&()|<>", p[1]) != NULL ||
          (p > line && p[-1] == '\\') ||                  /* bash: no expansion right after any backslash */
          (p - line > 1 && p[-1] == '$' && p - 1 >= ev_end) ||   /* ... nor in $! (not at the very start) */
          (p[1] != '!' && ((p > line && p[-1] == '[' && strchr(p + 1, ']') != NULL) ||     /* [!a-z] and ${!name} */
                           (p - line > 1 && p[-1] == '{' && p[-2] == '$' && strchr(p + 1, '}') != NULL))))
        {
          sb_addc(&o, c);
          p++;
          continue;
        }

      {
        const char *err = hist_event(&o, p, &len);

        if (err != NULL)
          {
            vash_err("%.*s: %s", (int)len, p, err);
            sb_free(&o);
            *failed = true;
            return NULL;
          }
      }

      changed = true;
      p += len;
      ev_end = p;
    }

  *print_only = g_hist_print;
  if (!changed)
    {
      sb_free(&o);
      return NULL;
    }

  return o.s != NULL ? sb_take(&o) : vash_xstrdup("");
}

/* An entry named by number (negative: from the end) or by its first characters. */

static int fc_ref(const char *a, int dflt, int end)
{
  char *e;
  long n;
  int i;

  if (a == NULL)
    {
      return dflt;
    }

  n = strtol(a, &e, 10);
  if (*e == '\0')
    {
      n = n < 0 ? end + n : n - g_base - 1;
      return n < 0 ? 0 : n >= end ? end - 1 : (int)n;
    }

  for (i = end - 1; i >= 0; i--)
    {
      if (strncmp(g_hist[i], a, strlen(a)) == 0)
        {
          return i;
        }
    }

  vash_err("fc: no command found");
  return -1;
}

/* fc [-lnr] [first [last]] | fc -s [old=new] [cmd]. No editor: fc without -l or -s is refused.
 * The fc line itself is already the newest entry; it is left out, and -s puts the command there.
 */

int bi_fc(int argc, char **argv)
{
  int end = g_n > 0 && strncmp(g_hist[g_n - 1], "fc", 2) == 0 ? g_n - 1 : g_n;
  bool list = false;
  bool nonum = false;
  bool rev = false;
  bool redo = false;
  int i = 1;
  int a;
  int b;

  for (; i < argc && argv[i][0] == '-' && argv[i][1] != '\0' && !isdigit((unsigned char)argv[i][1]); i++)
    {
      const char *o;

      for (o = argv[i] + 1; *o != '\0'; o++)
        {
          switch (*o)
            {
              case 'l': list = true; break;
              case 'n': nonum = true; break;
              case 'r': rev = true; break;
              case 's': redo = true; break;
              default:
                vash_err("fc: -%c: not supported (use -l or -s)", *o);
                return 2;
            }
        }
    }

  if (end == 0)
    {
      vash_err("fc: no command found");
      return 1;
    }

  if (redo)
    {
      const char *sub = i < argc && strchr(argv[i], '=') != NULL ? argv[i++] : NULL;
      const char *eq = sub != NULL ? strchr(sub, '=') : NULL;
      char *old = eq != NULL ? vash_xstrndup(sub, (size_t)(eq - sub)) : NULL;
      const char *at;
      struct sbuf_s o;
      char *cmd;
      int status;

      a = fc_ref(i < argc ? argv[i] : NULL, end - 1, end);
      if (a < 0)
        {
          free(old);
          return 1;
        }

      sb_init(&o);
      at = old != NULL && *old != '\0' ? strstr(g_hist[a], old) : NULL;
      if (at != NULL)
        {
          sb_addn(&o, g_hist[a], (size_t)(at - g_hist[a]));
          sb_adds(&o, eq + 1);
          sb_adds(&o, at + strlen(old));
        }
      else
        {
          sb_adds(&o, g_hist[a]);
        }

      free(old);
      cmd = sb_take(&o);
      fprintf(stderr, "%s\n", cmd);
      if (end < g_n)
        {
          free(g_hist[end]);
          g_hist[end] = vash_xstrdup(cmd);
        }

      status = run_string(cmd, strlen(cmd));
      free(cmd);
      return status;
    }

  if (!list)
    {
      vash_err("fc: editing is not supported (use -l or -s)");
      return 2;
    }

  a = fc_ref(i < argc ? argv[i] : NULL, end > 16 ? end - 16 : 0, end);
  b = fc_ref(i + 1 < argc ? argv[i + 1] : NULL, end - 1, end);
  if (a < 0 || b < 0)
    {
      return 1;
    }

  if (a > b)
    {
      int t = a;

      a = b;
      b = t;
      rev = !rev;
    }

  for (i = rev ? b : a; i >= a && i <= b; i += rev ? -1 : 1)
    {
      if (nonum)
        {
          printf(vash_feat(VF_BASH_INFO_FORMATS) ? "\t %s\n" : "\t%s\n", g_hist[i]);   /* bash: a blank (or *) marks edited entries */
        }
      else
        {
          printf(vash_feat(VF_BASH_INFO_FORMATS) ? "%ld\t %s\n" : "%ld\t%s\n", g_base + i + 1, g_hist[i]);
        }
    }

  return 0;
}
