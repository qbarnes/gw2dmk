#include "gwx.h"


/*
 * Extended low-level routines to interface with the Greaseweazle.
 *
 * These routines should return status only to the caller and not
 * give any textual warnings or errors.
 */

int
gw_setdrive(gw_devt gwfd, int drive, int densel)
{
	int cmd_ret = gw_select(gwfd, drive);

	if (cmd_ret != ACK_OKAY)
		return cmd_ret;

	cmd_ret = gw_set_pin(gwfd, 2, densel);

	if (cmd_ret != ACK_OKAY)
		return cmd_ret;

	return gw_motor(gwfd, drive, 1);
}


int
gw_unsetdrive(gw_devt gwfd, int drive)
{
	int cmd_ret = gw_motor(gwfd, drive, 0);

	if (cmd_ret != ACK_OKAY)
		return cmd_ret;

	return gw_deselect(gwfd);
}


// Get min/max bandwidth for previous source/sink command. Mbps (float).
int
gw_get_bandwidth(gw_devt gwfd, double *min_bw, double *max_bw)
{
	struct gw_bw_stats bw_stats;

	int cmd_ret = gw_get_info_bw_stats(gwfd, &bw_stats);

	if (cmd_ret == ACK_OKAY) {
		*min_bw = (8.0 * bw_stats.min_bw.bytes) / bw_stats.min_bw.usecs;
		*max_bw = (8.0 * bw_stats.max_bw.bytes) / bw_stats.max_bw.usecs;
	}

	return cmd_ret;
}


/*
 * Stream bytes from GW.
 *
 * On success, returns number of bytes read.
 * On failure, returns either the negative value of the GW error code
 * or -99 if an internal error occurred.
 *
 * Data returned via fbuf, must be free()d by caller when done.
 */

static ssize_t
read_stream(gw_devt gwfd, int cmd_ret, uint8_t **fbuf)
{
	if (cmd_ret != ACK_OKAY)
		return cmd_ret < 0 ? -99 : -cmd_ret;

	ssize_t fbuf_cnt = 0;
	size_t	fbuf_cap = 0;

	do {
		/*
		 * Do a blocking read of 1 byte, determine the number of
		 * bytes still waiting, and then we can read those extra
		 * waiting bytes without blocking.
		 *
		 * A 0 byte in the flux data at end of last read means
		 * we're done.  If not, loop around and get the rest.
		 */

		uint8_t	rbuf[1];
		ssize_t gwr = gw_read(gwfd, rbuf, sizeof(rbuf));

		if (gwr == -1) {
			fbuf_cnt = -1;
			goto flux_status;
		}

		ssize_t	nrd = gw_bytes_waiting(gwfd);

		if (nrd == -1) {
			fbuf_cnt = -1;
			goto flux_status;
		}

		/* +1 to make room for rbuf[0] byte added below.  Grow
		 * the buffer geometrically to avoid O(n^2) copying. */
		size_t	need = fbuf_cnt + 1 + nrd;

		if (need > fbuf_cap) {
			size_t new_cap = fbuf_cap ? fbuf_cap * 2 : 65536;

			while (new_cap < need)
				new_cap *= 2;

			uint8_t *fbuf_new = realloc(*fbuf, new_cap);

			if (!fbuf_new) {
				fbuf_cnt = -1;
				goto flux_status;
			}

			*fbuf = fbuf_new;
			fbuf_cap = new_cap;
		}

		(*fbuf)[fbuf_cnt++] = rbuf[0];

		if (nrd > 0) {
			gwr = gw_read(gwfd, *fbuf + fbuf_cnt, nrd);

			if (gwr == -1) {
				fbuf_cnt = -1;
				goto flux_status;
			}

			fbuf_cnt += nrd;
		}

	} while ((*fbuf)[fbuf_cnt-1] != 0);

flux_status:
	cmd_ret = gw_get_flux_status(gwfd);

	if (cmd_ret != ACK_OKAY)
		return cmd_ret < 0 ? -99 : -cmd_ret;

	return fbuf_cnt;
}


