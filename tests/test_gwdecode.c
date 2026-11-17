/*
 * Validate the flux decoder by synthesizing flux transitions for
 * complete FM and MFM tracks and running them through the full
 * pulse -> bit -> byte -> DMK track pipeline.
 */

#include "gwdecode.h"
#include "gwmedia.h"

#include "test.h"


/* Not in gwdecode.h, but external for testing. */
extern int mfm_valid_clock(uint64_t accum);


/*
 * 24 MHz sample clock, 4 us FM bit cell (250 kbps MFM, 125 kbps FM).
 * All flux timing is generated in MFM half cells of 2 us = 48 ticks.
 */

#define SAMPLE_FREQ	24000000u
#define HALFCELL_TICKS	48

/* Ticks taken by "n" MFM bytes. */
#define MFM_BYTES(n)	((n) * 16 * HALFCELL_TICKS)


struct fluxgen {
	struct gw_media_encoding	*gme;
	struct flux2dmk_sm		*f2dsm;
	int				slots_since_pulse;
	uint32_t			total_ticks;
	int				last_mfm_bit;
	uint32_t			index_at;	/* 0 for none */
	uint32_t			stop_at;	/* 0 for none */
};


/*
 * Advance time by one half cell; emit a flux transition if bit is 1.
 */

static void
fg_slot(struct fluxgen *fg, int bit)
{
	/* The flux has run out. */
	if (fg->stop_at && fg->total_ticks >= fg->stop_at)
		return;

	/* An index pulse part way through the flux. */
	if (fg->index_at && fg->total_ticks >= fg->index_at) {
		gwflux_decode_index(fg->total_ticks, fg->f2dsm);
		fg->index_at = 0;
	}

	++fg->slots_since_pulse;
	fg->total_ticks += HALFCELL_TICKS;

	if (bit) {
		gwflux_decode_pulse(fg->slots_since_pulse * HALFCELL_TICKS,
				    fg->gme, fg->f2dsm);
		fg->slots_since_pulse = 0;
	}
}


/*
 * Emit one MFM byte: data bits interleaved with clock bits that are 1
 * only between two 0 data bits.
 */

static void
mfm_byte(struct fluxgen *fg, uint8_t byte)
{
	for (int i = 7; i >= 0; --i) {
		int	d = (byte >> i) & 1;

		fg_slot(fg, !(fg->last_mfm_bit | d));
		fg_slot(fg, d);
		fg->last_mfm_bit = d;
	}
}


/*
 * Emit a raw 16-bit MFM clock/data pattern (for premarks with
 * missing clocks).
 */

static void
mfm_raw16(struct fluxgen *fg, uint16_t pattern)
{
	for (int i = 15; i >= 0; --i)
		fg_slot(fg, (pattern >> i) & 1);

	fg->last_mfm_bit = pattern & 1;
}


static void
mfm_fill(struct fluxgen *fg, uint8_t byte, int count)
{
	while (count--)
		mfm_byte(fg, byte);
}


/*
 * Emit one FM byte with an explicit clock pattern.  Each FM bit
 * window is a clock then a data bit, each two half cells wide.
 */

static void
fm_byte_clocked(struct fluxgen *fg, uint8_t data, uint8_t clock)
{
	for (int i = 7; i >= 0; --i) {
		fg_slot(fg, (clock >> i) & 1);
		fg_slot(fg, 0);
		fg_slot(fg, (data >> i) & 1);
		fg_slot(fg, 0);
	}
}


static void
fm_fill(struct fluxgen *fg, uint8_t byte, int count)
{
	while (count--)
		fm_byte_clocked(fg, byte, 0xff);
}


static uint16_t
crc_buf(uint16_t crc, const uint8_t *buf, size_t len)
{
	while (len--)
		crc = calc_crc1(crc, *buf++);

	return crc;
}


/*
 * Decode state shared by the track tests.
 */

static struct flux2dmk_sm	f2dsm;
static struct dmk_track		trk_merged;
static struct dmk_track_stats	trk_merged_stats;
static struct dmk_disk_stats	dds;
static struct dmk_header	header;
static struct gw_media_encoding	gme;

