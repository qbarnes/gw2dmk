#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <unistd.h>
#include <getopt.h>
#include <ctype.h>
#include <signal.h>

#include "greaseweazle.h"
#include "msg_levels.h"
#include "msg.h"
#include "gw.h"
#include "gwx.h"
#include "gwhisto.h"
#include "gwfddrv.h"
#include "cmdutil.h"
#include "gw2dmkcmdset.h"
#include "gwdetect.h"
#include "gwdecode.h"
#include "dmk.h"
#include "dmkmerge.h"
#include "parsetracks.h"
#include "cfgfile.h"
#include "gwreplay.h"

#if defined(WIN64) || defined(WIN32)
#include <windows.h>
#endif


#define	GUESS_TRACKS	GW_MAX_TRACKS

/*
 * How long to keep reading past the index pulse that closes a
 * revolution, in milliseconds: an eighth of a turn at 300 RPM, which
 * is room for a 512-byte double-density sector to finish.
 */
#define	INDEX_LINGER_MS	25

/* The most data bytes a DMK track buffer can hold. */
#define	DMK_DATA_MAX	(DMKRD_TRACKLEN_MAX - DMK_TKHDR_SIZE)


const char version[] = VERSION;

static const struct option cmd_long_args[] = {
	{ "config",	 required_argument, NULL, 'C' },
	{ "alternate",	 required_argument, NULL, 'a' },
	{ "drive",	 required_argument, NULL, 'd' },
	{ "encoding",	 required_argument, NULL, 'e' },
	{ "fmthresh",	 required_argument, NULL, 'f' },
	{ "ignore",	 required_argument, NULL, 'g' },
	{ "ipos",	 required_argument, NULL, 'i' },
	{ "kind",	 required_argument, NULL, 'k' },
	{ "dmktracklen", required_argument, NULL, 'l' },
	{ "steps",	 required_argument, NULL, 'm' },
	{ "postcomp",	 required_argument, NULL, 'p' },
	{ "quirks",	 required_argument, NULL, 'q' },
	{ "sides",	 required_argument, NULL, 's' },
	{ "tracks",	 required_argument, NULL, 't' },
	{ "logfile",	 required_argument, NULL, 'u' },
	{ "verbosity",	 required_argument, NULL, 'v' },
	{ "fmtimes",	 required_argument, NULL, 'w' },
	{ "maxretries",	 required_argument, NULL, 'x' },
	{ "maxsize",	 required_argument, NULL, 'z' },
	{ "bustype",	 required_argument, NULL, 'B' },
	{ "device",	 required_argument, NULL, 'G' },
	{ "menu",	 required_argument, NULL, 'M' },
	{ "replay",	 required_argument, NULL, 'R' },
	{ "minsectors",	 required_argument, NULL, 'S' },
	{ "stepdelay",	 required_argument, NULL, 'T' },
	{ "gwlogfile",	 required_argument, NULL, 'U' },
	{ "minretry",	 required_argument, NULL, 'X' },
	{ "serial",	 required_argument, NULL, 'Z' },
	{ "mfmthresh1",	 required_argument, NULL, '1' },
	{ "mfmthresh2",	 required_argument, NULL, '2' },
	/* Start of binary long options without single letter counterparts. */
	{ "noconfig",	 no_argument, NULL, 0 },
	{ "hd",		 no_argument, NULL, 0 },
	{ "dd",		 no_argument, NULL, 0 },
	{ "hole",	 no_argument, NULL, 0 },
	{ "nohole",	 no_argument, NULL, 0 },
	{ "join",	 no_argument, NULL, 0 },
	{ "nojoin",	 no_argument, NULL, 0 },
	{ "compat",	 no_argument, NULL, 0 },
	{ "nocompat",	 no_argument, NULL, 0 },
	{ "dmkopt",	 no_argument, NULL, 0 },
	{ "nodmkopt",	 no_argument, NULL, 0 },
	{ "usehisto",	 no_argument, NULL, 0 },
	{ "nousehisto",	 no_argument, NULL, 0 },
	{ "force",	 no_argument, NULL, 0 },
	{ "noforce",	 no_argument, NULL, 0 },
	{ "reset",	 no_argument, NULL, 0 },
	{ "noreset",	 no_argument, NULL, 0 },
	{ "reverse",	 no_argument, NULL, 0 },
	{ "noreverse",	 no_argument, NULL, 0 },
	{ 0, 0, 0, 0 }
};

static struct cmd_settings cmd_settings = {
	/* Only used on platforms without a USB scan backend. */
	.device_list = (const char *[]){
#if defined(__linux__)
		"/dev/greaseweazle",
		"/dev/ttyACM0",
#elif defined(WIN64) || defined(WIN32)
		"\\\\.\\COM3",
#endif
		NULL },
	.fdd.gwfd = GW_DEVT_INVALID,
	.fdd.device = NULL,
	.fdd.serial = NULL,
	.fdd.bus = BUS_IBMPC,
	.fdd.drive = -1,
	.fdd.kind = -1,
	.fdd.tracks = -1,
	.fdd.sides = -1,
	.fdd.steps = -1,
	.fdd.densel = DS_NOTSET,
	.fdd.step_ms = -1,
	.fdd.settle_ms = -1,
	.guess_tracks = false,
	.guess_sides = false,
	.guess_steps = false,
	.check_compat_sides = true,
	.reset_on_init = true,
	.forcewrite = false,
	.use_histo = false,
	.usr_encoding = MIXED,
	.reverse_sides = false,
	.hole = true,
	.alternate = 0,
	.iam_pos = -1,
	.fmtimes = 2,
	.usr_fmthresh = -1,
	.usr_mfmthresh1 = -1,
	.usr_mfmthresh2 = -1,
	.usr_postcomp = 0.5,
	.ignore = 0,
	.maxsecsize = 3,
	.join_sectors = true,
	.menu_intr_enabled = false,
	.menu_err_enabled = false,
	.scrn_verbosity = MSG_TSUMMARY,
	.file_verbosity = MSG_QUIET,
	.dmkopt = false,
	.usr_dmktracklen = 0,
	.logfile = NULL,
	.devlogfile = NULL,
	.replayfile = NULL,
	.dmkfile = NULL,
	.gme.rpm = 0.0,
	.gme.data_clock = 0.0,
	.gme.bit_rate = 0.0,
	.gme.fmthresh = 0,
	.gme.mfmthresh1 = 0,
	.gme.mfmthresh2 = 0,
	.gme.mfmshort = 0.0,
	.gme.thresh_adj = 0.0,
	.min_sectors = {[0 ... DMK_MAX_TRACKS-1] = {[0 ... 1] = 0}},
	.retries     = {[0 ... DMK_MAX_TRACKS-1] = {[0 ... 1] = 4}},
	.retries_set = false,
	.min_retries = {[0 ... DMK_MAX_TRACKS-1] = {[0 ... 1] = 0}}
};

static volatile gw_devt cleanup_gwfd   = GW_DEVT_INVALID;
static volatile bool    menu_requested = false;
static volatile bool    exit_requested = false;
static volatile bool    reading_floppy = false;