ssize_t
gw_read_stream(gw_devt gwfd, int revs, int ticks, uint8_t **fbuf)
{
	return read_stream(gwfd, gw_read_flux(gwfd, revs, ticks), fbuf);
}


/*
 * As gw_read_stream(), reading on for "linger" ticks past the last
 * index pulse.  Needs firmware for which gw_fw_has_index_linger().
 */

ssize_t
gw_read_stream_linger(gw_devt gwfd, int revs, int ticks, uint32_t linger,
		      uint8_t **fbuf)
{
	return read_stream(gwfd,
			   gw_read_flux_linger(gwfd, revs, ticks, linger),
			   fbuf);
}


static int
decode_stub(uint32_t ticks, void *data)
{
	return 0;
}


/*
 * Decode the byte stream from the Greaseweazle.  Use the callbacks
 * from gwds to process the index holes and data pulses.
 *
 * Returns the number of bytes consumed in the stream, or -1 on error.
 * If the returned value was less than fbuf_cnt, the full buffer wasn't
 * processed due to a multibyte sequence that couldn't be fully decoded.
 * Call again with existing undecoded bytes plus additional following
 * bytes.
 */

ssize_t
gw_decode_stream(const uint8_t *fbuf,
		 size_t fbuf_cnt,
		 struct gw_decode_stream_s *gwds)
{
	uint32_t	gw_ticks = gwds->ds_ticks;
	const uint8_t	*f = fbuf, *ff = fbuf;
	const uint8_t	*const fend = fbuf + fbuf_cnt;
	int		(*f_imark)(uint32_t ticks, void *data);
	int		(*f_space)(uint32_t ticks, void *data);
	int		(*f_pulse)(uint32_t ticks, void *data);

	f_imark = gwds->decoded_imark ? gwds->decoded_imark : decode_stub;
	f_space = gwds->decoded_space ? gwds->decoded_space : decode_stub;
	f_pulse = gwds->decoded_pulse ? gwds->decoded_pulse : decode_stub;

	while (f < fend) {
		uint8_t c = *f++;

		if (c == 0) {
			ff = f;
			goto done;
		} else if (c == 255) {
			if ((f + 4) < fend) {
				uint8_t  fop = *f++;
				uint32_t v   = gw_read_28(f);
				f += 4;

				switch (fop) {
				case FLUXOP_INDEX:
					ff = f;
					gwds->ds_status = (*f_imark)(
							gw_ticks + v,
							gwds->imark_data);
					break;

				case FLUXOP_SPACE:
					gw_ticks += v;
					ff = f;
					gwds->ds_status = (*f_space)(v,
							gwds->space_data);
					break;

				default:
					return -1;
				}
			} else {
				goto done;
			}
		} else if (c < 250) {
			gw_ticks += c;
			ff = f;
			gwds->ds_status = (*f_pulse)(gw_ticks -
						     gwds->ds_last_pulse,
						     gwds->pulse_data);
			gwds->ds_last_pulse = gw_ticks;
		} else if (f < fend) {
			gw_ticks += 250 + (c - 250) * 255 + *f++ - 1;
			ff = f;
			gwds->ds_status = (*f_pulse)(gw_ticks -
						     gwds->ds_last_pulse,
						     gwds->pulse_data);
			gwds->ds_last_pulse = gw_ticks;
		} else {
			goto done;
		}

		if (gwds->ds_status)
			break;
	}

done:
	gwds->ds_ticks = gw_ticks;
	return ff - fbuf;
}


/*
 * Read from index hole to index hole for measuring the disk's
 * rotational period in nanoseconds.
 */

