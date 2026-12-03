#pragma once
#include "log.h"

const char *caller_of(void *ret);
/* Points one import of `mod` at `repl`; the first original address found goes to *orig. */
BOOL hook_iat(HMODULE mod, const char *dll, const char *fn, void *repl, void **orig);

/* Installs our hooks in a module of the game (the projector, QuickTime, Xtras). */
void hooks_install(HMODULE mod, const char *name);

/* Each returns the number of imports hooked in the module. */
int audio_install(HMODULE mod);
int present_install(HMODULE mod);
void present_config(const char *ini);
