// Streaming log-mel frontend matching the training features exactly.
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

bool pww_frontend_init(void);
void pww_frontend_reset(void);
void pww_frontend_save_start(void);
void pww_frontend_push(const float *x, int n,
                       void (*emit)(const float *mel, void *user),
                       void *user);

#ifdef __cplusplus
}
#endif
