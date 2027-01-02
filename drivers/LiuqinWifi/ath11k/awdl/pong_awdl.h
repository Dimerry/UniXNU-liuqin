/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* What ath11k-awdl.patch adds to ath11k for AWDL, Apple's peer-to-peer link behind AirDrop. The protocol is Ath12kWifi's
 * (src/nw_awdl_bridge.c); its hooks into ath12k (tools/patches/ath12k-awdl-*.patch) are the model for these. */
#ifndef PONG_AWDL_H
#define PONG_AWDL_H
#include "nw_awdl_bridge.h"
#include "nw_p2p_awdl.h"

struct ath11k;
struct ath11k_base;
struct napi_struct;

/* dp_rx.c */
int pong_awdl_process_rxdma(struct ath11k_base *ab, int mac_id, struct napi_struct *napi, int budget);
int pong_awdl_rx_filter(struct ath11k *ar, int mode);
extern bool pong_rx_unasked;	/* the firmware has not been told yet what the receive rings are to get */
/* mac.c */
void pong_awdl_halt(struct ath11k *ar);
#endif