static void
usage(const char *pgm_name, struct cmd_settings *cmd_set)
{
	u("Usage: %s [options] file.dmk\n\n"
		" Options [settings in brackets]:\n", pgm_name);

	u("  -G device       Greaseweazle device [%s]\n",
				cmd_set->fdd.device ? cmd_set->fdd.device :
				"autodetect");
	u("  -Z serial       Select Greaseweazle by USB serial number\n");
	if (cmd_set->fdd.drive == -1)
		u("  -d drive        Drive unit {a,b,0,1,2} [autodetect]\n");
	else
		u("  -d drive        Drive unit {a,b,0,1,2} [%c]\n",
				cmd_set->fdd.bus == BUS_SHUGART ?
				cmd_set->fdd.drive + '0' :
				cmd_set->fdd.drive + 'a');
	u("  -B bustype      Bus type {i[bm],s[hugart]} [%s]\n",
				cmd_set->fdd.bus == BUS_SHUGART ?
				"shugart" : "ibm");
	u("  -v verbosity    Amount of output [%d]\n",
				(cmd_set->file_verbosity * 10) +
				cmd_set->scrn_verbosity);
	u("                  0 = No output\n");
	u("                  1 = Summary of disk\n");
	u("                  2 = + summary of each track\n");
	u("                  3 = + individual errors\n");
	u("                  4 = + track IDs and DAMs\n");
	u("                  5 = + hex data and event flags\n");
	u("                  6 = like 4, but with raw data too\n");
  	u("                  7 = like 5, but with Greaseweazle samples too\n");
  	u("                  21 = level 2 to logfile, 1 to screen, etc.\n");
	u("  -u logfile      Log output to the given file [%s]\n",
				cmd_set->logfile ? cmd_set->logfile : "none");
	u("  -U gwlogfile    Greaseweazle transaction logfile [%s]\n",
				cmd_set->devlogfile ? cmd_set->devlogfile :
				"none");
	u("  -R gwlogfile    Replay a Greaseweazle transaction logfile "
				"(see -U)\n");
	u("  -M {i,e,d}      Menu control [d]\n");
	u("                  i = Interrupt (^C) invokes menu\n");
	u("                  e = Errors equals retries invokes menu\n");
	u("                  d = Disables invoking menu\n");
	u("  --[no]hole      Use or not index hole for track start [%shole]\n",
				cmd_set->hole ? "" : "no");
	u("  --[no]join      Join or not sectors between retries [%sjoin]\n",
				cmd_set->join_sectors ? "" : "no");
	u("  --[no]compat    Compare or not sides for incompatible formats "
				"[%scompat]\n",
				cmd_set->check_compat_sides ? "" : "no");
	u("  --[no]dmkopt    Optimize or not DMK track length [%sdmkopt]\n",
				cmd_set->dmkopt ? "" : "no");
	u("  --[no]usehisto  Use histogram or not for autotuning of thresholds "
				"[%susehisto]\n",
				cmd_set->use_histo ? "" : "no");
	u("  --[no]force     Force or not to overwrite existing DMK output "
				"file [%sforce]\n",
				cmd_set->forcewrite ? "" : "no");
	u("  --[no]reset     Reset Greaseweazle upon initialization "
				"[%sreset]\n",
				cmd_set->reset_on_init ? "" : "no");

	u("\n Options to manually set values that are normally "
			"autodetected:\n");
	u("  -k kind         Kind of floppy drive and media\n");
		for (int k = 1; k <= 4; ++k)
			u("                  %d = %s\n", k, kind2desc(k));
	u("  -m steps        Step multiplier, 1 or 2\n");
	u("  -t tracks       Number of tracks per side\n");
	u("  -s sides        Number of sides, 1 or 2\n");
	u("  -e encoding     0 = mixed, 1 = FM (SD), 2 = MFM (DD or HD), "
				"3 = RX02 [%d]\n", cmd_set->usr_encoding);
	u("  --dd|--hd       Density Select, pin 2\n");
	u("  -x max_retry    Max retries on errors [%d]\n",
				cmd_set->retries[0][0]);
	u("  -X min_retry    Min retries even if no errors [%d]\n",
				cmd_set->min_retries[0][0]);
	u("  -S min_sector   Min sector count [%d]\n",
				cmd_set->min_sectors[0][0]);
	u("  --[no]reverse   Reverse sides or not [%sreverse]\n",
				cmd_set->reverse_sides ? "" : "no");
	u("  -q quirk        Bitmap of support for some format quirks "
				"[0x%02x]\n", cmd_set->quirk);
	u("                  0x01 = ID CRCs omit a1 a1 a1 premark\n");
	u("                  0x02 = Data CRCs omit a1 a1 a1 premark\n");
	u("                  0x04 = Third a1 a1 a1 premark isn't missing "
				"clock\n");
	u("                  0x08 = Extra bytes (data only) after data CRC\n");
	u("                  0x10 = Extra bytes (4 data + 2 CRC) after data "
				"CRC\n");
	u("                  0x20 = 4 extra data bytes before data CRC\n");
	u("                  0x40 = FM IAM can have either 0xd7 or 0xc7 "
				"clock\n");
	u("                  0x80 = Extra MFM clocks may be present\n");
	u("  -w fmtimes      Write FM bytes 1 or 2 times [%d]\n",
				cmd_set->fmtimes);
	u("  -l bytes        DMK track length\n");

	u("\n Rarely used fine-tuning options:\n");
	u("  -f threshold    FM threshold for short vs. long\n");
	u("  -1 threshold    MFM threshold for short vs. medium\n");
	u("  -2 threshold    MFM threshold for medium vs. long\n");
	u("  -p postcomp     Amount of read-postcompensation (0.0-1.0) "
				"[%.2f]\n", cmd_set->usr_postcomp);
	u("  -T stp[,stl]    Step time");
		if (cmd_set->fdd.step_ms != -1)
			u(" [%u]", cmd_set->fdd.step_ms);
		u(" and head settling time");
		if (cmd_set->fdd.settle_ms != -1)
			u(" [%u]", cmd_set->fdd.settle_ms);
		u(" in ms\n");
	u("  -g ign          Ignore first ign bytes of track [%d]\n",
				cmd_set->ignore);
	u("  -i ipos         Force IAM to ipos from track start; if -1, "
				"don't [%d]\n", cmd_set->iam_pos);
	u("  -z maxsize      Allow sector sizes up to 128<<maxsize [%d]\n",
				cmd_set->maxsecsize);
	u("  -a alternate    Alternate even/odd tracks on retries with -m2 "
				"[%d]\n", cmd_set->alternate);
	u("                  0 = always even\n");
	u("                  1 = always odd\n");
	u("                  2 = even, then odd\n");
	u("                  3 = odd, then even\n");

	u("\n%s version %s\n\n", pgm_name, version);

	exit(EXIT_FAILURE);
}


enum menu_action {
	MENU_NOCHANGE,
	MENU_QUIT,
	MENU_NORETRY,
	MENU_NEWRETRIES
};


static enum menu_action
menu(int failing, int retries[GW_MAX_TRACKS][2])
{
	printf("\n*** Reading paused. ***");

	do {
		printf("\nWould you like to (c)ontinue, (q)uit, "
		       "%schange # of (r)etries%s:\n",
		       failing ? "" : "or ",
		       failing ? ", or\n(g)ive up retrying and continue on "
		       "with the data as read" : "");
		fflush(stdout);

		char inc;
		int ret = scanf(" %c", &inc);

		if (ret == EOF) {
			printf("\n");
			return MENU_QUIT;
		}

		if (ret != 1)
			continue;

		switch (inc) {
		case 'c': return MENU_NOCHANGE;
		case 'q': return MENU_QUIT;
		case 'g': return MENU_NORETRY;
		case 'r':
			do {
				printf("New retry limit? ");
				fflush(stdout);

				int rnum;
				ret = scanf(" %d", &rnum);

				if (ret == EOF) {
					printf("\n");
					return MENU_QUIT;
				}

				if (ret == 1 && rnum >= 0) {
					for (int i = 0; i < GW_MAX_TRACKS;
					     ++i) {
						retries[i][0] = rnum;
						retries[i][1] = rnum;
					}

					printf("Retry limit is now %d.\n",
					       rnum);

					return MENU_NEWRETRIES;
				}

				/* Discard unparsable input so it isn't
				 * rescanned forever. */
				if (scanf("%*[^\n]") == EOF) {
					printf("\n");
					return MENU_QUIT;
				}
				printf("Invalid number.\n");

			} while (1);
			break;

		default:
			printf("Input character '%c' unrecognized.\n", inc);
			break;
		}

	} while (1);
}


