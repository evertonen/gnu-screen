#ifndef SCREEN_SEARCH_H
#define SCREEN_SEARCH_H

#include <stdbool.h>

void  Search (int);
void  ISearch (int);

/* global variables */

extern bool search_ic;
#ifdef ENABLE_REGEX_SEARCH
extern bool search_regex;
#endif

#endif /* SCREEN_SEARCH_H */
