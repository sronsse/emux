#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <cdio/cdio.h>
#include <cdio/logging.h>
#include <cdio/util.h>
#include <cdrom.h>
#include <log.h>
#include <util.h>

static bool libcdio_init(struct cdrom_frontend *fe, char *source);
static void libcdio_deinit(struct cdrom_frontend *fe);
static struct msf libcdio_get_msf_from_sector(struct cdrom_frontend *fe, int s);
static struct msf libcdio_get_msf_from_track(struct cdrom_frontend *fe, int t);
static int libcdio_get_sect_from_msf(struct cdrom_frontend *, struct msf *);
static int libcdio_get_track_from_sector(struct cdrom_frontend *fe, int sector);
static int libcdio_get_first_track_num(struct cdrom_frontend *fe);
static int libcdio_get_last_track_num(struct cdrom_frontend *fe);
static bool libcdio_read_sector(struct cdrom_frontend *fe, void *buf, int sect,
	enum cdrom_read_mode read_mode);
static void libcdio_log(cdio_log_level_t level, const char *message);

struct cdio_data {
	CdIo_t *cdio;
	int *sbi_sectors;
	size_t sbi_count;
};

void libcdio_log(cdio_log_level_t level, const char *message)
{
	/* Print libcdio's message based on log level */
	switch (level) {
	case CDIO_LOG_DEBUG:
		LOG_D("cdio: %s\n", message);
		break;
	case CDIO_LOG_INFO:
		LOG_I("cdio: %s\n", message);
		break;
	case CDIO_LOG_WARN:
		LOG_W("cdio: %s\n", message);
		break;
	case CDIO_LOG_ERROR:
	case CDIO_LOG_ASSERT:
	default:
		LOG_E("cdio: %s\n", message);
		break;
	}
}

struct msf libcdio_get_msf_from_sector(struct cdrom_frontend *UNUSED(fe), int s)
{
	struct msf msf;
	msf_t v;

	/* Convert logical sector number and return filled MSF structure */
	cdio_lsn_to_msf(s, &v);
	msf.m = cdio_from_bcd8(v.m);
	msf.s = cdio_from_bcd8(v.s);
	msf.f = cdio_from_bcd8(v.f);
	return msf;
}

struct msf libcdio_get_msf_from_track(struct cdrom_frontend *fe, int track)
{
	struct cdio_data *data = fe->priv_data;
	struct msf msf;
	msf_t v;

	/* Convert track number and return filled MSF structure */
	cdio_get_track_msf(data->cdio, track, &v);
	msf.m = cdio_from_bcd8(v.m);
	msf.s = cdio_from_bcd8(v.s);
	msf.f = cdio_from_bcd8(v.f);
	return msf;
}


int libcdio_get_sect_from_msf(struct cdrom_frontend *UNUSED(fe), struct msf *v)
{
	msf_t msf;
	lsn_t lsn;

	/* Convert MSF value and return logical sector number */
	msf.m = cdio_to_bcd8(v->m);
	msf.s = cdio_to_bcd8(v->s);
	msf.f = cdio_to_bcd8(v->f);
	lsn = cdio_msf_to_lsn(&msf);
	return lsn;
}

int libcdio_get_track_from_sector(struct cdrom_frontend *fe, int sect)
{
	struct cdio_data *data = fe->priv_data;
	int track;

	/* Get track number from logical sector number and return it */
	track = cdio_get_track(data->cdio, sect);
	return track;
}

static bool libcdio_get_track_pregap(struct cdrom_frontend *fe, int track,
	int *sector)
{
	struct cdio_data *data = fe->priv_data;
	lsn_t pregap = cdio_get_track_pregap_lsn(data->cdio, track);

	if (pregap == CDIO_INVALID_LSN)
		return false;

	*sector = pregap;
	return true;
}

int libcdio_get_first_track_num(struct cdrom_frontend *fe)
{
	struct cdio_data *data = fe->priv_data;
	track_t track;

	/* Get first track number and return it */
	track = cdio_get_first_track_num(data->cdio);
	return track;
}

int libcdio_get_last_track_num(struct cdrom_frontend *fe)
{
	struct cdio_data *data = fe->priv_data;
	track_t track;

	/* Get last track number and return it */
	track = cdio_get_last_track_num(data->cdio);
	return track;
}

bool libcdio_read_sector(struct cdrom_frontend *fe, void *buf, int sect,
	enum cdrom_read_mode read_mode)
{
	struct cdio_data *data = fe->priv_data;
	cdio_read_mode_t mode;

	/* Adapt read mode */
	switch (read_mode) {
	case CDROM_READ_MODE_AUDIO:
		mode = CDIO_READ_MODE_AUDIO;
		break;
	case CDROM_READ_MODE_M1F1:
		mode = CDIO_READ_MODE_M1F1;
		break;
	case CDROM_READ_MODE_M1F2:
		mode = CDIO_READ_MODE_M1F2;
		break;
	case CDROM_READ_MODE_M2F1:
		mode = CDIO_READ_MODE_M2F1;
		break;
	case CDROM_READ_MODE_M2F2:
	default:
		mode = CDIO_READ_MODE_M2F2;
		break;
	}

	/* Read requested sector based on mode */
	if (cdio_read_sector(data->cdio, buf, sect, mode)) {
		LOG_E("cdio: could not read sector %u!\n", sect);
		return false;
	}

	/* Return read success */
	return true;
}