static void
parse_args(int argc,
	   char **argv,
	   const char *pgm_name,
	   struct cmd_settings *cmd_set,
	   const char *cfgfile)
{

	int	opt;
	int	lindex = 0;
	int	opt_bus = BUS_NONE;
	bool	opt_d_given = false;
	/* Options meaningless without hardware, rejected with -R. */
	bool	opt_hw_given = false;

	optind = 0;	/* Reset getopt state; parse_args runs twice. */

	while ((opt = getopt_long(argc, argv,
			"a:d:e:f:g:i:k:l:m:p:q:s:t:u:v:w:x:z:B:C:G:M:R:S:T:U:X:Z:1:2:",
			cmd_long_args, &lindex)) != -1) {

		switch(opt) {
		case 'C':
			/* Config file: already handled by cfg_scan_argv(). */
			break;

		case 0:;
			const char *name = cmd_long_args[lindex].name;

			if (!strcmp(name, "noconfig")) {
				/* Handled by cfg_scan_argv(). */
			} else if (!strcmp(name, "hd")) {
				cmd_set->fdd.densel = DS_HD;
			} else if (!strcmp(name, "dd")) {
				cmd_set->fdd.densel = DS_DD;
			} else if (!strcmp(name, "hole")) {
				cmd_set->hole = true;
			} else if (!strcmp(name, "nohole")) {
				cmd_set->hole = false;
			} else if (!strcmp(name, "join")) {
				cmd_set->join_sectors = true;
			} else if (!strcmp(name, "nojoin")) {
				cmd_set->join_sectors = false;
			} else if (!strcmp(name, "compat")) {
				cmd_set->check_compat_sides = true;
			} else if (!strcmp(name, "nocompat")) {
				cmd_set->check_compat_sides = false;
			} else if (!strcmp(name, "dmkopt")) {
				cmd_set->dmkopt = true;
			} else if (!strcmp(name, "nodmkopt")) {
				cmd_set->dmkopt = false;
			} else if (!strcmp(name, "usehisto")) {
				cmd_set->use_histo = true;
			} else if (!strcmp(name, "nousehisto")) {
				cmd_set->use_histo = false;
			} else if (!strcmp(name, "force")) {
				cmd_set->forcewrite = true;
			} else if (!strcmp(name, "noforce")) {
				cmd_set->forcewrite = false;
			} else if (!strcmp(name, "reset")) {
				cmd_set->reset_on_init = true;
			} else if (!strcmp(name, "noreset")) {
				cmd_set->reset_on_init = false;
			} else if (!strcmp(name, "reverse")) {
				cmd_set->reverse_sides = true;
				opt_hw_given = true;
			} else if (!strcmp(name, "noreverse")) {
				cmd_set->reverse_sides = false;
			} else {
				goto err_usage;
			}
			break;

		case 'a':;
			const int alt = strtol_strict(optarg, 10, "'a'");
			if (alt < 0 || alt > 3) goto err_usage;
			cmd_set->alternate = alt;
			opt_hw_given = true;
			break;

		case 'd':
			if (parse_drive_arg(optarg, opt, &cmd_set->fdd))
				goto err_usage;

			opt_d_given = true;
			opt_hw_given = true;
			break;

		case 'e':;
			const int uenc = strtol_strict(optarg, 10, "'e'");
			if (uenc < FM || uenc > RX02) goto err_usage;
			cmd_set->usr_encoding = uenc;
			break;

		case 'f':;
			const int fmthr = strtol_strict(optarg, 10, "'f'");
			if (fmthr < 1) goto err_usage;
			cmd_set->usr_fmthresh = fmthr;
			break;

		case 'g':;
			const int ign = strtol_strict(optarg, 10, "'g'");

			if (ign <= -DMK_DATA_MAX || ign >= DMK_DATA_MAX) {
				msg_error("Option-argument to '%c' must "
					  "be between %d and %d.\n", opt,
					  -DMK_DATA_MAX + 1, DMK_DATA_MAX - 1);
				goto err_usage;
			}
			cmd_set->ignore = ign;
			break;

		case 'i':;
			const int ipos = strtol_strict(optarg, 10, "'i'");

			/* Halved because FM bytes are stored twice. */
			if (ipos < -1 || ipos >= DMK_DATA_MAX / 2) {
				msg_error("Option-argument to '%c' must "
					  "be between -1 and %d.\n", opt,
					  DMK_DATA_MAX / 2 - 1);
				goto err_usage;
			}
			cmd_set->iam_pos = ipos;
			break;

		case 'k':;
			const int kind = strtol_strict(optarg, 10, "'k'");

			if (kind >= 1 && kind <= 4) {
				cmd_set->fdd.kind = kind;
			} else {
				msg_error("Option-argument to '%c' must "
					  "be 1 to 4.\n", opt);
				goto err_usage;
			}
			break;

		case 'l':;
			const int dmktracklen =
					strtol_strict(optarg, 10, "'l'");

			/* 0 leaves the length to the kind of disk. */
			if (dmktracklen != 0 &&
			    (dmktracklen <= DMK_TKHDR_SIZE ||
			     dmktracklen > DMKRD_TRACKLEN_MAX)) {
				msg_error("Option-argument to '%c' must "
					  "be between %d and %d.\n", opt,
					  DMK_TKHDR_SIZE + 1,
					  DMKRD_TRACKLEN_MAX);
				goto err_usage;
			}
			cmd_set->usr_dmktracklen = dmktracklen;
			break;

		case 'm':;
			const int steps = strtol_strict(optarg, 10, "'m'");

			if (steps >= 1 && steps <= 2) {
				cmd_set->fdd.steps = steps;
			} else {
				msg_error("Option-argument to '%c' must "
					  "be 1 or 2.\n", opt);
				goto err_usage;
			}
			opt_hw_given = true;
			break;

		case 'p':;
			double postcomp;
			const int pret = sscanf(optarg, "%lf", &postcomp);

			if (pret != 1 || postcomp < 0.0 || postcomp > 1.0)
				goto err_usage;
			cmd_set->usr_postcomp = postcomp;
			break;

		case 'q':;
			const int quirk = strtol_strict(optarg, 0, "'q'");
			if (quirk & ~DMK_QUIRK_ALL) goto err_usage;

			if (((quirk & DMK_QUIRK_EXTRA) != 0) +
			    ((quirk & DMK_QUIRK_EXTRA_CRC) != 0) +
			    ((quirk & DMK_QUIRK_EXTRA_DATA) != 0) > 1) {
				msg_fatal("Quirks %#x, %#x, and %#x "
				"cannot be used together.\n",
				DMK_QUIRK_EXTRA, DMK_QUIRK_EXTRA_CRC, DMK_QUIRK_EXTRA_DATA);
			}
			cmd_set->quirk = quirk;
			break;

		case 's':;
			const int sides = strtol_strict(optarg, 10, "'s'");

			if (sides < 1 || sides > 2) {
				msg_error("Option-argument to '%c' must "
					  "be 1 or 2.\n", opt);
				goto err_usage;
			}
			cmd_set->fdd.sides = sides;
			break;

		case 't':;
			const int tracks = strtol_strict(optarg, 10, "'t'");

			if (tracks < 0 || tracks > GW_MAX_TRACKS) {
				msg_error("Option-argument to '%c' must "
					  "be between 0 and %d.\n",
					  opt, GW_MAX_TRACKS);
				goto err_usage;
			}
			cmd_set->fdd.tracks = tracks;
			break;

		case 'u':
			cmd_set->logfile = strdup(optarg);
			if (!cmd_set->logfile)
				msg_fatal("Cannot allocate logfile name.\n");
			break;

		case 'v':;
			const int optav = strtol_strict(optarg, 10, "'v'");
			if (optav < 0 || optav > 99) goto err_usage;
			cmd_set->scrn_verbosity = optav % 10;
			cmd_set->file_verbosity = optav / 10;
			break;

		case 'w':;
			const int fmtm = strtol_strict(optarg, 10, "'w'");
			if (fmtm < 1 || fmtm > 2) goto err_usage;
			cmd_set->fmtimes = fmtm;
			break;

		case 'x':
			if (parse_tracks(optarg, cmd_set->retries))
				goto err_usage;
			cmd_set->retries_set = true;
			opt_hw_given = true;
			break;

		case 'z':;
			const int maxsize = strtol_strict(optarg, 10, "'z'");

			/* Sizes are 128 << code; 7 is the most a code
			 * is ever taken to mean. */
			if (maxsize < 0 || maxsize > 7) {
				msg_error("Option-argument to '%c' must "
					  "be >= 0 and <= 7.\n", opt);
				goto err_usage;
			}

			cmd_set->maxsecsize = maxsize;
			break;

		case 'B':
			if (parse_bustype_arg(optarg, opt, &opt_bus))
				goto err_usage;
			break;

		case 'G':
			if (parse_device_arg(optarg, &cmd_set->fdd))
				goto err_usage;
			opt_hw_given = true;
			break;

		case 'M':
			if (!strcmp(optarg, "i")) {
				cmd_set->menu_intr_enabled = true;
				opt_hw_given = true;
			} else if (!strcmp(optarg, "e")) {
				cmd_set->menu_err_enabled = true;
				opt_hw_given = true;
			} else if (!strcmp(optarg, "d")) {
				cmd_set->menu_intr_enabled = false;
				cmd_set->menu_err_enabled = false;
			} else {
				goto err_usage;
			}
			break;

		case 'R':
			cmd_set->replayfile = optarg;
			break;

		case 'S':
			if (parse_tracks(optarg, cmd_set->min_sectors))
				goto err_usage;
			break;

		case 'T':
			if (parse_stepdelay_arg(optarg, &cmd_set->fdd))
				goto err_usage;
			opt_hw_given = true;
			break;

		case 'U':
			cmd_set->devlogfile = optarg;
			break;

		case 'X':
			if (parse_tracks(optarg, cmd_set->min_retries))
				goto err_usage;
			break;

		case 'Z':
			cmd_set->fdd.serial = optarg;
			opt_hw_given = true;
			break;

		case '1':;
			const int mfmthr1 = strtol_strict(optarg, 10, "'1'");
			if (mfmthr1 < 1) goto err_usage;
			cmd_set->usr_mfmthresh1 = mfmthr1;
			break;

		case '2':;
			const int mfmthr2 = strtol_strict(optarg, 10, "'2'");
			if (mfmthr2 < 1) goto err_usage;
			cmd_set->usr_mfmthresh2 = mfmthr2;
			break;

		default:  /* '?' */
			goto err_usage;
			break;
		}
	}

	if (opt_bus != BUS_NONE) {
		if (opt_d_given && cmd_set->fdd.bus != opt_bus) {
			msg_error("Option '-B' bus type conflicts with the "
				  "bus type implied by '-d'.\n");
			goto err_usage;
		}

		cmd_set->fdd.bus = opt_bus;
	}

	if (cmd_set->fdd.device && cmd_set->fdd.serial) {
		msg_error("Options '-G' and '-Z' are mutually exclusive.\n");
		goto err_usage;
	}

	/* The rest applies only after the command line is parsed. */
	if (cfgfile)
		return;

	if (cmd_set->replayfile) {
		if (opt_hw_given) {
			msg_error("Replay (-R) mode does not support options "
				  "-m, -T, -M, -d, -a,\n--reverse, -x, -G, "
				  "or -Z.\n");
			goto err_usage;
		}

		/*
		 * The same options coming from the configuration file
		 * are hardware-only settings that don't apply to a
		 * replay; quietly ignore them.
		 */

		cmd_set->fdd.device	   = NULL;
		cmd_set->fdd.serial	   = NULL;
		cmd_set->fdd.drive	   = -1;
		cmd_set->fdd.steps	   = -1;
		cmd_set->fdd.step_ms	   = -1;
		cmd_set->fdd.settle_ms	   = -1;
		cmd_set->menu_intr_enabled = false;
		cmd_set->menu_err_enabled  = false;
		cmd_set->alternate	   = 0;
		cmd_set->reverse_sides	   = false;

		if (cmd_set->retries_set) {
			for (int t = 0; t < DMK_MAX_TRACKS; ++t) {
				cmd_set->retries[t][0] = 4;
				cmd_set->retries[t][1] = 4;
			}
			cmd_set->retries_set = false;
		}
	}

	if (optind != (argc-1))
		goto err_usage;

	cmd_set->dmkfile = argv[optind];

	/* A logfile given without a file level logs what the screen
	 * shows. */
	if (cmd_set->logfile && cmd_set->file_verbosity == MSG_QUIET)
		cmd_set->file_verbosity = cmd_set->scrn_verbosity;

	msg_scrn_set_level(cmd_set->scrn_verbosity);
	msg_file_set_level(cmd_set->file_verbosity);

	if (cmd_set->file_verbosity > MSG_QUIET) {
		if (!cmd_set->logfile) {
			const char *p = strrchr(cmd_set->dmkfile, '.');

			size_t dmk_len = p ? p - cmd_set->dmkfile :
					     strlen(cmd_set->dmkfile);

			char *s1 = malloc(dmk_len + 5);
			if (!s1)
				msg_fatal("Cannot allocate log file name.\n");

			sprintf(s1, "%.*s.log", (int)dmk_len, cmd_set->dmkfile);
			cmd_set->logfile = s1;
		}

		if (!msg_fopen(cmd_set->logfile)) {
			msg_error("Failed to open log file '%s': %s\n",
				  cmd_set->logfile, strerror(errno));
			goto err_usage;
		}
	}

	if (cmd_set->devlogfile) {
		FILE *dlfp = fopen(cmd_set->devlogfile, "w");

		if (!dlfp) {
			msg_error("Failed to open device log file '%s': %s\n",
				  cmd_set->devlogfile, strerror(errno));
			goto err_usage;
		}

		if (!gw_set_logfp(dlfp)) {
			msg_error("Failed to set device log file '%s': %s\n",
				  cmd_set->devlogfile, strerror(errno));
			goto err_usage;
		}
	}

	return;

err_usage:
	if (cfgfile)
		msg_error("(while processing config file '%s')\n", cfgfile);
	usage(pgm_name, cmd_set);
}


