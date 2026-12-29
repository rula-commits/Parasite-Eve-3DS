// Self-test only: PsyZ's own picture decoder under other names, to compare with.
#define MDEC_reset ref_MDEC_reset
#define MDEC_in ref_MDEC_in
#define MDEC_out ref_MDEC_out
#define MDEC_in_sync ref_MDEC_in_sync
#define MDEC_out_sync ref_MDEC_out_sync
#define MDEC_status ref_MDEC_status
#define DecDCTvlc ref_DecDCTvlc
#include "psyz/libpress.c"