/* DMK track length the next decode_setup() gives the decoder. */
static uint16_t			setup_tracklen = DMKRD_TRACKLEN_5;


static struct fluxgen
decode_setup(void)
{
	dmk_disk_stats_init(&dds);
	dmk_track_stats_init(&trk_merged_stats);
	dmk_header_init(&header, 1, setup_tracklen);
	memset(&trk_merged, 0, sizeof(trk_merged));

	fdecoder_init(&f2dsm.fdec, SAMPLE_FREQ);
	dmk_track_sm_init(&f2dsm.dtsm, &dds, &header,
			  &trk_merged, &trk_merged_stats);

	media_encoding_init(&gme, SAMPLE_FREQ, 4.0);

	/* Index hole at the start of the track. */
	gwflux_decode_index(0, &f2dsm);

	return (struct fluxgen){ .gme = &gme, .f2dsm = &f2dsm };
}


/*
 * The flux has run out: finish the track as gw2dmk's read_track()
 * does for a first pass.
 */

static void
decode_end(void)
{
	gw_decode_flush(&f2dsm);
	gw_post_process_track(&f2dsm);

	*f2dsm.dtsm.trk_merged = f2dsm.dtsm.trk_working;
	*f2dsm.dtsm.trk_merged_stats = f2dsm.dtsm.trk_working_stats;
}


/* The index pulse that closes the revolution, then no more flux. */

static void
decode_finish(struct fluxgen *fg)
{
	gwflux_decode_index(fg->total_ticks, &f2dsm);
	decode_end();
}


static void
mfm_sector(struct fluxgen *fg, uint8_t cyl, uint8_t side, uint8_t sec,
	   const uint8_t *data, int sizecode)
{
	const uint8_t	id[8] = { 0xa1, 0xa1, 0xa1, 0xfe,
				  cyl, side, sec, sizecode };
	int		datalen = 128 << sizecode;
	uint16_t	crc;

	mfm_fill(fg, 0x00, 12);
	for (int i = 0; i < 3; ++i)
		mfm_raw16(fg, 0x4489);

	for (int i = 3; i < 8; ++i)
		mfm_byte(fg, id[i]);

	crc = crc_buf(0xffff, id, 8);
	mfm_byte(fg, crc >> 8);
	mfm_byte(fg, crc & 0xff);

	mfm_fill(fg, 0x4e, 22);
	mfm_fill(fg, 0x00, 12);

	for (int i = 0; i < 3; ++i)
		mfm_raw16(fg, 0x4489);

	mfm_byte(fg, 0xfb);

	crc = calc_crc1(crc_buf(0xffff, id, 3), 0xfb);
	for (int i = 0; i < datalen; ++i) {
		mfm_byte(fg, data[i]);
		crc = calc_crc1(crc, data[i]);
	}
	mfm_byte(fg, crc >> 8);
	mfm_byte(fg, crc & 0xff);

	mfm_fill(fg, 0x4e, 24);
}