int
gw_get_period_ns(gw_devt gwfd, int drive, nsec_type clock_ns,
			nsec_type *period_ns)
{
	uint8_t	*fbuf = NULL;
	int	ret   = -1;

	if (gw_motor(gwfd, drive, 1) != ACK_OKAY)
		return -1;

	ssize_t bytes_read = gw_read_stream(gwfd, 1, 0, &fbuf);

	if (gw_motor(gwfd, drive, 0) != ACK_OKAY)
		goto done;

	if (bytes_read < 0)
		goto done;

	uint32_t gw_ticks = 0;
	uint32_t index[2] = { ~0, ~0 };

	for (uint8_t *f = fbuf, c = *f++; c; c = *f++) {
		if (c == 255) {
			if ((f + 5 - fbuf) < bytes_read) {
				uint8_t  fop = *f++;
				uint32_t v   = gw_read_28(f);
				f += 4;

				switch (fop) {
				case FLUXOP_INDEX:
					index[COUNT_OF(index)-2] =
						index[COUNT_OF(index)-1];
					index[COUNT_OF(index)-1] = gw_ticks + v;
					break;

				case FLUXOP_SPACE:
					gw_ticks += v;
					break;

				default:
					goto done;
				}
			} else {
				goto done;
			}
		} else if (c < 250) {
			gw_ticks += c;
		} else if ((f + 1 - fbuf) < bytes_read) {
			gw_ticks += 250 + (c - 250) * 255 + *f++ - 1;
		} else {
			goto done;
		}
	}

	/* Need two index pulses to measure a full rotation. */
	if (index[0] == ~0 || index[1] == ~0)
		goto done;

	*period_ns = (index[1] - index[0]) * clock_ns;
	ret = 0;

done:
	free(fbuf);
	return ret;
}


ssize_t
gw_write_stream(gw_devt gwfd,
		const uint8_t *enbuf,
		size_t enbuf_cnt,
		bool cue_at_index,
		bool terminate_at_index,
		int retries)
{
	int	retry_cnt = 0;

retry:;
	int cmd_ret = gw_write_flux(gwfd, cue_at_index, terminate_at_index);

	if (cmd_ret != ACK_OKAY)
		return cmd_ret < 0 ? -99 : -cmd_ret;

	/* Work on copies so a retry resends the entire stream. */
	const uint8_t	*wbuf     = enbuf;
	size_t		wbuf_cnt  = enbuf_cnt;

	ssize_t wr_cnt_total = 0;

	do {
		int wr_cnt = gw_write(gwfd, wbuf, wbuf_cnt);

		if (wr_cnt == -1) {
			wr_cnt_total = -1;
			goto flux_status;
		} else if (wr_cnt == 0) {
			break;
		}

		wbuf         += wr_cnt;
		wbuf_cnt     -= wr_cnt;
		wr_cnt_total += wr_cnt;

	} while (wbuf_cnt > 0);

flux_status:
	/* Synchronize with GW */
	gw_read(gwfd, (uint8_t[1]){}, 1);

	cmd_ret = gw_get_flux_status(gwfd);

	if (cmd_ret == ACK_FLUX_UNDERFLOW && retry_cnt++ < retries)
		goto retry;
	else if (cmd_ret != ACK_OKAY)
		return cmd_ret < 0 ? -99 : -cmd_ret;

	return wr_cnt_total;
}


int
encode_ticks(uint32_t ticks,
	     uint32_t nfa_thresh,
	     uint32_t nfa_period,
	     uint8_t sbuf[GWCODE_MAX])
{
	int	sbuf_cnt = 0;

	if (ticks < 250) {
		sbuf[sbuf_cnt++] = ticks;
	} else if (ticks > nfa_thresh) {
		sbuf[sbuf_cnt++] = 255;
		sbuf[sbuf_cnt++] = FLUXOP_SPACE;
		gw_write_28(ticks, &sbuf[sbuf_cnt]);
		sbuf_cnt += 4;
		sbuf[sbuf_cnt++] = 255;
		sbuf[sbuf_cnt++] = FLUXOP_ASTABLE;
		gw_write_28(nfa_period, &sbuf[sbuf_cnt]);
		sbuf_cnt += 4;
	} else {
		int high = (ticks - 250) / 255;
		if (high < 5) {
			sbuf[sbuf_cnt++] = 250 + high;
			sbuf[sbuf_cnt++] = 1 + (ticks - 250) % 255;
		} else {
			sbuf[sbuf_cnt++] = 255;
			sbuf[sbuf_cnt++] = FLUXOP_SPACE;
			gw_write_28(ticks - 249, &sbuf[sbuf_cnt]);
			sbuf_cnt += 4;
			sbuf[sbuf_cnt++] = 249;
		}
	}

	return sbuf_cnt;
}
