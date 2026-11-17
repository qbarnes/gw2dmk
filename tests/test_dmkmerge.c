/*
 * Validate merge_sectors(): replacing bad sectors in the current read
 * with good copies from previous reads of the same track.
 *
 * Synthetic track layout (MFM-style, no byte doubling):
 *   16 byte preamble, then two 64-byte sectors.  Sector numbers live
 *   at IDAM offset + 3.
 */

#include "dmkmerge.h"

#include "test.h"


#define PRE_LEN		16
#define SEC_LEN		64
#define SEC1_OFF	(DMK_TKHDR_SIZE + PRE_LEN)
#define SEC2_OFF	(SEC1_OFF + SEC_LEN)
#define TRK_LEN		(SEC2_OFF + SEC_LEN)
#define TRK_MAX		DMKRD_TRACKLEN_MAX	/* the DMK's track length */


static void
build_track(struct dmk_track *trk, struct dmk_track_stats *stats,
	    int sec1_bad, int sec2_bad, uint8_t fill)
{
	memset(trk, 0, sizeof(*trk));
	dmk_track_stats_init(stats);

	trk->track_len = TRK_LEN;

	trk->idam_offset[0] = SEC1_OFF | DMK_DDEN_FLAG |
				(sec1_bad ? DMK_EXTRA_FLAG : 0);
	trk->idam_offset[1] = SEC2_OFF | DMK_DDEN_FLAG |
				(sec2_bad ? DMK_EXTRA_FLAG : 0);

	memset(trk->data, 0x4e, PRE_LEN);

	for (int s = 0; s < 2; ++s) {
		uint8_t	*sec = trk->track + SEC1_OFF + s * SEC_LEN;

		memset(sec, fill, SEC_LEN);
		sec[0] = 0xfe;
		sec[1] = 0;		/* cyl */
		sec[2] = 0;		/* side */
		sec[3] = s + 1;		/* sector number */
		sec[4] = 1;		/* size code */
	}

	stats->good_sectors = 2 - sec1_bad - sec2_bad;
	stats->errcount = sec1_bad + sec2_bad;
}


/* Leave a known non-zero pattern on the stack where merge_sectors()
 * will next put its scratch track. */

static void __attribute__((noinline))
dirty_stack(void)
{
	volatile uint8_t	junk[sizeof(struct dmk_track) + 4096];

	for (size_t i = 0; i < sizeof(junk); ++i)
		junk[i] = 0xa5;
}


/* A clean read replaces any previous merge result outright. */

static void
test_clean_read(void)
{
	static struct dmk_track		working, merged;
	struct dmk_track_stats		wstats, mstats;

	build_track(&working, &wstats, 0, 0, 0xaa);
	build_track(&merged, &mstats, 1, 1, 0xbb);
	mstats.reused_sectors = 1;

	merge_sectors(&merged, &mstats, &working, &wstats, TRK_MAX);

	CHECK_EQ(mstats.errcount, 0);
	CHECK_EQ(mstats.good_sectors, 2);
	CHECK_EQ(mstats.reused_sectors, 0);
	CHECK(memcmp(merged.track, working.track, TRK_LEN) == 0);
}


/* A bad sector in the current read is repaired from the previous
 * merged track when the latter has a good copy. */

static void
test_repair(void)
{
	static struct dmk_track		working, merged;
	struct dmk_track_stats		wstats, mstats;

	/* Previous read: sector 1 bad, sector 2 good. */
	build_track(&merged, &mstats, 1, 0, 0xbb);

	/* Current read: sector 1 good, sector 2 bad. */
	build_track(&working, &wstats, 0, 1, 0xaa);

	dirty_stack();
	merge_sectors(&merged, &mstats, &working, &wstats, TRK_MAX);

	CHECK_EQ(mstats.errcount, 0);
	CHECK_EQ(mstats.reused_sectors, 1);

	/* The reused sector is the last on the track, so its length
	 * comes from the previous read's track length. */
	CHECK_EQ(merged.track_len, TRK_LEN);

	/* The whole track buffer is written to the DMK, so nothing past
	 * the merged data may be left over from the stack. */
	int	stray = 0;

	for (int i = merged.track_len; i < DMKRD_TRACKLEN_MAX; ++i)
		stray += merged.track[i] != 0;

	CHECK_EQ(stray, 0);

	/* Preamble and sector 1 from the current read. */
	CHECK(memcmp(merged.track + DMK_TKHDR_SIZE,
		     working.track + DMK_TKHDR_SIZE, PRE_LEN) == 0);
	CHECK(memcmp(merged.track + SEC1_OFF,
		     working.track + SEC1_OFF, SEC_LEN) == 0);
	CHECK_EQ(merged.track[SEC1_OFF + 5], 0xaa);

	/* Sector 2 replaced with the previous read's good copy. */
	CHECK_EQ(merged.track[SEC2_OFF], 0xfe);
	CHECK_EQ(merged.track[SEC2_OFF + 3], 2);
	CHECK_EQ(merged.track[SEC2_OFF + 5], 0xbb);

	/* IDAM offsets: same layout, no error flags surviving. */
	CHECK_EQ(merged.idam_offset[0], SEC1_OFF | DMK_DDEN_FLAG);
	CHECK_EQ(merged.idam_offset[1], SEC2_OFF | DMK_DDEN_FLAG);
	CHECK_EQ(merged.idam_offset[2], 0);
}


