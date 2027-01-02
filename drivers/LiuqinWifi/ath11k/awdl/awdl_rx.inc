/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* AWDL's frames on the receive side; part of dp_rx.c.
 *
 * Its peers belong to no network: their frames carry a BSSID of their own (00:25:00:ff:94:73), and the chip hands frames of a foreign
 * BSSID only to the monitor's destination ring. This chip has no second receive engine for a monitor, so that ring is the one its receive
 * errors go to, which the driver empties without a look. While AWDL is on, pong_awdl_process_rxdma() empties it instead and looks. */

static int ath11k_dp_rx_process_msdu(struct ath11k *ar, struct sk_buff *msdu, struct sk_buff_head *msdu_list,
				     struct ieee80211_rx_status *rx_status);
static void ath11k_dp_rx_deliver_msdu(struct ath11k *ar, struct napi_struct *napi, struct sk_buff *msdu,
				      struct ieee80211_rx_status *status);
static int ath11k_dp_rx_link_desc_return(struct ath11k_base *ab, u32 *link_desc, enum hal_wbm_rel_bm_act action);
static void ath11k_hal_rx_msdu_list_get(struct ath11k *ar, void *msdu_link_desc, struct hal_rx_msdu_list *msdu_list, u16 *num_msdus);

#define PONG_AWDL_MSDU_BUFFERS 8
#define PONG_AWDL_MOST_BYTES 4096
#define PONG_AWDL_DEFAULT_RSSI (-55)

enum pong_awdl_verdict {
	PONG_AWDL_TAKEN,	/* AWDL's */
	PONG_AWDL_OTHER,	/* whole, but not AWDL's */
	PONG_AWDL_BROKEN,
};

static u32 pong_awdl_freq(struct ath11k *ar, struct hal_rx_desc *desc)
{
	u32 freq = ath11k_dp_rx_h_msdu_start_freq(ar->ab, desc) >> 16;

	if (freq < 2412 || freq > 5885)
		freq = READ_ONCE(ar->scan.roc_freq);
	return freq;
}

static s8 pong_awdl_rssi(struct ath11k_base *ab, struct hal_rx_desc *desc)
{
	s32 rssi = (s8)FIELD_GET(RX_MSDU_START_INFO3_USER_RSSI, __le32_to_cpu(desc->u.wcn6855.msdu_start.info3));

	if (!test_bit(WMI_TLV_SERVICE_HW_DB2DBM_CONVERSION_SUPPORT, ab->wmi_ab.svc_map))
		rssi += ATH11K_DEFAULT_NOISE_FLOOR;
	return rssi > ATH11K_DEFAULT_NOISE_FLOOR && rssi <= -10 ? rssi : PONG_AWDL_DEFAULT_RSSI;
}

/* An 802.11 frame. True: AWDL took it. */
static bool pong_awdl_take(const u8 *frame, u32 len, u32 freq, s8 rssi)
{
	if (nw_awdl_is_action_frame(frame, len)) {
		nw_awdl_mon_dbg(12, 1);
		return nw_awdl_mgmt_rx_hook(frame, len, freq, rssi, ktime_get_ns() / 1000ULL);
	}
	if (nw_awdl_is_data_frame(frame, len)) {
		nw_awdl_mon_dbg(13, 1);
		return nw_awdl_data_rx_hook(frame, len, freq, rssi);
	}
	return false;
}

/* The chip may have made an Ethernet frame of a data frame: two addresses, a length, and AWDL's LLC/SNAP header, which it does not know.
 * Puts an 802.11 header there again, 10 bytes longer. The first descriptor of the MPDU has the fields. */
static u8 *pong_awdl_from_ethernet(u8 *eth, u32 len, const struct rx_mpdu_start_wcn6855 *mpdu, bool first)
{
	static const u8 snap[] = { 0xaa, 0xaa, 0x03, 0x00, 0x17, 0xf2, 0x08, 0x00 };
	static const u8 bssid[ETH_ALEN] = { 0x00, 0x25, 0x00, 0xff, 0x94, 0x73 };
	struct ieee80211_hdr_3addr hdr = {};

	if (len < ETH_HLEN + sizeof(snap) || memcmp(eth + ETH_HLEN, snap, sizeof(snap)) || !ether_addr_equal(mpdu->addr3, bssid))
		return NULL;
	hdr.frame_control = cpu_to_le16(IEEE80211_FTYPE_DATA);
	/* A repeated frame may have several parts, and all but the first look like repetitions of it. */
	if (first)
		hdr.frame_control |= mpdu->frame_ctrl & cpu_to_le16(IEEE80211_FCTL_RETRY);
	hdr.duration_id = mpdu->duration;
	hdr.seq_ctrl = mpdu->seq_ctrl;
	ether_addr_copy(hdr.addr1, eth);
	ether_addr_copy(hdr.addr2, eth + ETH_ALEN);
	ether_addr_copy(hdr.addr3, bssid);
	eth -= sizeof(hdr) - ETH_HLEN;
	memcpy(eth, &hdr, sizeof(hdr));
	return eth;
}

