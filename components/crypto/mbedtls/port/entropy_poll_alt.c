#include "common.h"
#include "system_soc.h"

#include "hal_sec_trng.h"
#include "hal_mtimer.h"

#include <limits.h>

#if defined(MBEDTLS_ENTROPY_C)

#include "mbedtls/entropy.h"

/* Read len bytes from the TRNG; on a TRNG failure report no output, so the
 * entropy collector fails instead of accepting non-random bytes. */
static int trng_entropy_poll(unsigned char *output, size_t len, size_t *olen)
{
    uintptr_t flag;
    int ret;

    *olen = 0;
    if (len > INT_MAX)
        len = INT_MAX;

    flag = __irq_save();
    ret = hal_rand_stream(output, (int)len);
    __irq_restore(flag);

    if (ret != 0)
        return MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;

    *olen = len;
    return 0;
}

#if defined(MBEDTLS_ENTROPY_HARDWARE_ALT)
int mbedtls_hardware_poll( void *data,
                           unsigned char *output, size_t len, size_t *olen )
{
    (void)data;
    return trng_entropy_poll(output, len, olen);
}
#endif

// Platform entropy source (used when MBEDTLS_ENTROPY_HARDWARE_ALT is not defined)
int mbedtls_platform_entropy_poll(void *data, unsigned char *output, 
                                  size_t len, size_t *olen)
{
    (void)data;
    return trng_entropy_poll(output, len, olen);
}

// Hardclock-based entropy source (weak entropy, use with caution)
// Weak definition - can be overridden by other implementations (e.g., crypto_mbedtls.c)
__attribute__((weak))
int mbedtls_hardclock_poll(void *data, unsigned char *output,
                           size_t len, size_t *olen)
{
    (void)data;
    
    // Mix hardware timer with existing entropy
    // This provides weak entropy and should not be sole entropy source
    uint64_t timer = mtimer_get_time_us();  // Get microsecond timer
    
    for (size_t i = 0; i < len; i++) {
        // Mix timer value (rotated by byte position) with output
        output[i] ^= (unsigned char)((timer >> ((i % 8) * 8)) & 0xFF);
        timer = (timer * 1103515245 + 12345);  // Simple LCG for variation
    }
    
    *olen = len;
    return 0;
}

#endif /* MBEDTLS_ENTROPY_C */
