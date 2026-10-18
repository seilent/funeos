#ifndef LDACDEC_H
#define LDACDEC_H

#include <ldacBT.h>

HANDLE_LDAC_BT ldacdec_ldacBT_get_handle(void);
void ldacdec_ldacBT_free_handle(HANDLE_LDAC_BT h);
int ldacdec_ldacBT_init_handle_decode(HANDLE_LDAC_BT h, int cm, int sf, int nshift, int dummy1, int dummy2);
int ldacdec_ldacBT_decode(HANDLE_LDAC_BT h, unsigned char *p_bs, unsigned char *p_pcm, LDACBT_SMPL_FMT_T fmt,
                          int bs_bytes, int *used_bytes, int *wrote_bytes);
int ldacdec_ldacBT_get_error_code(HANDLE_LDAC_BT h);

#endif