/* One MSDU as the chip leaves it: in one buffer or several, each with a descriptor in front. */
static enum pong_awdl_verdict pong_awdl_rx_msdu(struct ath11k *ar, struct sk_buff *const *bufs, unsigned int count, struct hal_rx_desc *mpdu,
						bool in_front)
{
	struct ath11k_base *ab = ar->ab;
	const u32 desc_sz = ab->hw_params.hal_desc_sz;
	struct hal_rx_desc *first = (struct hal_rx_desc *)bufs[0]->data;
	struct hal_rx_desc *last = (struct hal_rx_desc *)bufs[count - 1]->data;
	const u32 err = ath11k_dp_rx_h_attn_mpdu_err(ath11k_dp_rx_get_attention(ab, last));
	const u8 decap = ath11k_dp_rx_h_msdu_start_decap_type(ab, first);
	u32 len = ath11k_dp_rx_h_msdu_start_msdu_len(ab, first);
	u32 offset = desc_sz + ath11k_dp_rx_h_msdu_end_l3pad(ab, last);
	u8 *joined = NULL, *frame = bufs[0]->data + offset;
	bool taken = false;

	nw_awdl_mon_dbg(25, decap);
	nw_awdl_mon_dbg(27, err);
	if (err & DP_RX_MPDU_ERR_FCS)
		return PONG_AWDL_BROKEN;
	if (count > 1) {
		const u32 room = sizeof(struct ieee80211_hdr_3addr) - ETH_HLEN;
		u32 done = 0;
		unsigned int i;

		if (len > PONG_AWDL_MOST_BYTES - room)
			return PONG_AWDL_OTHER;
		joined = kmalloc(PONG_AWDL_MOST_BYTES, GFP_ATOMIC);
		if (!joined)
			return PONG_AWDL_OTHER;
		frame = joined + room;
		for (i = 0; i < count && done < len; i++, offset = desc_sz) {
			const u32 part = min_t(u32, len - done, DP_RX_BUFFER_SIZE - offset);

			memcpy(frame + done, bufs[i]->data + offset, part);
			done += part;
		}
		if (done < len)
			goto broken;
	} else if (offset + len > DP_RX_BUFFER_SIZE) {
		goto broken;
	}

	switch (decap) {
	case DP_RX_DECAP_TYPE_RAW:
		if (len <= FCS_LEN)
			goto broken;
		len -= FCS_LEN;
		break;
	case DP_RX_DECAP_TYPE_NATIVE_WIFI:
		break;
	default:
		/* Only data becomes Ethernet; an action frame is one whatever the descriptor says. */
		if (nw_awdl_is_action_frame(frame, len))
			break;
		frame = pong_awdl_from_ethernet(frame, len, &mpdu->u.wcn6855.mpdu_start, in_front);
		len += sizeof(struct ieee80211_hdr_3addr) - ETH_HLEN;
	}
	if (frame) {
		nw_awdl_mon_dbg(28, len >= 2 ? frame[0] | frame[1] << 8 : 0);
		taken = pong_awdl_take(frame, len, pong_awdl_freq(ar, first), pong_awdl_rssi(ab, first));
	}
	kfree(joined);
	if (taken)
		return PONG_AWDL_TAKEN;
	/* A frame that got its header back is not what it was. */
	return frame && decap != DP_RX_DECAP_TYPE_RAW && decap != DP_RX_DECAP_TYPE_NATIVE_WIFI ? PONG_AWDL_BROKEN : PONG_AWDL_OTHER;

broken:
	kfree(joined);
	return PONG_AWDL_BROKEN;
}