static void
test_mfm_track(void)
{
	static uint8_t	data1[256], data2[256];

	for (int i = 0; i < 256; ++i) {
		data1[i] = i;
		data2[i] = 255 - i;
	}

	struct fluxgen	fg = decode_setup();

	mfm_fill(&fg, 0x4e, 32);
	mfm_sector(&fg, 5, 0, 1, data1, 1);
	mfm_sector(&fg, 5, 0, 2, data2, 1);
	mfm_fill(&fg, 0x4e, 32);

	decode_finish(&fg);

	const struct dmk_track_stats	*ts = &trk_merged_stats;

	CHECK_EQ(ts->good_sectors, 2);
	CHECK_EQ(ts->errcount, 0);
	CHECK_EQ(ts->enc_count[MFM], 2);
	CHECK_EQ(ts->enc_count[FM], 0);
	CHECK_EQ(f2dsm.fdec.first_encoding, MFM);
	CHECK_EQ(f2dsm.fdec.cyl_seen, 5);

	/* Two IDAMs, both flagged double density, no error flags. */
	const struct dmk_track	*trk = &trk_merged;

	CHECK(trk->idam_offset[0] & DMK_DDEN_FLAG);
	CHECK(trk->idam_offset[1] & DMK_DDEN_FLAG);
	CHECK(!(trk->idam_offset[0] & DMK_EXTRA_FLAG));
	CHECK(!(trk->idam_offset[1] & DMK_EXTRA_FLAG));
	CHECK_EQ(trk->idam_offset[2], 0);

	/* The IDAM pointers must land on the 0xfe ID address marks. */
	static const uint8_t	secnum[2] = { 1, 2 };

	for (int s = 0; s < 2; ++s) {
		int	off = trk->idam_offset[s] & DMK_IDAMP_BITS;

		CHECK(off >= DMK_TKHDR_SIZE && off < trk->track_len);
		CHECK_EQ(trk->track[off], 0xfe);
		CHECK_EQ(trk->track[off + 1], 5);	/* cyl */
		CHECK_EQ(trk->track[off + 2], 0);	/* side */
		CHECK_EQ(trk->track[off + 3], secnum[s]);
		CHECK_EQ(trk->track[off + 4], 1);	/* size code */
	}

	/* Sector data bytes follow the DAM in the DMK track. */
	int	off = trk->idam_offset[0] & DMK_IDAMP_BITS;
	const uint8_t	*p = &trk->track[off];
	const uint8_t	*end = trk->track + trk->track_len;

	while (p < end && *p != 0xfb)
		++p;

	CHECK(p < end - 256);
	if (p < end - 256)
		CHECK(memcmp(p + 1, data1, 256) == 0);
}


static void
test_fm_track(void)
{
	static uint8_t	data[128];

	for (int i = 0; i < 128; ++i)
		data[i] = (i * 3) & 0xff;

	struct fluxgen	fg = decode_setup();

	const uint8_t	id[5] = { 0xfe, 2, 0, 3, 0 };
	uint16_t	crc;

	fm_fill(&fg, 0xff, 16);
	fm_fill(&fg, 0x00, 6);

	fm_byte_clocked(&fg, 0xfe, 0xc7);
	for (int i = 1; i < 5; ++i)
		fm_byte_clocked(&fg, id[i], 0xff);

	crc = crc_buf(0xffff, id, 5);
	fm_byte_clocked(&fg, crc >> 8, 0xff);
	fm_byte_clocked(&fg, crc & 0xff, 0xff);

	fm_fill(&fg, 0xff, 11);
	fm_fill(&fg, 0x00, 6);

	fm_byte_clocked(&fg, 0xfb, 0xc7);

	crc = calc_crc1(0xffff, 0xfb);
	for (int i = 0; i < 128; ++i) {
		fm_byte_clocked(&fg, data[i], 0xff);
		crc = calc_crc1(crc, data[i]);
	}
	fm_byte_clocked(&fg, crc >> 8, 0xff);
	fm_byte_clocked(&fg, crc & 0xff, 0xff);

	fm_fill(&fg, 0xff, 16);

	decode_finish(&fg);

	const struct dmk_track_stats	*ts = &trk_merged_stats;

	CHECK_EQ(ts->good_sectors, 1);
	CHECK_EQ(ts->errcount, 0);
	CHECK_EQ(ts->enc_count[FM], 1);
	CHECK_EQ(ts->enc_count[MFM], 0);
	CHECK_EQ(f2dsm.fdec.cyl_seen, 2);

	/* FM sector in a double-density-sized DMK: every byte is
	 * written twice and the IDAM is not flagged DD. */
	const struct dmk_track	*trk = &trk_merged;

	CHECK(!(trk->idam_offset[0] & DMK_DDEN_FLAG));
	CHECK(!(trk->idam_offset[0] & DMK_EXTRA_FLAG));
	CHECK_EQ(trk->idam_offset[1], 0);

	int	off = trk->idam_offset[0] & DMK_IDAMP_BITS;

	CHECK(off >= DMK_TKHDR_SIZE && off < trk->track_len);
	CHECK_EQ(trk->track[off], 0xfe);
	CHECK_EQ(trk->track[off + 1], 0xfe);
	CHECK_EQ(trk->track[off + 2], 2);	/* cyl, doubled */
	CHECK_EQ(trk->track[off + 3], 2);
	CHECK_EQ(trk->track[off + 6], 3);	/* sec, doubled */
	CHECK_EQ(trk->track[off + 7], 3);
}