static int
imark_fn(uint32_t imark, void *data)
{
	return gwflux_decode_index(imark, (struct flux2dmk_sm *)data);
}


struct pulse_data {
	struct gw_media_encoding	*gme;
	struct flux2dmk_sm		*flux2dmk;
};


static int
pulse_fn(uint32_t pulse, void *data)
{
	struct pulse_data	*pdata = (struct pulse_data *)data;

	return gwflux_decode_pulse(pulse, pdata->gme, pdata->flux2dmk);
}


/*
 * The DMK track length to read with: the user's, or the one for the
 * kind of disk.  The decoder needs it while reading, to know when a
 * track is full and how far round it has come.
 */

static uint16_t
dmk_tracklen(const struct cmd_settings *cmd_set)
{
	if (cmd_set->usr_dmktracklen)
		return cmd_set->usr_dmktracklen;

	return (uint16_t[]){ 0, DMKRD_TRACKLEN_5, DMKRD_TRACKLEN_5,
			     DMKRD_TRACKLEN_8, DMKRD_TRACKLEN_3HD
			   }[cmd_set->fdd.kind];
}


static void
dmk_file_init(struct dmk_file *dmkf, uint16_t tracklen)
{
	dmk_header_init(&dmkf->header, 0, tracklen);

	memset(dmkf->track, 0, sizeof(dmkf->track));
}


/*
 * Open a binary file for writing and return a file pointer.
 *
 * If fail_if_exists is true, ensure file does not exist prior to open.
 */

static FILE *
fopenwx(const char *file, bool fail_if_exists)
{
	int oflags = O_RDWR | O_CREAT | O_TRUNC | (fail_if_exists ? O_EXCL : 0);
#if defined(WIN64) || defined(WIN32)
	oflags += O_BINARY;
#endif

	int fd = open(file, oflags, 0644);

	if (fd == -1)
		return NULL;

	return fdopen(fd, "wb");
}


/*
 * Read the track and side.
 *
 *    -2	Attempt restart.
 *    -1	Side count changed to 1 (cmd_set->fdd.sides=1).
 *     0	Everything good, continue reading next track.
 *     1	Everything good, but done reading this disk.
 *     2+	Error.
 */