/* The same MPDU twice within a quarter of a second. The hardware's reorder queue, which knows, never saw these. */
static bool pong_awdl_seen(u16 peer_id, u8 tid, u16 seq)
{
	static struct { u64 when; u16 peer_id, seq; u8 tid; } last[64];
	static u32 next;
	const u64 now = ktime_get_ns();
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(last); i++)
		if (last[i].when && last[i].peer_id == peer_id && last[i].tid == tid && last[i].seq == seq && now - last[i].when < 250000000ULL)
			return true;
	i = next++ % ARRAY_SIZE(last);
	last[i].when = now;
	last[i].peer_id = peer_id;
	last[i].tid = tid;
	last[i].seq = seq;
	return false;
}

/* With AWDL's selection on its rings the chip may give this station's own frames to the monitor's ring too. They go on as if they had come
 * the usual way, but for the hardware's reordering and its check of the packet number. */
static void pong_awdl_reinject(struct ath11k *ar, struct napi_struct *napi, struct sk_buff_head *mpdu)
{
	struct ath11k_base *ab = ar->ab;
	struct hal_rx_desc *desc = (struct hal_rx_desc *)skb_peek(mpdu)->data;
	const u16 peer_id = ath11k_dp_rx_h_mpdu_start_peer_id(ab, desc);
	const u16 seq = ath11k_dp_rx_h_mpdu_start_seq_no(ab, desc);
	const u8 tid = ath11k_dp_rx_h_mpdu_start_tid(ab, desc);
	const u8 decap = ath11k_dp_rx_h_msdu_start_decap_type(ab, desc);
	const struct rx_mpdu_start_wcn6855 *mpdu_start = &desc->u.wcn6855.mpdu_start;
	const u8 *to = is_multicast_ether_addr(mpdu_start->addr1) ? NULL : mpdu_start->addr1;
	struct sk_buff *msdu = skb_peek_tail(mpdu);

	/* From this station's access point to this station (or to all), and without a fault, such as one in its encryption. */
	if (!ieee80211_is_data(mpdu_start->frame_ctrl) || !ieee80211_find_sta_by_ifaddr(ar->hw, mpdu_start->addr2, to) ||
	    ath11k_dp_rx_h_attn_mpdu_err(ath11k_dp_rx_get_attention(ab, (struct hal_rx_desc *)msdu->data)))
		return;
	if (decap == DP_RX_DECAP_TYPE_RAW) {
		nw_awdl_mon_dbg(34, 1);
		return;
	}
	nw_awdl_mon_dbg(35, 1);
	if (!nw_awdl_rxcfg_reinject())
		return;
	if (!ath11k_dp_rx_h_attn_is_mcbc(ab, desc) && pong_awdl_seen(peer_id, tid, seq)) {
		nw_awdl_mon_dbg(33, 1);
		return;
	}
	while ((msdu = __skb_dequeue(mpdu))) {
		struct ath11k_skb_rxcb *rxcb = ATH11K_SKB_RXCB(msdu);
		struct ieee80211_rx_status status = {};

		desc = (struct hal_rx_desc *)msdu->data;
		rxcb->is_first_msdu = ath11k_dp_rx_h_msdu_end_first_msdu(ab, desc);
		rxcb->is_last_msdu = ath11k_dp_rx_h_msdu_end_last_msdu(ab, desc);
		rxcb->is_frag = 0;
		rxcb->peer_id = peer_id;
		rxcb->seq_no = seq;
		rxcb->tid = tid;
		if (ath11k_dp_rx_process_msdu(ar, msdu, mpdu, &status)) {
			nw_awdl_mon_dbg(33, 1);
			dev_kfree_skb_any(msdu);
			return;
		}
		nw_awdl_mon_dbg(32, 1);
		ath11k_dp_rx_deliver_msdu(ar, napi, msdu, &status);
	}
}

/* Frees what is left in the list. sound: the chip found no fault. */
static void pong_awdl_rx_mpdu(struct ath11k *ar, struct napi_struct *napi, struct sk_buff_head *mpdu, bool sound)
{
	struct hal_rx_desc *desc = (struct hal_rx_desc *)skb_peek(mpdu)->data;
	struct sk_buff *bufs[PONG_AWDL_MSDU_BUFFERS], *skb;
	enum pong_awdl_verdict verdict = PONG_AWDL_BROKEN;
	unsigned int count = 0;
	bool first = true;

	nw_awdl_mon_stat_hook(0, 1);
	skb_queue_walk(mpdu, skb) {
		enum pong_awdl_verdict found;

		if (count == ARRAY_SIZE(bufs))
			break;
		bufs[count++] = skb;
		if (ATH11K_SKB_RXCB(skb)->is_continuation)
			continue;
		found = pong_awdl_rx_msdu(ar, bufs, count, desc, first);
		/* The first MSDU says whose the MPDU is. */
		if (first)
			verdict = found;
		if (verdict != PONG_AWDL_TAKEN)
			break;
		first = false;
		count = 0;
	}
	if (verdict == PONG_AWDL_BROKEN) {
		nw_awdl_mon_dbg(15, 1);
	} else if (verdict == PONG_AWDL_OTHER) {
		nw_awdl_mon_dbg(14, 1);
		if (sound)
			pong_awdl_reinject(ar, napi, mpdu);
	}
	__skb_queue_purge(mpdu);
}

