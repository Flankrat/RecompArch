// SPDX-License-Identifier: MIT (cores/xbox/LICENSE)
/* The kernel seam's checks and the twin test (kernel_twin.c); 0 when all is well */
int kernel_twin_check(void);
/* A stand-in for a function of a game, for the shutdown list; NULL for every other address */
void (*kernel_twin_function(uint32_t xbox_va))(void);