// XXX Too many args.  Rethink.
static int
read_track(struct cmd_settings *cmd_set,
	   const struct gw_info *gw_info,
	   struct dmk_file *dmkf,
	   struct dmk_disk_stats *dds,
	   int track,
	   int side,
	   int *first_encoding,
	   int *prev_cyl,
	   int *t0s0ss)
{
	struct dmk_track_stats	dts;
	dmk_track_stats_init(&dts);

	struct flux2dmk_sm flux2dmk;

	int retry = 0;

retry:
	msg(MSG_TSUMMARY, "Track %d, side %d, pass %d",
	    track, side, retry + 1);
	if (retry)
		msg(MSG_TSUMMARY, "/%d", cmd_set->retries[track][side] + 1);
	msg(MSG_TSUMMARY, ":");
	msg_scrn_flush();

	int headpos = track * cmd_set->fdd.steps;

	if (cmd_set->fdd.steps == 2) {
		headpos += cmd_set->alternate & 1;

		if ((retry > 0) && (cmd_set->alternate & 2))
			headpos ^= 1;
	}

	if (gw_replay_active()) {
		switch (gw_replay_flux_avail(headpos, side)) {
		case GW_REPLAY_AVAIL:
			break;

		case GW_REPLAY_NEVER:
			/* A synthetic empty read feeds the existing
			 * step-probing logic. */
			if (retry == 0 && cmd_set->guess_steps)
				break;
			/* FALLTHRU */

		case GW_REPLAY_EXHAUSTED:
			msg(MSG_TSUMMARY, " [end of replay data]\n");

			if (retry == 0) {
				dmkf->header.ntracks =
					(side == 1) ? track + 1 : track;
				return 1;
			}

			goto leave;
		}
	}

	int gwret = gw_seek(cmd_set->fdd.gwfd, headpos);

	if (gwret != ACK_OKAY) {
		msg_fatal("Failed to seek to track %d (%d).\n",
			  headpos, gwret);
	}

	gwret = gw_head(cmd_set->fdd.gwfd, side ^ cmd_set->reverse_sides);

	if (gwret != ACK_OKAY) {
		msg_fatal("Failed to select side %d (%d).\n",
			  side ^ cmd_set->reverse_sides, gwret);
	}

	fdecoder_init(&flux2dmk.fdec, gw_info->sample_freq);

	flux2dmk.fdec.usr_encoding   = cmd_set->usr_encoding;
	flux2dmk.fdec.first_encoding = *first_encoding;
	flux2dmk.fdec.cur_encoding   = *first_encoding;
	flux2dmk.fdec.maxsecsize     = cmd_set->maxsecsize;
	flux2dmk.fdec.use_hole       = cmd_set->hole;
	flux2dmk.fdec.quirk          = cmd_set->quirk;
	flux2dmk.fdec.reverse_sides  = cmd_set->reverse_sides;
	flux2dmk.fdec.awaiting_iam   = (cmd_set->iam_pos >= 0) ? true : false;
	flux2dmk.fdec.cyl_prev_seen  = *prev_cyl;

	dmk_track_sm_init(&flux2dmk.dtsm,
			  dds,
			  &dmkf->header,
			  &dmkf->track[track][side],
			  &dts);

	flux2dmk.dtsm.dmk_iam_pos    = cmd_set->iam_pos;
	flux2dmk.dtsm.dmk_ignore     = cmd_set->ignore;
	flux2dmk.dtsm.accum_sectors  = cmd_set->join_sectors;

	/*
	 * Read from index pulse to index pulse and then some.  A sector
	 * under way at the closing index is decoded to its end, so the
	 * flux has to run on past that index far enough to hold it.
	 * Firmware too old to be told how long to linger gets asked for
	 * a further revolution instead.
	 */

	uint8_t *fbuf = 0;
	ssize_t bytes_read;

	if (gw_fw_has_index_linger(gw_info)) {
		bytes_read = gw_read_stream_linger(cmd_set->fdd.gwfd, 1, 0,
				gw_info->sample_freq / (1000 / INDEX_LINGER_MS),
				&fbuf);
	} else {
		bytes_read = gw_read_stream(cmd_set->fdd.gwfd, 2, 0, &fbuf);
	}

	if (bytes_read < 0) {
		int	gwerr = (int)-bytes_read;

		free(fbuf);
		msg(MSG_ERRORS, "Flux read failure: %s (%d)%s\n",
		    gw_cmd_ack(gwerr), gwerr,
		    gwerr == ACK_NO_INDEX ?  " [Is diskette in drive?]" : "");
		return 2;
	}

	struct pulse_data pdata = { &cmd_set->gme, &flux2dmk };
	struct gw_decode_stream_s gwds = {
					  .ds_ticks = 0,
					  .ds_last_pulse = 0,
					  .ds_status = -1,
					  .decoded_imark = imark_fn,
					  .imark_data = &flux2dmk,
					  .decoded_space = NULL,
					  .space_data = NULL,
					  .decoded_pulse = pulse_fn,
					  .pulse_data = &pdata
					 };

	ssize_t dsv = gw_decode_stream(fbuf, bytes_read, &gwds);

	/*
	 * Check for stream processing errors.
	 * If no errors and bytes processed is less than bytes read,
	 * not all the stream was processed.  If ds_status > 1,
	 * report the underprocessing.
	 */

	if (dsv == -1) {
		msg(MSG_ERRORS, "Decode error from stream\n");
		free(fbuf);
		return 3;
	} else if (dsv < bytes_read && gwds.ds_status > 1) {
		msg(MSG_ERRORS, "Leftover bytes in stream! "
				"(%d out of %d bytes unparsed, status %d)\n",
				(int)(bytes_read - dsv), (int)bytes_read,
				gwds.ds_status);
	}

	msg(MSG_HEX, "[end of data] ");

	free(fbuf);

	gw_decode_flush(&flux2dmk);

	/* Before the track is copied or merged, so that what this finds
	 * counts toward a retry and can be repaired by the merge. */
	gw_post_process_track(&flux2dmk);

	if (flux2dmk.fdec.use_hole && flux2dmk.dtsm.track_hole_p) {
		dmk_data_rotate(&flux2dmk.dtsm.trk_working,
				flux2dmk.dtsm.track_hole_p);
	}

	if ((retry > 0) && flux2dmk.dtsm.accum_sectors) {
		merge_sectors(flux2dmk.dtsm.trk_merged,
			      flux2dmk.dtsm.trk_merged_stats,
			      &flux2dmk.dtsm.trk_working,
			      &flux2dmk.dtsm.trk_working_stats,
			      dmkf->header.tracklen);
	} else {
		*flux2dmk.dtsm.trk_merged = flux2dmk.dtsm.trk_working;
		*flux2dmk.dtsm.trk_merged_stats =
					flux2dmk.dtsm.trk_working_stats;
	}

	/*
	 * Flippy check.
	 */

	if (track == 0 && side == 1 &&
	    dts.good_sectors == 0 &&
	    flux2dmk.fdec.backward_am >= 9 &&
	    flux2dmk.fdec.backward_am > dts.errcount) {
		msg(MSG_ERRORS, "[possibly a flippy disk] ");
		flux2dmk.fdec.flippy = 1;
	}

	/*
	 * Check for incompatible formats.
	 */

	if (cmd_set->check_compat_sides &&
	    cmd_set->fdd.sides == 2 &&
	    track == 0 &&
	    dts.good_sectors > 0) {
		if (side == 0) {
			*t0s0ss = secsize(flux2dmk.fdec.sizecode,
					  flux2dmk.fdec.cur_encoding,
					  flux2dmk.fdec.maxsecsize,
					  flux2dmk.fdec.quirk);
		} else if (*t0s0ss != 512 &&
			   secsize(flux2dmk.fdec.sizecode,
				   flux2dmk.fdec.cur_encoding,
				   flux2dmk.fdec.maxsecsize,
				   flux2dmk.fdec.quirk) == 512) {
			msg(MSG_NORMAL, "[Incompatible formats detected "
			    "between sides; restarting single-sided]\n");
			cmd_set->fdd.sides = 1;
			return -1;
		}
	}

	/*
	 * Guess sides check.
	 */

	if (cmd_set->guess_sides && side == 1) {
		cmd_set->guess_sides = false;

		if (dts.good_sectors == 0) {
			cmd_set->fdd.sides = 1;
			msg(MSG_NORMAL, "[apparently single-sided]\n");
			return -1;
		}
	}

	/*
	 * Guess steps check.
	 */

	if (cmd_set->guess_steps) {
		if (track == 3)
			cmd_set->guess_steps = 0;

		if (cmd_set->fdd.steps == 1) {
			if ((track & 1) && (dts.good_sectors == 0)) {
				msg(MSG_NORMAL,
				    "[double-stepping apparently needed; "
				    "restarting]\n");

				cmd_set->guess_steps = 0;
				cmd_set->fdd.steps = 2;

				if (cmd_set->guess_tracks) {
					cmd_set->fdd.tracks =
						GUESS_TRACKS /
							cmd_set->fdd.steps;
				}

				return -2;
			}
		} else {
			if (dts.good_sectors && track > 0 &&
			    flux2dmk.fdec.cyl_seen == track * 2) {
				msg(MSG_NORMAL,
				    "[single-stepping apparently needed; "
				    "restarting]\n");

				cmd_set->fdd.steps = 1;
				if (cmd_set->guess_tracks) {
					cmd_set->fdd.tracks =
						GUESS_TRACKS /
							cmd_set->fdd.steps;
				}

				return -2;
			}
		}
	}

	/*
	 * Guess tracks check.
	 */

	if (cmd_set->guess_tracks &&
	    (track == 35 || track >= 40) &&
	    (dts.good_sectors == 0 ||
	     (side == 0 &&
	      flux2dmk.fdec.cyl_seen == flux2dmk.fdec.cyl_prev_seen) ||
	      (side == 0 && track >= 80 &&
	       flux2dmk.fdec.cyl_seen == track/2))) {
		msg(MSG_NORMAL, "[apparently only %d tracks; done]\n", track);
		dmkf->header.ntracks = track;
		return 1;
	}

	/*
	 * Check for errors and other problems during the track read.
	 */

	bool failing =
		((flux2dmk.dtsm.trk_merged_stats->errcount > 0) ||
		(retry < cmd_set->min_retries[track][side]) ||
		(dts.good_sectors < cmd_set->min_sectors[track][side])) &&
		(retry < cmd_set->retries[track][side] ||
		 (gw_replay_active() &&
		  retry < cmd_set->min_retries[track][side]));

	/* Generally just reporting on the latest read. */
	if (failing) {
		if (cmd_set->min_sectors[track][side] &&
		    (dts.good_sectors !=
		     cmd_set->min_sectors[track][side])) {
			msg(MSG_TSUMMARY, "[%d/%d",
			    dts.good_sectors,
			    cmd_set->min_sectors[track][side]);
		} else {
			msg(MSG_TSUMMARY, "[%d", dts.good_sectors);
		}
		msg(MSG_TSUMMARY, " good, %d error%s]\n",
		    dts.errcount, plu(dts.errcount));
	}

	/*
	 * Handle an interactive user interrupt.
	 */

	if (menu_requested ||
	    (cmd_set->menu_err_enabled &&
	     retry >= cmd_set->retries[track][side])) {

		gw_motor(cmd_set->fdd.gwfd, cmd_set->fdd.drive, 0);

		msg_scrn_flush();
		switch (menu(failing, cmd_set->retries)) {
		case MENU_NOCHANGE:
			break;

		case MENU_QUIT:
			exit_requested = true;
			goto leave;

		case MENU_NORETRY:
			failing = false;
			break;

		case MENU_NEWRETRIES:
			if (retry >= cmd_set->retries[track][side])
				failing = false;
			break;
		default:
			msg_fatal("Bad return value from menu().\n");
			break;
		}

		gw_motor(cmd_set->fdd.gwfd, cmd_set->fdd.drive, 1);

		menu_requested = 0;
	}

	if (failing && ++retry)
		goto retry;

leave:;
	/*
	 * Report stats on current track read.
	 */

	int	min_sector_cnt = cmd_set->min_sectors[track][side];
	int	reused_sectors = flux2dmk.dtsm.trk_merged_stats->reused_sectors;

	dts.good_sectors += reused_sectors;

	if (min_sector_cnt && (dts.good_sectors != min_sector_cnt))
		msg(MSG_TSUMMARY, " %d/%d", dts.good_sectors, min_sector_cnt);
	else
		msg(MSG_TSUMMARY, " %d", dts.good_sectors);

	msg(MSG_TSUMMARY, " good sector%s", plu(dts.good_sectors));

	if (reused_sectors > 0)
		msg(MSG_TSUMMARY, " (%d reused)", reused_sectors);

	msg(MSG_TSUMMARY, ", %d error%s\n", dts.errcount, plu(dts.errcount));
	msg(MSG_IDS, "\n");

	/*
	 * Update disk stats.
	 */

	dds->retries_total      += retry;
	dds->good_sectors_total += dts.good_sectors;
	dds->errcount_total     += dts.errcount;

	for (int i = 0; i < N_ENCS; ++i)
		dds->enc_count_total[i] += dts.enc_count[i];

	if (dts.errcount > 0) {
		dds->err_tracks++;
	} else if (dts.good_sectors) {
		dds->good_tracks++;
	}

	if (flux2dmk.fdec.flippy)
		dds->flippy = true;

	*first_encoding	= flux2dmk.fdec.first_encoding;
	*prev_cyl	= flux2dmk.fdec.cyl_seen;

	return 0;
}