/* Moves the buffers of one MPDU off the ring: what its entry points to is a chain of descriptors with six buffers each. */
static int pong_awdl_pop(struct ath11k *ar, struct dp_rxdma_ring *rx_ring, void *entry, struct sk_buff_head *mpdu)
{
	struct ath11k_base *ab = ar->ab;
	struct dp_link_desc_bank *banks = ab->dp.link_desc_banks;
	struct ath11k_buffer_addr link = ((struct hal_reo_entrance_ring *)entry)->buf_addr_info;
	int msdus = FIELD_GET(RX_MPDU_DESC_INFO0_MSDU_COUNT, ((struct hal_reo_entrance_ring *)entry)->rx_mpdu_info.info0);
	int taken = 0, links = 0;

	do {
		struct hal_rx_msdu_list list = {};
		struct ath11k_buffer_addr next;
		struct hal_rx_msdu_link *desc;
		dma_addr_t paddr;
		u32 bank;
		u16 num, i;

		ath11k_hal_rx_reo_ent_paddr_get(ab, &link, &paddr, &bank);
		if (!paddr || bank >= DP_LINK_DESC_BANKS_MAX || !banks[bank].vaddr)
			break;
		desc = banks[bank].vaddr + (paddr - banks[bank].paddr);
		next = desc->buf_addr_info;
		if (FIELD_GET(BUFFER_ADDR_INFO0_ADDR, desc->msdu_link[0].buf_addr_info.info0))
			ath11k_hal_rx_msdu_list_get(ar, desc, &list, &num);
		else
			num = 0;
		for (i = 0; i < num; i++) {
			const int buf_id = FIELD_GET(DP_RXDMA_BUF_COOKIE_BUF_ID, list.sw_cookie[i]);
			struct ath11k_skb_rxcb *rxcb;
			struct sk_buff *skb;

			spin_lock_bh(&rx_ring->idr_lock);
			skb = idr_find(&rx_ring->bufs_idr, buf_id);
			if (skb)
				idr_remove(&rx_ring->bufs_idr, buf_id);
			spin_unlock_bh(&rx_ring->idr_lock);
			if (!skb) {
				nw_awdl_mon_dbg(4, 1);
				continue;
			}
			rxcb = ATH11K_SKB_RXCB(skb);
			dma_unmap_single(ab->dev, rxcb->paddr, skb->len + skb_tailroom(skb), DMA_FROM_DEVICE);
			memset(rxcb, 0, sizeof(*rxcb));
			rxcb->is_continuation = !!(list.msdu_info[i].msdu_flags & RX_MSDU_DESC_INFO0_MSDU_CONTINUATION);
			msdus -= !rxcb->is_continuation;
			__skb_queue_tail(mpdu, skb);
			taken++;
		}
		if (!num)
			nw_awdl_mon_dbg(3, 1);
		ath11k_dp_rx_link_desc_return(ab, (u32 *)&link, HAL_WBM_REL_BM_ACT_PUT_IN_IDLE);
		link = next;
	} while (msdus > 0 && ++links < 16);
	return taken;
}

