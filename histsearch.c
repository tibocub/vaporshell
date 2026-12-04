/*
 * histsearch.c -- fuzzy matching of a query against a history line (fzf's
 * rules, in a few lines): see histsearch.h. No allocation, no state.
 */

#include <nuttx/config.h>

#include <ctype.h>
#include <stdbool.h>
#include <string.h>

#include "histsearch.h"

#define HS_MAXTERM 64           /* longer words are cut */

enum { M_FUZZY, M_EXACT, M_PREFIX, M_SUFFIX };

static int fold(int c, bool ci)
{
  return ci && c >= 'A' && c <= 'Z' ? c + 'a' - 'A' : c;
}

static bool boundary(const char *l, size_t p)
{
  return p == 0 || !(isalnum((unsigned char)l[p - 1]) || (unsigned char)l[p - 1] >= 0x80);
}

static void set_mark(unsigned char *mark, size_t marksz, size_t p)
{
  if (mark != NULL && p < marksz)
    {
      mark[p] = 1;
    }
}

/* Score of one word of the query against the line, 0 if it does not match. */

static int term_score(const char *t, size_t tl, int mode, const char *line, size_t ll,
                      unsigned char *mark, size_t marksz)
{
  bool ci = true;
  size_t pos[HS_MAXTERM];
  size_t i;
  size_t j;
  size_t k;
  int score = 0;

  for (i = 0; i < tl; i++)
    {
      ci = ci && !(t[i] >= 'A' && t[i] <= 'Z');       /* smart case */
    }

  if (tl > HS_MAXTERM)
    {
      tl = HS_MAXTERM;
    }

  if (tl == 0 || tl > ll)
    {
      return tl == 0 ? 1 : 0;
    }

  if (mode == M_FUZZY)
    {
      size_t end;

      for (i = 0, j = 0; i < ll && j < tl; i++)       /* forward: does it fit at all */
        {
          j += fold((unsigned char)line[i], ci) == fold((unsigned char)t[j], ci);
        }

      if (j < tl)
        {
          return 0;
        }

      end = i;
      for (i = end, k = tl; i > 0 && k > 0; )        /* backward: the tightest fit */
        {
          i--;
          if (fold((unsigned char)line[i], ci) == fold((unsigned char)t[k - 1], ci))
            {
              pos[--k] = i;
            }
        }
    }
  else
    {
      size_t at = ll;

      if (mode == M_PREFIX)
        {
          at = 0;
        }
      else if (mode == M_SUFFIX)
        {
          at = ll - tl;
        }
      else
        {
          for (i = 0; i + tl <= ll && at == ll; i++)
            {
              for (j = 0; j < tl && fold((unsigned char)line[i + j], ci) == fold((unsigned char)t[j], ci); j++)
                {
                }

              at = j == tl ? i : at;
            }
        }

      for (j = 0; at < ll && j < tl; j++)
        {
          if (fold((unsigned char)line[at + j], ci) != fold((unsigned char)t[j], ci))
            {
              return 0;
            }

          pos[j] = at + j;
        }

      if (at >= ll)
        {
          return 0;
        }

      score = mode == M_EXACT ? 10 : 20;
    }

  for (k = 0; k < tl; k++)                            /* what the match is worth */
    {
      score += 16;
      if (boundary(line, pos[k]))
        {
          score += 8;
        }

      if (k > 0 && pos[k] == pos[k - 1] + 1)
        {
          score += 6;                                 /* in a row */
        }
      else if (k > 0)
        {
          size_t gap = pos[k] - pos[k - 1] - 1;

          score -= (int)(gap < 4 ? gap : 4);
        }

      set_mark(mark, marksz, pos[k]);
    }

  return score + (pos[0] == 0 ? 8 : 0);
}

int vash_hs_match(const char *query, const char *line, unsigned char *mark, size_t marksz)
{
  size_t ll = strlen(line);
  int total = 0;
  bool any = false;

  if (mark != NULL)
    {
      memset(mark, 0, marksz);
    }

  while (*query != '\0')
    {
      size_t tl;
      int mode = M_FUZZY;
      bool neg = false;
      int s;

      while (*query == ' ' || *query == '\t')
        {
          query++;
        }

      tl = strcspn(query, " \t");
      if (tl == 0)
        {
          break;
        }

      if (tl > 1 && query[0] == '!')
        {
          neg = true;
          query++;
          tl--;
        }

      if (tl > 1 && query[0] == '\'')
        {
          mode = M_EXACT;
          query++;
          tl--;
        }
      else if (tl > 1 && query[0] == '^')
        {
          mode = M_PREFIX;
          query++;
          tl--;
        }
      else if (tl > 1 && query[tl - 1] == '$')
        {
          mode = M_SUFFIX;
          tl--;
        }
      else if (neg)
        {
          mode = M_EXACT;
        }

      s = term_score(query, tl, neg ? M_EXACT : mode, line, ll, neg ? NULL : mark, marksz);
      if (neg ? s > 0 : s == 0)
        {
          return 0;
        }

      total += neg ? 0 : s;
      any = any || !neg;
      query += strcspn(query, " \t");
    }

  total -= (int)(ll / 16);                            /* shorter lines first */
  return total < 1 || !any ? 1 : total;
}