static void
gw2dmk(struct cmd_settings *cmd_set,
       const struct gw_info *gw_info,
       struct dmk_file *dmkf)
{
restart:
	if (cmd_set->guess_sides ||
	    cmd_set->guess_steps ||
	    cmd_set->guess_tracks) {
		msg(MSG_NORMAL,
		    "Trying %d side%s, %d tracks/side, %s stepping, "
		    "%s encoding\n",
		    cmd_set->fdd.sides, plu(cmd_set->fdd.sides),
		    cmd_set->fdd.tracks,
		    (cmd_set->fdd.steps == 1) ? "single" : "double",
        	    encoding_name(cmd_set->usr_encoding));
	}

	dmk_file_init(dmkf, dmk_tracklen(cmd_set));

	struct dmk_disk_stats dds;
	dmk_disk_stats_init(&dds);

	int tracks = cmd_set->fdd.tracks;
	if (dmkf->header.ntracks < tracks)
		dmkf->header.ntracks = tracks;

	int sides = cmd_set->fdd.sides;
	if (sides == 1)
		dmkf->header.options |= DMK_SSIDE_OPT;

	if (cmd_set->fmtimes == 1)
		dmkf->header.options |= DMK_SDEN_OPT;

	if (cmd_set->usr_encoding == RX02)
		dmkf->header.options |= DMK_RX02_OPT;

	/* dmk2gw needs the quirks to size sectors and extra bytes. */
	dmkf->header.quirks = cmd_set->quirk;

	/*
	 * Loop over tracks.
	 */

	reading_floppy = true;

	int first_encoding =
		(cmd_set->usr_encoding == RX02) ? FM : cmd_set->usr_encoding;
	int prev_cyl = -1;
	int t0s0ss = -1;

	for (int h = 0; h < tracks; ++h) {

		for (int s = 0; s < sides; ++s) {
			int rtv = read_track(cmd_set, gw_info,
					     dmkf, &dds, h, s,
					     &first_encoding, &prev_cyl,
					     &t0s0ss);

			switch (rtv) {
			case -2:
				goto restart;

			case -1:
				sides = cmd_set->fdd.sides;
				dmkf->header.options |= DMK_SSIDE_OPT;
				break;

			case 0:
				break;

			case 1:  /* FALL THRU */
			default:
				goto leave;
			}

			if (exit_requested)
				goto leave;
		}
	}

leave:
	reading_floppy = false;

	/* RX02 sectors found without being asked for with -e3. */
	if (dds.enc_count_total[RX02] > 0)
		dmkf->header.options |= DMK_RX02_OPT;

	msg(MSG_SUMMARY, "\nTotals:\n");

	msg(MSG_SUMMARY,
	    "%d good track%s, %d good sector%s (%d FM + %d MFM + %d RX02)\n",
	    dds.good_tracks, plu(dds.good_tracks),
	    dds.good_sectors_total, plu(dds.good_sectors_total),
	    dds.enc_count_total[FM],
	    dds.enc_count_total[MFM],
	    dds.enc_count_total[RX02]);

	msg(MSG_SUMMARY, "%d bad track%s, %d unrecovered error%s, %d retr%s\n",
	    dds.err_tracks, plu(dds.err_tracks),
	    dds.errcount_total, plu(dds.errcount_total),
	    dds.retries_total, (dds.retries_total == 1) ? "y" : "ies");

	if (dds.flippy) {
		msg(MSG_SUMMARY,
		    "Possibly a flippy disk.  Check reverse side too.\n");
	}
}


/*
 * "histo" must be init'd before calling.
 */

