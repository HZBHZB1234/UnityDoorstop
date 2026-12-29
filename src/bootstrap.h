#ifndef BOOTSTRAP_H
#define BOOTSTRAP_H

#include "runtimes/il2cpp.h"
#include "runtimes/mono.h"
#include "util/util.h"

void *init_mono(const char *root_domain_name, const char *runtime_version);
int init_il2cpp(const char *domain_name);
void il2cpp_doorstop_bootstrap(void);

#if defined(_WIN32)
void portablelethe_init_ready_event(void);
/* Claim once before calling the real init. Nested and repeat calls still run
 * the original function, but only the owner can choose a mode and signal. */
bool_t portablelethe_claim_il2cpp_init(void);
int portablelethe_finish_il2cpp(int result, bool_t owner, bool_t (*prepare)(void));
#endif

void *hook_mono_image_open_from_data_with_name(void *data,
                                               unsigned long data_len,
                                               int need_copy,
                                               MonoImageOpenStatus *status,
                                               int refonly, const char *name);
void hook_mono_jit_parse_options(int argc, char **argv);
void hook_mono_debug_init(MonoDebugFormat format);

#endif