/*
 * A corrupted data CRC must be counted as an error, not a good
 * sector, and the IDAM flagged for the sector merge logic.
 */

static void
test_mfm_bad_crc(void)
{
	static uint8_t	data[256];

	memset(data, 0xdb, sizeof(data));

	struct fluxgen	fg = decode_setup();

	mfm_fill(&fg, 0x4e, 32);

	/* Emit a sector but corrupt the data CRC. */
	const uint8_t	id[8] = { 0xa1, 0xa1, 0xa1, 0xfe, 1, 0, 1, 1 };
	uint16_t	crc;

	mfm_fill(&fg, 0x00, 12);
	for (int i = 0; i < 3; ++i)
		mfm_raw16(&fg, 0x4489);
	for (int i = 3; i < 8; ++i)
		mfm_byte(&fg, id[i]);
	crc = crc_buf(0xffff, id, 8);
	mfm_byte(&fg, crc >> 8);
	mfm_byte(&fg, crc & 0xff);

	mfm_fill(&fg, 0x4e, 22);
	mfm_fill(&fg, 0x00, 12);
	for (int i = 0; i < 3; ++i)
		mfm_raw16(&fg, 0x4489);
	mfm_byte(&fg, 0xfb);
	crc = calc_crc1(crc_buf(0xffff, id, 3), 0xfb);
	for (int i = 0; i < 256; ++i) {
		mfm_byte(&fg, data[i]);
		crc = calc_crc1(crc, data[i]);
	}
	mfm_byte(&fg, (crc >> 8) ^ 0xff);	/* corrupted */
	mfm_byte(&fg, crc & 0xff);

	mfm_fill(&fg, 0x4e, 32);

	decode_finish(&fg);

	CHECK_EQ(trk_merged_stats.good_sectors, 0);
	CHECK_EQ(trk_merged_stats.errcount, 1);
	CHECK(trk_merged.idam_offset[0] & DMK_EXTRA_FLAG);
}


/*
 * Sizes in bytes of the pieces of the track the index tests build:
 * a lead-in gap and two of mfm_sector()'s 256-byte sectors.
 */

#define T_LEADIN	32
#define T_SEC_ID_END	(12 + 3 + 5 + 2)	/* through the ID CRC */
#define T_SEC_DAM_END	(T_SEC_ID_END + 22 + 12 + 3 + 1)
#define T_SEC_LEN	(T_SEC_DAM_END + 256 + 2 + 24)
#define T_SEC2		(T_LEADIN + T_SEC_LEN)	/* start of sector 2 */


/*
 * Decode two sectors with the closing index pulse "index_at" bytes
 * into the flux and the flux ending "stop_after" bytes later, or
 * running to the end of the second sector if that is 0.
 */

static void
index_track(int index_at, int stop_after)
{
	static uint8_t	data1[256], data2[256];

	for (int i = 0; i < 256; ++i) {
		data1[i] = i;
		data2[i] = 255 - i;
	}

	struct fluxgen	fg = decode_setup();

	fg.index_at = MFM_BYTES(index_at);
	if (stop_after)
		fg.stop_at = MFM_BYTES(index_at + stop_after);

	mfm_fill(&fg, 0x4e, T_LEADIN);
	mfm_sector(&fg, 5, 0, 1, data1, 1);
	mfm_sector(&fg, 5, 0, 2, data2, 1);

	/* On round to the start of the track again. */
	mfm_fill(&fg, 0x4e, T_LEADIN);
	mfm_sector(&fg, 5, 0, 1, data1, 1);

	decode_end();
}


/*
 * A sector that has started when the closing index pulse arrives is
 * read to its end, whichever part of it the pulse lands in, and the
 * track stops there rather than running on into the next sector.
 * "Started" is from when its premark is recognized, two bytes in; an
 * index pulse any earlier leaves enough premark after it for the
 * sector to be found at the start of the track instead.
 */