static void
gw_get_histo_analysis(gw_devt gwfd,
		      struct histogram *histo,
		      struct histo_analysis *ha)
{
	int ret = collect_histo_from_track(gwfd, histo);

	if (ret > 0) {
		msg_fatal("%s (%d)%s\n", gw_cmd_ack(ret), ret,
			  ret == ACK_NO_INDEX ?
			  " [Is diskette in drive?]" : "");
	} else if (ret < 0) {
		msg_fatal("Couldn't collect histogram.  Internal error.\n");
	}

	histo_analysis_init(ha);
	histo_analyze(histo, ha);
	histo_show(MSG_SAMPLES, histo, ha);
}


/*
 * Detect kind of drive using its media.
 *
 * Returns GW drive set and with vars fdd->kind and fdd->densel set.
 */

static int
gw_detect_drive_kind(struct gw_fddrv *fdd,
		     const struct gw_info *gw_info,
		     struct histo_analysis *ha)
{
	if (fdd->drive == -1)
		msg_fatal("Drive should have previously been set.\n");

	int	densel = fdd->densel;

redo_kind:;
	int	kind   = fdd->kind;

	/* If densel not set, assume it's DS_DD for now.  Redo if
	 * guess is wrong. */
	if (gw_setdrive(fdd->gwfd, fdd->drive,
			densel == DS_HD ? DS_HD : DS_DD) != ACK_OKAY) {
		msg_fatal("Failed to select and start drive.\n");
	}

	struct histogram	histo;

	histo_init(0, 0, 1, gw_info->sample_freq, TICKS_PER_BUCKET, &histo);

	gw_get_histo_analysis(fdd->gwfd, &histo, ha);

	if (ha->peaks == 0 || histo.data_overflow > 25)	/* 25 is arbitrary */
		msg_fatal("Track 0 side 0 is unformatted.\n");

	double rpm   = ha->rpm;
	double brate = ha->bit_rate_khz;

	if (rpm > 270.0 && rpm < 330.0) {
		/* 300 RPM */
		if (brate > 225.0 && brate < 287.5) {
			/* Bit rate 250 kHz */
			kind = 2;
		} else if (brate > 450.0 && brate < 575.5) {
			/* Bit rate 500 kHz */
			kind = 4;
		}
	} else if (rpm > 330.0 && rpm < 396.0) {
		/* 360 RPM */
		if (brate > 270.0 && brate < 345.0) {
			/* Bit rate 300 kHz */
			kind = 1;
		} else if (brate > 450.0 && brate < 575.0) {
			kind = 3;
		}
	}

	if (kind == -1) {
		msg_fatal("Failed to detect drive and media type.\n"
			  "  Bit rate:    %7.3f kHz\n"
			  "  Drive speed: %7.3f RPM\n", brate, rpm);
	}

	if (densel == DS_NOTSET) {
		densel = kind2densel(kind);

		/* If density changed, redo in case it changes the RPM. */
		if (densel == DS_HD)
			goto redo_kind;
	}

	fdd->kind   = kind;
	fdd->densel = densel;

	msg(MSG_NORMAL, "Detected %s\n", kind2desc(fdd->kind));
	msg(MSG_TSUMMARY, "    (bit rate %.1f kHz, rpm %.1f, "
			  "density select %s)\n",
			  brate, rpm,
			  fdd->densel == DS_HD ? "HD" : "DD");

	return 0;
}


static int
gw_detect_sides(struct gw_fddrv *fdd,
		const struct gw_info *gw_info)
{
	if (fdd->drive == -1)
		msg_fatal("Drive should have previously been set.\n");

	struct histogram	histo;

	histo_init(0, 1, 1, gw_info->sample_freq, TICKS_PER_BUCKET, &histo);

	struct histo_analysis	ha;

	gw_get_histo_analysis(fdd->gwfd, &histo, &ha);

	fdd->sides = (ha.peaks == 0 || histo.data_overflow > 25) ? 1 : 2;

	return 0;
}


/*
 * Reset the GW at exit.  Called via atexit() in main context; signal
 * handlers use the async-signal-safe gw_reset_async() instead.
 */

void
cleanup(void)
{
	// XXX Need to drain the device and handle out of band
	// commands to workaround commands in progress.  But
	// for now, just reset several times and not check
	// return codes.

	if (cleanup_gwfd != GW_DEVT_INVALID) {
		gw_reset(cleanup_gwfd);
		gw_reset(cleanup_gwfd);
		gw_reset(cleanup_gwfd);
	}
}


#if defined(WIN64) || defined(WIN32)

BOOL WINAPI
handler(DWORD fdwCtrlType)
{
	if (fdwCtrlType == CTRL_C_EVENT &&
	    cmd_settings.menu_intr_enabled &&
	    reading_floppy && !menu_requested) {
		menu_requested = true;
		return TRUE;
	}

	if (reading_floppy && !exit_requested) {
		exit_requested = true;
		return TRUE;
	}

	if (cleanup_gwfd != GW_DEVT_INVALID)
		gw_reset_async(cleanup_gwfd);
	return FALSE;
}

#else

void
handler(int sig)
{
	if (sig == SIGINT &&
	    cmd_settings.menu_intr_enabled &&
	    reading_floppy && !menu_requested) {
		menu_requested = true;
		return;
	}

	if (reading_floppy && !exit_requested) {
		exit_requested = true;
		return;
	}

	struct sigaction sa_dfl = { .sa_handler = SIG_DFL };
	sigaction(sig, &sa_dfl, NULL);

	if (cleanup_gwfd != GW_DEVT_INVALID)
		gw_reset_async(cleanup_gwfd);
	raise(sig);
}

#endif