/* When the previous merge result is at least as good with fewer
 * repairs, it is kept over a worse current read. */

static void
test_keep_previous(void)
{
	static struct dmk_track		working, merged;
	struct dmk_track_stats		wstats, mstats;

	/* Previous read: perfect. */
	build_track(&merged, &mstats, 0, 0, 0xbb);

	/* Current read: both sectors bad. */
	build_track(&working, &wstats, 1, 1, 0xaa);

	merge_sectors(&merged, &mstats, &working, &wstats, TRK_MAX);

	CHECK_EQ(mstats.errcount, 0);
	CHECK_EQ(mstats.reused_sectors, 0);

	/* Previous track contents untouched. */
	CHECK_EQ(merged.track[SEC1_OFF + 5], 0xbb);
	CHECK_EQ(merged.track[SEC2_OFF + 5], 0xbb);
	CHECK_EQ(merged.idam_offset[0], SEC1_OFF | DMK_DDEN_FLAG);
	CHECK_EQ(merged.idam_offset[1], SEC2_OFF | DMK_DDEN_FLAG);
}


/* With no usable replacements, the current read is kept as-is. */

static void
test_no_replacement(void)
{
	static struct dmk_track		working, merged;
	struct dmk_track_stats		wstats, mstats;

	/* Previous read: both sectors bad, too. */
	build_track(&merged, &mstats, 1, 1, 0xbb);

	/* Current read: sector 2 bad. */
	build_track(&working, &wstats, 0, 1, 0xaa);

	merge_sectors(&merged, &mstats, &working, &wstats, TRK_MAX);

	CHECK_EQ(mstats.errcount, 1);
	CHECK_EQ(mstats.reused_sectors, 0);
	CHECK_EQ(merged.track[SEC1_OFF + 5], 0xaa);
	CHECK_EQ(merged.track[SEC2_OFF + 5], 0xaa);
	CHECK(merged.idam_offset[1] & DMK_EXTRA_FLAG);
}


/* A replacement for the first sector brings the previous read's
 * preamble with it.  If that replacement is then rejected, the
 * preamble must go too, or the current read's is added after it. */

static void
test_rejected_first_sector(void)
{
	static struct dmk_track		working, merged;
	struct dmk_track_stats		wstats, mstats;

	/* Previous read: both good, but the IDAM table lists them out
	 * of rotational order, so the first has no usable length. */
	build_track(&merged, &mstats, 0, 0, 0xbb);
	merged.idam_offset[0] = SEC2_OFF | DMK_DDEN_FLAG;
	merged.idam_offset[1] = SEC1_OFF | DMK_DDEN_FLAG;
	merged.track[SEC1_OFF + 3] = 2;
	merged.track[SEC2_OFF + 3] = 1;
	/* Errors not tied to a sector, so it isn't simply kept. */
	mstats.errcount = 2;

	/* Current read: both bad. */
	build_track(&working, &wstats, 1, 1, 0xaa);

	merge_sectors(&merged, &mstats, &working, &wstats, TRK_MAX);

	/* Sector 2 was repaired; sector 1 is the current read's, sitting
	 * right after a single preamble. */
	CHECK_EQ(mstats.errcount, 1);
	CHECK_EQ(mstats.reused_sectors, 1);
	CHECK_EQ(merged.idam_offset[0] & DMK_IDAMP_BITS, SEC1_OFF);
	CHECK_EQ(merged.idam_offset[1] & DMK_IDAMP_BITS, SEC2_OFF);
	CHECK_EQ(merged.track[SEC1_OFF + 5], 0xaa);
	CHECK_EQ(merged.track[SEC2_OFF + 5], 0xbb);
}


/* A merged track too long for the DMK is not used: sectors from
 * different reads can add up to more than the track length. */

static void
test_too_long_for_dmk(void)
{
	static struct dmk_track		working, merged;
	struct dmk_track_stats		wstats, mstats;

	/* Previous read: sector 1 bad; sector 2 good, with a long gap
	 * after it. */
	build_track(&merged, &mstats, 1, 0, 0xbb);
	merged.track_len = TRK_LEN + 40;

	/* Current read: sector 2 bad. */
	build_track(&working, &wstats, 0, 1, 0xaa);

	/* The repaired track would be 40 bytes over this length. */
	merge_sectors(&merged, &mstats, &working, &wstats, TRK_LEN + 20);

	CHECK_EQ(mstats.reused_sectors, 0);
	CHECK_EQ(mstats.errcount, 1);
	CHECK(merged.track_len <= TRK_LEN + 20);
}


int
main(void)
{
	test_clean_read();
	test_repair();
	test_keep_previous();
	test_no_replacement();
	test_rejected_first_sector();
	test_too_long_for_dmk();

	return test_exit("test_dmkmerge");
}
