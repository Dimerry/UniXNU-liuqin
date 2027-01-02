/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* AWDL's side of mac.c: staying on its channels, a monitor of its own, and sending in time. */

/* Fills in a stay on one of AWDL's channels: frames of other networks come in, and ours may leave. Gives how long the radio stays. */
static u32 pong_awdl_stay(struct scan_req_params *arg, u32 duration, u32 longest)
{
	const u32 stay = min_t(u32, max_t(u32, duration, 16), longest);
	const int variant = nw_awdl_rxcfg_roc_flags();

	arg->scan_f_promisc_mode = !(variant & 1);
	arg->scan_f_passive = !(variant & 2);
	nw_awdl_mon_dbg(30, 0x10 | variant);
	arg->scan_f_offchan_mgmt_tx = 1;
	arg->scan_f_offchan_data_tx = 1;
	arg->dwell_time_active = stay;
	arg->dwell_time_active_2g = stay;
	arg->dwell_time_passive = stay;
	arg->max_scan_time = min_t(u32, stay + 16, longest);
	arg->adaptive_dwell_time_mode = SCAN_DWELL_MODE_STATIC;	/* the whole time, also where nothing is heard */
	return stay;
}

/* The firmware hands over the frames of other networks, beyond a stay as above, only while a monitor is up. mac80211 knows nothing of
 * this one, and ath11k's own monitor is left alone: its functions see it only while the lock is held. While it is up the station receives
 * nothing of its own. */
static int pong_awdl_vdev = -1;
static u32 pong_awdl_vdev_freq;

static void pong_awdl_monitor_lend(struct ath11k *ar, bool lend)
{
	if (lend) {
		ar->monitor_vdev_id = pong_awdl_vdev;
		if (pong_awdl_vdev >= 0)
			set_bit(ATH11K_FLAG_MONITOR_VDEV_CREATED, &ar->monitor_flags);
	} else {
		pong_awdl_vdev = test_bit(ATH11K_FLAG_MONITOR_VDEV_CREATED, &ar->monitor_flags) ? ar->monitor_vdev_id : -1;
		ar->monitor_vdev_id = -1;
		clear_bit(ATH11K_FLAG_MONITOR_VDEV_CREATED, &ar->monitor_flags);
	}
}

static void pong_awdl_monitor_stop(struct ath11k *ar)
{
	if (ar->monitor_vdev_id >= 0 && pong_awdl_vdev_freq)
		ath11k_mac_monitor_vdev_stop(ar);
	pong_awdl_vdev_freq = 0;
}

static int pong_awdl_monitor_start(struct ath11k *ar, u32 alone)
{
	struct cfg80211_chan_def own = {}, *use = NULL;
	int ret;

	ieee80211_iter_chan_contexts_atomic(ar->hw, ath11k_mac_get_any_chandef_iter, &use);
	if (!use) {
		own.chan = alone ? ieee80211_get_channel(ar->hw->wiphy, alone) : NULL;
		if (!own.chan || (own.chan->flags & IEEE80211_CHAN_DISABLED))
			return alone ? -EINVAL : -ENOLINK;
		own.width = NL80211_CHAN_WIDTH_20;
		own.center_freq1 = own.chan->center_freq;
		use = &own;
	}
	if (pong_awdl_vdev_freq == use->chan->center_freq)
		return 0;
	pong_awdl_monitor_stop(ar);
	ret = ath11k_mac_monitor_vdev_create(ar);
	if (!ret)
		ret = ath11k_mac_monitor_vdev_start(ar, ar->monitor_vdev_id, use);
	if (!ret)
		pong_awdl_vdev_freq = use->chan->center_freq;
	return ret;
}

/* The bridge's modes: below 16 a selection for the receive rings; 16 no monitor, 17 and 19 one on the station's channel, 18 one that does
 * not run yet, 20 one that stops; 0x10000 and a frequency: one there if the station has no channel. */
static int pong_awdl_set(void *context, int mode)
{
	struct ath11k *ar = context;
	int ret = 0;

	if (mode < 16)
		return pong_awdl_rx_filter(ar, mode);
	wiphy_lock(ar->hw->wiphy);
	mutex_lock(&ar->conf_mutex);
	if (test_bit(ATH11K_FLAG_MONITOR_VDEV_CREATED, &ar->monitor_flags)) {
		ret = -EBUSY;
		goto unlock;
	}
	pong_awdl_monitor_lend(ar, true);
	if (mode == 18)
		ret = ath11k_mac_monitor_vdev_create(ar);
	else if (mode == 17 || mode == 19 || mode >= 0x10000)
		ret = pong_awdl_monitor_start(ar, mode >= 0x10000 ? mode & 0xffff : 0);
	else if (mode == 16 || mode == 20)
		pong_awdl_monitor_stop(ar);
	else
		ret = -EINVAL;
	if (mode == 16 || ret) {
		pong_awdl_monitor_stop(ar);
		ath11k_mac_monitor_vdev_delete(ar);
	}
	pong_awdl_monitor_lend(ar, false);
unlock:
	mutex_unlock(&ar->conf_mutex);
	wiphy_unlock(ar->hw->wiphy);
	return ret;
}

/* ath11k sends management frames from a work item. The bridge has the radio on a channel for some ten milliseconds and waits for the
 * wiphy's work after it handed over a frame, so AWDL's go from there. */
static void pong_awdl_send(struct wiphy *wiphy, struct wiphy_work *work)
{
	struct ath11k *ar = wiphy_to_ieee80211_hw(wiphy)->priv;

	ath11k_mgmt_over_wmi_tx_work(&ar->wmi_mgmt_tx_work);
}

static struct wiphy_work pong_awdl_send_work;

/* The firmware starts anew, and its interfaces are gone. */
void pong_awdl_halt(struct ath11k *ar)
{
	pong_awdl_vdev = -1;
	pong_awdl_vdev_freq = 0;
	pong_rx_unasked = true;
}

static void pong_awdl_register(struct ath11k *ar)
{
	const unsigned long *services = ar->ab->wmi_ab.svc_map;

	pong_awdl_halt(ar);
	wiphy_work_init(&pong_awdl_send_work, pong_awdl_send);
	nw_awdl_bridge_register_rx_filter(pong_awdl_set, ar);
	ath11k_info(ar->ab, "AWDL: the firmware sends data off the channel: %d, by priority: %d\n",
		    !!test_bit(WMI_TLV_SERVICE_OFFCHAN_TX_WMI, services), !!test_bit(WMI_TLV_SERVICE_OFFCHAN_DATA_TID_SUPPORT, services));
}

static void pong_awdl_unregister(struct ath11k *ar)
{
	nw_awdl_bridge_register_rx_filter(NULL, NULL);
	wiphy_lock(ar->hw->wiphy);
	wiphy_work_cancel(ar->hw->wiphy, &pong_awdl_send_work);
	wiphy_unlock(ar->hw->wiphy);
}