int pong_awdl_process_rxdma(struct ath11k_base *ab, int mac_id, struct napi_struct *napi, int budget)
{
	struct ath11k *ar = ab->pdevs[ath11k_hw_mac_id_to_pdev_id(&ab->hw_params, mac_id)].ar;
	struct dp_srng *ring = &ar->dp.rxdma_err_dst_ring[ath11k_hw_mac_id_to_srng_id(&ab->hw_params, mac_id)];
	struct hal_srng *srng = &ab->hal.srng_list[ring->ring_id];
	struct dp_rxdma_ring *rx_ring = &ar->dp.rx_refill_buf_ring;
	int done, taken = 0;

	for (done = 0; done < budget; done++) {
		struct hal_reo_entrance_ring *entry;
		struct sk_buff_head mpdu;
		bool sound = false, whole = true;

		__skb_queue_head_init(&mpdu);
		/* The frame goes up without the ring's lock: AWDL answers, and mac80211 may, from here. */
		spin_lock_bh(&srng->lock);
		ath11k_hal_srng_access_begin(ab, srng);
		entry = (struct hal_reo_entrance_ring *)ath11k_hal_srng_dst_get_next_entry(ab, srng);
		if (entry) {
			const u32 reason = FIELD_GET(HAL_REO_ENTR_RING_INFO1_RXDMA_PUSH_REASON, entry->info1);
			const u32 code = FIELD_GET(HAL_REO_ENTR_RING_INFO1_RXDMA_ERROR_CODE, entry->info1);

			nw_awdl_mon_dbg(0, 1);
			nw_awdl_mon_dbg(26, reason);
			nw_awdl_mon_dbg(22, code);
			sound = reason == HAL_REO_DEST_RING_PUSH_REASON_ROUTING_INSTRUCTION;
			if (!sound) {
				ab->soc_stats.rxdma_error[min_t(u32, code, HAL_REO_ENTR_RING_RXDMA_ECODE_MAX - 1)]++;
				whole = code != HAL_REO_ENTR_RING_RXDMA_ECODE_FLUSH_REQUEST_ERR &&
					code != HAL_REO_ENTR_RING_RXDMA_ECODE_MPDU_LEN_ERR &&
					code != HAL_REO_ENTR_RING_RXDMA_ECODE_OVERFLOW_ERR &&
					code != HAL_REO_ENTR_RING_RXDMA_ECODE_FCS_ERR;
			}
			taken += pong_awdl_pop(ar, rx_ring, entry, &mpdu);
		}
		ath11k_hal_srng_access_end(ab, srng);
		spin_unlock_bh(&srng->lock);
		if (!entry)
			break;
		if (!whole || skb_queue_empty(&mpdu)) {
			nw_awdl_mon_dbg(7, 1);
			__skb_queue_purge(&mpdu);
			continue;
		}
		nw_awdl_mon_dbg(11, 1);
		rcu_read_lock();
		pong_awdl_rx_mpdu(ar, napi, &mpdu, sound);
		rcu_read_unlock();
	}
	if (taken)
		/* A buffer's cookie names the radio it belongs to, and this chip has two receive paths but one radio: with the path's number
		 * the next frame in that buffer is looked up at a radio that does not exist. */
		ath11k_dp_rxbufs_replenish(ab, ar->dp.mac_id, rx_ring, taken, ab->hw_params.hal_params->rx_buf_rbm);
	return done;
}

/* What the chip's receive rings are to be given. Mode 0: the station's own frames, as without AWDL. 1: action frames of any network too.
 * 2: and data frames of others. Mode 0 is that of Qualcomm's driver for this chip (dp_rxdma_ring_sel_cfg_li), which sends it at the start.
 * ath11k never sends one for the buffer ring, so the firmware's own held until AWDL was on for the first time. On some networks the
 * firmware then keeps the frames to everybody to itself (issue 39), so mac.c now sends mode 0 once after each start of the firmware:
 * whether that is the reason has not been shown yet. */
bool pong_rx_unasked = true;