static int sbi_sector_compare(const void *a, const void *b)
{
	int l = *(const int *)a;
	int r = *(const int *)b;

	return (l > r) - (l < r);
}

static bool sbi_is_bcd(unsigned char value)
{
	return (value >> 4) < 10 && (value & 15) < 10;
}

static void libcdio_load_sbi(struct cdio_data *data, const char *source)
{
	unsigned char header[4], payload[10];
	const char *suffix;
	char *path;
	FILE *file;
	size_t stem, count = 0, capacity = 0, n;
	int *sectors = NULL;

	if (!source)
		return;
	suffix = strrchr(source, '.');
	if (!suffix || (strchr(suffix, '/') != NULL))
		return;
	stem = suffix - source;
	path = malloc(stem + sizeof(".sbi"));
	if (!path)
		return;
	memcpy(path, source, stem);
	memcpy(path + stem, ".sbi", sizeof(".sbi"));
	file = fopen(path, "rb");
	if (!file) {
		if (errno != ENOENT)
			LOG_W("cdio: could not open SubQ sidecar \"%s\"!\n", path);
		free(path);
		return;
	}

	if (fread(header, 1, sizeof(header), file) != sizeof(header) ||
	    memcmp(header, "SBI\0", sizeof(header)))
		goto bad_file;
	while ((n = fread(header, 1, sizeof(header), file)) != 0) {
		size_t size;
		int sector;

		if (n != sizeof(header) || !sbi_is_bcd(header[0]) ||
		    !sbi_is_bcd(header[1]) || !sbi_is_bcd(header[2]) ||
		    header[1] >= 0x60 || header[2] >= 0x75)
			goto bad_file;
		switch (header[3]) {
		case 1: size = 10; break;
		case 2:
		case 3: size = 3; break;
		default: goto bad_file;
		}
		if (fread(payload, 1, size, file) != size)
			goto bad_file;
		/* SBI records mark invalid SubQ checksums. The alternate bytes
		 * are not latched by the emulated drive. */
		sector = (cdio_from_bcd8(header[0]) * 60 +
			cdio_from_bcd8(header[1])) * 75 +
			cdio_from_bcd8(header[2]) - 150;
		if (count == capacity) {
			int *next;

			/* There are under 450,000 distinct LSNs in the BCD
			 * address range; limit allocation for malformed files. */
			if (capacity >= 524288)
				goto bad_file;
			capacity = capacity ? capacity * 2 : 32;
			next = realloc(sectors, capacity * sizeof(*sectors));
			if (!next)
				goto bad_file;
			sectors = next;
		}
		sectors[count++] = sector;
	}
	if (ferror(file))
		goto bad_file;
	if (count)
		qsort(sectors, count, sizeof(*sectors), sbi_sector_compare);
	data->sbi_sectors = sectors;
	data->sbi_count = count;
	LOG_I("cdio: loaded %zu invalid SubQ positions from \"%s\"\n", count, path);
	goto done;

bad_file:
	LOG_W("cdio: ignoring invalid SubQ sidecar \"%s\"!\n", path);
	free(sectors);
done:
	fclose(file);
	free(path);
}

static bool libcdio_subq_bad_crc(struct cdrom_frontend *fe, int sector)
{
	struct cdio_data *data = fe->priv_data;

	return data->sbi_count && bsearch(&sector, data->sbi_sectors,
		data->sbi_count, sizeof(*data->sbi_sectors), sbi_sector_compare);
}

bool libcdio_init(struct cdrom_frontend *fe, char *source)
{
	struct cdio_data *data;

	/* Allocate private data */
	data = calloc(1, sizeof(struct cdio_data));
	fe->priv_data = data;

	/* Set libcdio log level to ours */
	switch (log_level) {
	case LOG_DEBUG:
		cdio_loglevel_default = CDIO_LOG_DEBUG;
		break;
	case LOG_INFO:
		cdio_loglevel_default = CDIO_LOG_INFO;
		break;
	case LOG_WARNING:
		cdio_loglevel_default = CDIO_LOG_WARN;
		break;
	case LOG_ERROR:
	default:
		cdio_loglevel_default = CDIO_LOG_ERROR;
		break;
	}

	/* Install custom log handler */
	cdio_log_set_handler(libcdio_log);

	/* Open instance */
	data->cdio = cdio_open(source, DRIVER_UNKNOWN);
	if (!data->cdio) {
		LOG_E("cdio: could not open source \"%s\"!\n", source);
		free(data);
		return false;
	}

	libcdio_load_sbi(data, source);
	return true;
}

void libcdio_deinit(struct cdrom_frontend *fe)
{
	struct cdio_data *data = fe->priv_data;
	cdio_destroy(data->cdio);
	free(data->sbi_sectors);
	free(data);
}

CDROM_START(cdio)
	.init = libcdio_init,
	.get_msf_from_sector = libcdio_get_msf_from_sector,
	.get_msf_from_track = libcdio_get_msf_from_track,
	.get_sector_from_msf = libcdio_get_sect_from_msf,
	.get_track_from_sector = libcdio_get_track_from_sector,
	.get_track_pregap = libcdio_get_track_pregap,
	.get_first_track_num = libcdio_get_first_track_num,
	.get_last_track_num = libcdio_get_last_track_num,
	.read_sector = libcdio_read_sector,
	.subq_bad_crc = libcdio_subq_bad_crc,
	.deinit = libcdio_deinit
CDROM_END

