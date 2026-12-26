#ifndef BOOTSTRAP_H
#define BOOTSTRAP_H

#include "runtimes/il2cpp.h"
#include "runtimes/mono.h"
#include "util/util.h"

void *init_mono(const char *root_domain_name, const char *runtime_version);
int init_il2cpp(const char *domain_name);
void il2cpp_doorstop_bootstrap(void);

/*
 * Ask the PortableLethe start page which launch mode to use.
 * Returns 1 when CoreCLR/BepInEx should be bootstrapped, 0 for vanilla.
 * ABORT exits the process here (the page was closed / Esc).
 *
 * Split out of init_il2cpp because the obfuscated-export gate calls the real
 * il2cpp_init itself and must make the same decision before doing so.
 */
int portablelethe_choose_launch_mode(void);
void *hook_mono_image_open_from_data_with_name(void *data,
                                               unsigned long data_len,
                                               int need_copy,
                                               MonoImageOpenStatus *status,
                                               int refonly, const char *name);
void hook_mono_jit_parse_options(int argc, char **argv);
void hook_mono_debug_init(MonoDebugFormat format);

#endif