int
main(int argc, char **argv)
{
#if defined(WIN64) || defined(WIN32)
	const char *slash = strrchr(argv[0], '\\');
#else
	const char *slash = strrchr(argv[0], '/');
#endif
	const char *pgm   = slash ? slash + 1 : argv[0];

	if (!msg_error_prefix(pgm)) {
		msg_fatal("Failure to allocate memory for message prefix.\n");
	}

	if (atexit(cleanup))
		msg_fatal("Can't establish atexit() call.\n");

	bool		noconfig = false;
	const char	*cfgpath = cfg_scan_argv(argc, argv, &noconfig);

	if (!noconfig) {
		if (!cfgpath)
			cfgpath = cfg_default_path();

		if (cfgpath) {
			char	**cargv;
			int	cargc = cfg_load_argv(cfgpath, "gw2dmk",
						      cmd_long_args, &cargv);

			if (cargc > 1)
				parse_args(cargc, cargv, pgm, &cmd_settings,
					   cfgpath);
		}
	}

	parse_args(argc, argv, pgm, &cmd_settings, NULL);

	msg(MSG_TSUMMARY, "%s version: %s\n", pgm, version);
	msg(MSG_ERRORS, "Command line:");

	for (int i = 0; i < argc; ++i)
		msg(MSG_ERRORS, " %s", argv[i]);
	msg(MSG_ERRORS, "\n");

	/*
	 * Ensure DMK file doesn't yet exist if force writing not active.
	 */

	if (!cmd_settings.forcewrite &&
	    access(cmd_settings.dmkfile, F_OK) == 0) {
		msg_fatal("DMK file '%s' exists.\n"
		"    (Use the --force option if you want to ignore this "
		"check.\n", cmd_settings.dmkfile);
	}

	/*
	 * Stop spinning the drive when handling fatal signals
	 * XXX Is this even needed for GW with its motor timeout?
	 */

#if defined(WIN64) || defined(WIN32)
	if (!SetConsoleCtrlHandler(handler, TRUE))
		msg_fatal("SetConsoleCtrlHandler() failed.\n");
#else
	int sigs[] = { SIGHUP, SIGINT, SIGQUIT, SIGPIPE, SIGTERM };
	struct sigaction sa_def = { .sa_handler = handler,
				    .sa_flags = SA_RESETHAND };
	struct sigaction sa_int = { .sa_handler = handler };

	for (int s = 0; s < COUNT_OF(sigs); ++s) {
		const struct sigaction *sa_hndlr =
				(sigs[s] == SIGINT) ? &sa_int : &sa_def;

		if (sigaction(sigs[s], sa_hndlr, 0) == -1)
			msg_fatal("sigaction failed for signal %d.\n", sigs[s]);
	}
#endif

	/*
	 * GW info and media detection initialization.
	 */

	struct gw_info	gw_info;
	const char	*sdev = NULL;

	if (cmd_settings.replayfile) {
		if (gw_replay_start(cmd_settings.replayfile))
			msg_fatal("Failed to parse replay log '%s'.\n",
				  cmd_settings.replayfile);

		msg(MSG_NORMAL, "Replaying '%s'.\n", cmd_settings.replayfile);

		cmd_settings.fdd.gwfd = GW_REPLAY_DEVT;
	} else {
		cmd_settings.fdd.gwfd = gw_find_open_gw(
					cmd_settings.fdd.device,
					cmd_settings.fdd.serial,
					cmd_settings.device_list, &sdev);

		if (cmd_settings.fdd.gwfd == GW_DEVT_INVALID)
			exit(EXIT_FAILURE);
	}

	cmd_settings.fdd.gwfd = gw_init_gw(&cmd_settings.fdd, &gw_info,
					   cmd_settings.reset_on_init);

	if (cmd_settings.fdd.gwfd == GW_DEVT_INVALID)
		msg_fatal("Failed to find or initialize Greaseweazle.\n");

	cleanup_gwfd = cmd_settings.fdd.gwfd;

	if (cmd_settings.fdd.drive == -1) {
		if (cmd_settings.replayfile)
			cmd_settings.fdd.drive = 0;
		else if (gw_detect_drive(&cmd_settings.fdd, false))
			exit(EXIT_FAILURE);
	}

	/*
	 * Detect drive kind and characteristics.
	 */

	struct histo_analysis	ha;
	bool			have_ha = false;

	if (cmd_settings.fdd.kind == -1) {
		gw_detect_drive_kind(&cmd_settings.fdd, &gw_info, &ha);
		have_ha = true;
	} else {
		if (cmd_settings.fdd.densel == DS_NOTSET)
			cmd_settings.fdd.densel =
					kind2densel(cmd_settings.fdd.kind);

		if (gw_setdrive(cmd_settings.fdd.gwfd, cmd_settings.fdd.drive,
				cmd_settings.fdd.densel) != ACK_OKAY) {
			msg_fatal("Failed to select and start drive.\n");
		}
	}

	struct gw_media_encoding	*gme = &cmd_settings.gme;

	if (cmd_settings.use_histo) {
		if (!have_ha) {
			struct histogram	histo;

			histo_init(0, 0, 1, gw_info.sample_freq,
				   TICKS_PER_BUCKET, &histo);

			gw_get_histo_analysis(cmd_settings.fdd.gwfd, &histo,
					      &ha);
		}

		media_encoding_init_from_histo(gme, &ha,
					       gw_info.sample_freq);

		if (gme->fmthresh == 0)
			msg_fatal("No data collected for histogram.\n");
	} else {
		media_encoding_init(gme, gw_info.sample_freq,
				    (double[]){ 4.0 * 300.0/360.0, 4.0,
				    2.0, 2.0 }[cmd_settings.fdd.kind-1]);
	}

	gme->postcomp = cmd_settings.usr_postcomp;

	msg(MSG_TSUMMARY, "Thresholds");
	if (cmd_settings.use_histo)
		msg(MSG_TSUMMARY, " from histogram");
	msg(MSG_TSUMMARY, ": FM = %d, MFM = {%d,%d}\n",
			  gme->fmthresh,
			  gme->mfmthresh1,
			  gme->mfmthresh2);

	if (cmd_settings.fdd.sides == -1) {
		gw_detect_sides(&cmd_settings.fdd, &gw_info);
		cmd_settings.guess_sides = true;
		msg(MSG_NORMAL, "Detected side 1 %sformatted\n",
			cmd_settings.fdd.sides == 1 ? "not " : "");
	}

	if (cmd_settings.fdd.steps == -1) {
		cmd_settings.fdd.steps = (cmd_settings.fdd.kind == 1) ? 2 : 1;
		cmd_settings.guess_steps = true;
	}

	if (cmd_settings.fdd.tracks == -1) {
		cmd_settings.fdd.tracks =
					GW_MAX_TRACKS / cmd_settings.fdd.steps;
		cmd_settings.guess_tracks = true;
	}

	/*
	 * If given, override thresholds.
	 */

	if (cmd_settings.usr_fmthresh != -1) {
		int	old_fmthr = cmd_settings.gme.fmthresh;

		cmd_settings.gme.fmthresh = cmd_settings.usr_fmthresh;

		msg(MSG_TSUMMARY, "Overriding FM threshold: was %d, now %d\n",
		    old_fmthr, cmd_settings.gme.fmthresh);
	}

	if (cmd_settings.usr_mfmthresh1 != -1 ||
	    cmd_settings.usr_mfmthresh2 != -1) {
		int	old_mfmthr1 = cmd_settings.gme.mfmthresh1;
		int	old_mfmthr2 = cmd_settings.gme.mfmthresh2;

		if (cmd_settings.usr_mfmthresh1 != -1) {
			cmd_settings.gme.mfmthresh1 =
				cmd_settings.usr_mfmthresh1;
		}

		if (cmd_settings.usr_mfmthresh2 != -1) {
			cmd_settings.gme.mfmthresh2 =
				cmd_settings.usr_mfmthresh2;
		}

		msg(MSG_TSUMMARY, "Overriding MFM thresholds: were [%d, %d], "
		    "now [%d, %d]\n", old_mfmthr1, old_mfmthr2,
		    cmd_settings.gme.mfmthresh1, cmd_settings.gme.mfmthresh2);
	}

	/*
	 * Read the disk into memory and make a DMK from it.
	 * "dmkf" can't be on the stack because MSW doesn't like it.
	 */

	struct dmk_file *dmkf = malloc(sizeof(struct dmk_file));

	if (!dmkf)
		msg_fatal("Malloc of dmkf failed.\n");

	gw2dmk(&cmd_settings, &gw_info, dmkf);

	/*
	 * Optimize the DMK if needed and save it.  The track length was
	 * settled before reading; only shortening it to fit is left.
	 */

	if (cmd_settings.dmkopt && !cmd_settings.usr_dmktracklen) {
		uint16_t	old_tracklen = dmkf->header.tracklen;

		dmkf->header.tracklen = dmk_track_length_optimal(dmkf);

		msg(MSG_ERRORS, "DMK track length optimized from %d "
				"to %d.\n", old_tracklen,
				dmkf->header.tracklen);
	}

	msg(MSG_NORMAL, "Writing DMK...");
	msg_scrn_flush();

	FILE *dmkfp = fopenwx(cmd_settings.dmkfile, !cmd_settings.forcewrite);

	if (!dmkfp) {
		msg_fatal("Failed to open DMK file '%s'%s: %s (%d)\n",
			  cmd_settings.dmkfile,
			  cmd_settings.forcewrite ? " " : " exclusively",
			  strerror(errno), errno);
	}

	if (dmk2fp(dmkf, dmkfp) != 0) {
		msg_fatal("Failed to write DMK file '%s': %s (%d)\n",
			  cmd_settings.dmkfile, strerror(errno), errno);
	}

	if (fclose(dmkfp) == EOF) {
		msg_fatal("Failed to close DMK file '%s': %s (%d)\n",
			  cmd_settings.dmkfile, strerror(errno), errno);
	}

	msg(MSG_NORMAL, "done!\n");

	free(dmkf);

	/*
	 * Finish up and close out.
	 */

	if (gw_unsetdrive(cmd_settings.fdd.gwfd, cmd_settings.fdd.drive) !=
	    ACK_OKAY) {
		msg_error("Failed to stop and deselect drive.\n");
	}

	if (gw_close(cmd_settings.fdd.gwfd)) {
		msg_fatal("Failed to close Greaseweazle device: %s (%d)\n",
			  strerror(errno), errno);
	}

	cleanup_gwfd = GW_DEVT_INVALID;

	gw_replay_finish();

#if defined(WIN64) || defined(WIN32)
	free((char *)cmd_settings.fdd.device);
#endif

	if (msg_fclose() == EOF) {
		msg_fatal("Failed to close message logging: %s (%d)\n",
			  strerror(errno), errno);
	}

	free((char *)cmd_settings.logfile);

	return EXIT_SUCCESS;
}