int pong_awdl_rx_filter(struct ath11k *ar, int mode)
{
	static bool changed;
	struct ath11k_base *ab = ar->ab;
	const int variant = nw_awdl_rxcfg_variant();
	const u32 action = HTT_RX_FP_MGMT_PKT_FILTER_TLV_FLAGS1_ACTION | HTT_RX_FP_MGMT_PKT_FILTER_TLV_FLAGS1_ACTION_NOACK |
			   HTT_RX_MD_MGMT_PKT_FILTER_TLV_FLAGS1_ACTION | HTT_RX_MD_MGMT_PKT_FILTER_TLV_FLAGS1_ACTION_NOACK |
			   HTT_RX_MO_MGMT_PKT_FILTER_TLV_FLAGS1_ACTION | HTT_RX_MO_MGMT_PKT_FILTER_TLV_FLAGS1_ACTION_NOACK;
	const u32 others = HTT_RX_MO_DATA_PKT_FILTER_TLV_FLASG3_MCAST | HTT_RX_MO_DATA_PKT_FILTER_TLV_FLASG3_UCAST |
			   (nw_awdl_rxcfg_md_data() ? HTT_RX_MD_DATA_PKT_FILTER_TLV_FLASG3_MCAST |
						      HTT_RX_MD_DATA_PKT_FILTER_TLV_FLASG3_UCAST : 0);
	const struct htt_rx_ring_tlv_filter all = {
		.pkt_filter_flags0 = HTT_RX_MON_FP_MGMT_FILTER_FLAGS0 | HTT_RX_MON_MO_MGMT_FILTER_FLAGS0,
		.pkt_filter_flags1 = HTT_RX_MON_FP_MGMT_FILTER_FLAGS1 | HTT_RX_MON_MO_MGMT_FILTER_FLAGS1,
		.pkt_filter_flags2 = HTT_RX_MON_FP_CTRL_FILTER_FLASG2 | HTT_RX_MON_MO_CTRL_FILTER_FLASG2,
		.pkt_filter_flags3 = HTT_RX_MON_FP_CTRL_FILTER_FLASG3 | HTT_RX_MON_MO_CTRL_FILTER_FLASG3 |
				     HTT_RX_MON_FP_DATA_FILTER_FLASG3 | HTT_RX_MON_MO_DATA_FILTER_FLASG3,
	};
	struct htt_rx_ring_tlv_filter buffers = {
		.rx_filter = HTT_RX_FILTER_TLV_FLAGS_MPDU_START | HTT_RX_FILTER_TLV_FLAGS_MSDU_START | HTT_RX_FILTER_TLV_FLAGS_RX_PACKET |
			     HTT_RX_FILTER_TLV_FLAGS_MSDU_END | HTT_RX_FILTER_TLV_FLAGS_MPDU_END | HTT_RX_FILTER_TLV_FLAGS_PACKET_HEADER |
			     HTT_RX_FILTER_TLV_FLAGS_ATTENTION,
		.pkt_filter_flags2 = HTT_RX_FP_CTRL_PKT_FILTER_TLV_FLAGS2_BAR,
		.pkt_filter_flags3 = HTT_RX_FP_DATA_PKT_FILTER_TLV_FLASG3_MCAST | HTT_RX_FP_DATA_PKT_FILTER_TLV_FLASG3_UCAST,
	};
	struct htt_rx_ring_tlv_filter status = ath11k_mac_mon_status_filter_default;
	int i, ret;

	if (mode <= 0 && !changed && !pong_rx_unasked)
		return 0;
	if (mode > 0) {
		status = (struct htt_rx_ring_tlv_filter) {
			.rx_filter = HTT_RX_MON_FILTER_TLV_FLAGS_MON_STATUS_RING,
			.pkt_filter_flags1 = action,
			.pkt_filter_flags3 = mode > 1 ? others : 0,
		};
		buffers.pkt_filter_flags1 = action;
		if (mode > 1)
			buffers.pkt_filter_flags3 |= others;
		/* To try out on the tablet: 1 a monitor's parts of a frame, 2 a monitor's selection, 3 that on the status ring alone. */
		if (variant == 1 || variant == 2)
			buffers.rx_filter = HTT_RX_MON_FILTER_TLV_FLAGS_MON_BUF_RING;
		if (variant == 2) {
			const u32 parts = buffers.rx_filter;

			buffers = all;
			buffers.rx_filter = parts;
		}
		if (variant == 2 || variant == 3) {
			status = all;
			status.rx_filter = HTT_RX_MON_FILTER_TLV_FLAGS_MON_STATUS_RING;
		}
	}
	changed = true;			/* also if only some of it gets through */
	for (i = 0; i < ab->hw_params.num_rxdma_per_pdev; i++) {
		ret = ath11k_dp_tx_htt_rx_filter_setup(ab, ar->dp.rx_mac_buf_ring[i].ring_id, ar->dp.mac_id + i, HAL_RXDMA_BUF,
						       DP_RX_BUFFER_SIZE, &buffers);
		if (!ret)
			ret = ath11k_dp_tx_htt_rx_filter_setup(ab, ar->dp.rx_mon_status_refill_ring[i].refill_buf_ring.ring_id,
							       ar->dp.mac_id + i, HAL_RXDMA_MONITOR_STATUS, DP_RX_BUFFER_SIZE, &status);
		if (ret)
			return ret;
	}
	changed = mode > 0;
	pong_rx_unasked = false;
	return 0;
}