static void
test_index_in_sector(void)
{
	static const int	index_at[] = {
		T_SEC2 + 12 + 2,		/* in the ID's premark */
		T_SEC2 + 12 + 3 + 2,		/* in the ID */
		T_SEC2 + T_SEC_ID_END + 10,	/* between ID and DAM */
		T_SEC2 + T_SEC_DAM_END + 100,	/* in the data */
		T_SEC2 + T_SEC_DAM_END + 257	/* in the data CRC */
	};

	for (int i = 0; i < (int)(sizeof(index_at)/sizeof(index_at[0])); ++i) {
		index_track(index_at[i], 0);

		CHECK_EQ(trk_merged_stats.good_sectors, 2);
		CHECK_EQ(trk_merged_stats.errcount, 0);
		CHECK(trk_merged.idam_offset[1] != 0);
		CHECK(!(trk_merged.idam_offset[1] & DMK_EXTRA_FLAG));
		CHECK_EQ(trk_merged.idam_offset[2], 0);
	}
}


/*
 * If the flux ends before that sector does, it is an error, counted
 * where a retry will see it, and the sector is flagged so a merge
 * can replace it.
 */

static void
test_index_in_sector_cut_short(void)
{
	/* In the data, with the flux ending 16 bytes on. */
	index_track(T_SEC2 + T_SEC_DAM_END + 100, 16);

	CHECK_EQ(trk_merged_stats.good_sectors, 1);
	CHECK_EQ(trk_merged_stats.errcount, 1);
	CHECK(trk_merged.idam_offset[1] & DMK_EXTRA_FLAG);
	CHECK_EQ(trk_merged.idam_offset[2], 0);

	/* Between the ID and the DAM likewise. */
	index_track(T_SEC2 + T_SEC_ID_END + 2, 16);

	CHECK_EQ(trk_merged_stats.good_sectors, 1);
	CHECK_EQ(trk_merged_stats.errcount, 1);
	CHECK(trk_merged.idam_offset[1] & DMK_EXTRA_FLAG);
}


/*
 * A sector that starts after the closing index pulse belongs to the
 * next revolution.  It gets no IDAM pointer, however much of it the
 * flux goes on to hold.
 */

static void
test_sector_after_index(void)
{
	static const int	stop_after[] = {
		T_LEADIN + 12 + 3 + 3,		/* part of the ID */
		T_LEADIN + T_SEC_ID_END + 30,	/* the ID, no DAM */
		0				/* all of it */
	};

	for (int i = 0; i < (int)(sizeof(stop_after)/sizeof(stop_after[0]));
	     ++i) {
		index_track(T_LEADIN + 2 * T_SEC_LEN, stop_after[i]);

		CHECK_EQ(trk_merged_stats.good_sectors, 2);
		CHECK_EQ(trk_merged_stats.errcount, 0);
		CHECK(trk_merged.idam_offset[1] != 0);
		CHECK_EQ(trk_merged.idam_offset[2], 0);
	}
}


/*
 * A track longer than the DMK's track length: what doesn't fit is
 * reported if it is a sector, and dropped quietly if it is only gap.
 * Either way nothing in the IDAM table points past the end.
 */

static void
test_track_too_long(void)
{
	static const struct {
		int	data_len;	/* DMK track data bytes */
		int	good, errs, idams;
	} tc[] = {
		/* Ends in the gap after sector 2: nothing lost. */
		{ T_LEADIN + 2 * T_SEC_LEN - 10,	2, 0, 2 },
		/* Ends in sector 2's data. */
		{ T_SEC2 + T_SEC_DAM_END + 100,		1, 1, 2 },
		/* Ends between sector 2's ID and its data. */
		{ T_SEC2 + T_SEC_ID_END + 10,		1, 1, 2 },
		/* Ends in sector 2's ID. */
		{ T_SEC2 + 12 + 3 + 2,			1, 1, 1 },
		/* Ends before sector 2 starts. */
		{ T_SEC2 + 5,				1, 1, 1 }
	};

	for (int i = 0; i < (int)(sizeof(tc)/sizeof(tc[0])); ++i) {
		setup_tracklen = DMK_TKHDR_SIZE + tc[i].data_len;

		/* Index in the gap after sector 2. */
		index_track(T_LEADIN + 2 * T_SEC_LEN + 20, 0);

		CHECK_EQ(trk_merged_stats.good_sectors, tc[i].good);
		CHECK_EQ(trk_merged_stats.errcount, tc[i].errs);
		CHECK(trk_merged.track_len <= setup_tracklen);

		int	idams = 0;

		for (int s = 0; s < DMK_MAX_SECTORS; ++s) {
			int	off = trk_merged.idam_offset[s] &
						DMK_IDAMP_BITS;

			if (!off)
				break;

			++idams;
			CHECK(off < setup_tracklen);
		}

		CHECK_EQ(idams, tc[i].idams);

		/* A sector cut short is flagged for the merge. */
		if (tc[i].idams == 2 && tc[i].errs)
			CHECK(trk_merged.idam_offset[1] & DMK_EXTRA_FLAG);
	}

	setup_tracklen = DMKRD_TRACKLEN_5;
}


