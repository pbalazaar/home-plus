/* A film's or a series' name, as LG's cards and the catalogues write it. */
#ifndef HOMEPLUS_SVC_TITLES_H
#define HOMEPLUS_SVC_TITLES_H

/* The name to look for: without its year ("Dune (2021)", which goes to *year, else 0), its season or its part
 * ("Dark: Staffel 2", "It - Part 2"). The caller frees it. */
char *title_clean(const char *input, int *year);

/* What two spellings have in common: small letters and digits, "+" as "plus" ("Disney+" is "Disney Plus", "RaiPlay"
 * is "Rai Play"). The caller frees it. */
char *title_letters(const char *s);

int is_imdb_id(const char *s); /* "tt" and digits */

#endif /* HOMEPLUS_SVC_TITLES_H */