/*
 * Count the IDAM pointers on the decoded track.
 */

static int
idam_count(void)
{
	int	n = 0;

	while (n < DMK_MAX_SECTORS && trk_merged.idam_offset[n])
		++n;

	return n;
}


/*
 * Seeing the first sector's ID again means the track has come round,
 * but only once nearly a whole DMK track has been read.  Earlier than
 * that it is a second sector with the same ID, and the track goes on.
 */

static void
test_wraparound(void)
{
	static uint8_t	data[256];

	memset(data, 0x6d, sizeof(data));

	/* A duplicate of sector 1 a little under half way round a
	 * 5.25-inch double-density track, six more sectors after it. */
	struct fluxgen	fg = decode_setup();

	mfm_fill(&fg, 0x4e, T_LEADIN);
	for (int s = 1; s <= 9; ++s)
		mfm_sector(&fg, 5, 0, s, data, 1);
	mfm_sector(&fg, 5, 0, 1, data, 1);
	for (int s = 10; s <= 15; ++s)
		mfm_sector(&fg, 5, 0, s, data, 1);

	decode_finish(&fg);

	CHECK_EQ(idam_count(), 16);
	CHECK_EQ(trk_merged_stats.good_sectors, 16);
	CHECK_EQ(trk_merged_stats.errcount, 0);

	/* Reading without the index, a whole track of 18 sectors and
	 * then on round into the first two again. */
	fg = decode_setup();
	f2dsm.fdec.use_hole = false;

	mfm_fill(&fg, 0x4e, T_LEADIN);
	for (int s = 1; s <= 18; ++s)
		mfm_sector(&fg, 5, 0, s, data, 1);
	mfm_fill(&fg, 0x4e, T_LEADIN);
	mfm_sector(&fg, 5, 0, 1, data, 1);
	mfm_sector(&fg, 5, 0, 2, data, 1);

	decode_end();

	CHECK_EQ(idam_count(), 18);
	CHECK_EQ(trk_merged_stats.good_sectors, 18);
	CHECK_EQ(trk_merged_stats.errcount, 0);
}


static void
test_encoding_name(void)
{
	CHECK(strcmp(encoding_name(MIXED), "autodetect") == 0);
	CHECK(strcmp(encoding_name(FM), "FM") == 0);
	CHECK(strcmp(encoding_name(MFM), "MFM") == 0);
	CHECK(strcmp(encoding_name(RX02), "RX02") == 0);
	CHECK(strcmp(encoding_name(N_ENCS), "unknown") == 0);
	CHECK(strcmp(encoding_name(-1), "unknown") == 0);
}


static void
test_mfm_clock(void)
{
	/* 0x00 data byte with proper clocks. */
	CHECK(mfm_valid_clock(0xaaaa));

	/* 0xff data byte with proper (absent) clocks. */
	CHECK(mfm_valid_clock(0x5555));

	/* All ones: clock and data bits can't both be set. */
	CHECK(!mfm_valid_clock(0xffff));

	/* 0xa1 premark: its missing clock violates the clock rules. */
	CHECK(!mfm_valid_clock(0x4489));
}


int
main(void)
{
	test_encoding_name();
	test_mfm_clock();
	test_mfm_track();
	test_fm_track();
	test_mfm_bad_crc();
	test_index_in_sector();
	test_index_in_sector_cut_short();
	test_sector_after_index();
	test_track_too_long();
	test_wraparound();

	return test_exit("test_gwdecode");
}
