/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// A set loaded as MAME loads it: each region made and filled, each file found in the set's zip or its
// parent's (a split set's clone holds only the files that differ), or for a board with ROMs of its own
// (the I/O board) in that board's zip, and spread over its region.

// miniz reads the zips' directories and their stored files; zlib inflates the deflated ones, faster.
// Without this miniz.h would make zlib's names (inflate, crc32, z_stream) its own.
#define MINIZ_NO_ZLIB_COMPATIBLE_NAMES

#include "sets.h"
#include "crc32.h"
#include "miniz.h"

#include <zlib.h>

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

// The CRC-32 of a name in lower case, as tools/mksets.py keeps names.
static uint32_t nameCrc(const char* name, size_t n) {
	char lower[256];
	if (n > sizeof(lower)) {
		return 0;
	}
	for (size_t i = 0; i < n; i++) {
		lower[i] = (char) tolower((unsigned char) name[i]);
	}
	return arqCrc32(lower, n);
}

// A file's name without its folders, and its length without ".zip".
static const char* baseName(const char* path, size_t* length) {
	const char* slash = strrchr(path, '/');
	const char* base = slash ? slash + 1 : path;
	size_t n = strlen(base);
	if (n > 4 && !strcasecmp(base + n - 4, ".zip")) {
		n -= 4;
	}
	*length = n;
	return base;
}

const struct MdlSet* mdlSetByName(const char* path) {
	size_t n;
	const char* base = baseName(path, &n);
	uint32_t const crc = nameCrc(base, n);
	for (size_t i = 0; i < sizeof(mdlSets) / sizeof(mdlSets[0]); i++) {
		if (mdlSets[i].name == crc) {
			return &mdlSets[i];
		}
	}
	return NULL;
}

const char* mdlBoardName(int board) {
	switch (board) {
	case MDL_MODEL1: return "Model 1";
	case MDL_MODEL2O: return "Model 2";
	case MDL_MODEL2A: return "Model 2A-CRX";
	case MDL_MODEL2B: return "Model 2B-CRX";
	case MDL_MODEL2C: return "Model 2C-CRX";
	case MDL_MODEL3_10: return "Model 3 Step 1.0";
	case MDL_MODEL3_15: return "Model 3 Step 1.5";
	case MDL_MODEL3_20: return "Model 3 Step 2.0";
	case MDL_MODEL3_21: return "Model 3 Step 2.1";
	case MDL_NAMCO21: return "Namco System 21";
	default: return "an unknown board";
	}
}

// ---- Zips

struct Zip {
	FILE* file;
	mz_zip_archive zip;
	bool open;
};

static size_t zipRead(void* opaque, mz_uint64 offset, void* buffer, size_t n) {
	FILE* f = opaque;
	if (fseeko(f, (off_t) offset, SEEK_SET)) {
		return 0;
	}
	return fread(buffer, 1, n, f);
}

// A deflated file of the zip through zlib, its data read a piece at a time from after its local
// header. False when it can't be, or when it isn't the size or the CRC-32 the directory gives.
static bool zipInflate(struct Zip* z, const mz_zip_archive_file_stat* st, uint8_t* data, uint32_t size) {
	uint8_t header[30];
	if (zipRead(z->file, st->m_local_header_ofs, header, sizeof(header)) != sizeof(header) ||
		(header[0] | header[1] << 8 | header[2] << 16 | (uint32_t) header[3] << 24) != 0x04034b50) {
		return false;
	}
	mz_uint64 offset = st->m_local_header_ofs + sizeof(header) + (header[26] | header[27] << 8) + (header[28] | header[29] << 8);
	mz_uint64 left = st->m_comp_size;
	z_stream stream;
	memset(&stream, 0, sizeof(stream));
	if (inflateInit2(&stream, -MAX_WBITS) != Z_OK) {
		return false;
	}
	enum { PIECE = 1 << 18 };
	uint8_t* const piece = malloc(PIECE);
	stream.next_out = data;
	stream.avail_out = size;
	int result = piece ? Z_OK : Z_MEM_ERROR;
	while (result == Z_OK && left) {
		size_t const n = left < PIECE ? (size_t) left : PIECE;
		if (zipRead(z->file, offset, piece, n) != n) {
			result = Z_DATA_ERROR;
			break;
		}
		offset += n;
		left -= n;
		stream.next_in = piece;
		stream.avail_in = (uInt) n;
		while (result == Z_OK && stream.avail_in) {
			result = inflate(&stream, Z_NO_FLUSH);
			if (result == Z_OK && !stream.avail_out && stream.avail_in) {
				result = Z_DATA_ERROR;  // more than the file's size
			}
		}
	}
	bool const ok = result == Z_STREAM_END && stream.total_out == size && crc32(0, data, size) == st->m_crc32;
	inflateEnd(&stream);
	free(piece);
	return ok;
}

// A file of the zip, unpacked into data (size bytes, the directory's size for it).
static bool zipExtract(struct Zip* z, int index, uint8_t* data, uint32_t size) {
	mz_zip_archive_file_stat st;
	if (mz_zip_reader_file_stat(&z->zip, (mz_uint) index, &st) && st.m_method == MZ_DEFLATED && st.m_uncomp_size == size &&
		!st.m_is_encrypted) {
		return zipInflate(z, &st, data, size);
	}
	return mz_zip_reader_extract_to_mem(&z->zip, (mz_uint) index, data, size, 0);
}

static bool zipOpen(struct Zip* z, const char* path) {
	memset(z, 0, sizeof(*z));
	z->file = fopen(path, "rb");
	if (!z->file) {
		return false;
	}
	fseeko(z->file, 0, SEEK_END);
	off_t const size = ftello(z->file);
	z->zip.m_pRead = zipRead;
	z->zip.m_pIO_opaque = z->file;
	if (size <= 0 || !mz_zip_reader_init(&z->zip, (mz_uint64) size, 0)) {
		fclose(z->file);
		z->file = NULL;
		return false;
	}
	z->open = true;
	return true;
}

static void zipClose(struct Zip* z) {
	if (z->open) {
		mz_zip_reader_end(&z->zip);
	}
	if (z->file) {
		fclose(z->file);
	}
	memset(z, 0, sizeof(*z));
}

// The member with this CRC and size, or else with this name's CRC and size (byNameOnly set), -1 for none.
// Older dumps MAME has since repaired, put right as they load: the file's CRC, the CRC it should have, and
// the 32-bit words (little-endian, at byte offsets) that differ. The TGP program 315-5711 had two bits
// set that shouldn't be (MAME pull request 15649, in 0.289): a branch into the middle of a routine's
// setup, and a loop adding 2 to every result of a collision test, so that it never hit.
static const struct {
	uint32_t crc, fixedCrc;
	struct {
		uint32_t offset, from, to;
	} words[2];
} repairs[] = {
	{0xc5ddb8fc, 0x6a21f304, {{0x22c, 0xbf60059e, 0xbf60059c}, {0x19f8, 0x39000002, 0x39000000}}},
};

// Repairs a file of an older dump that the set expects as crc; true if it did.
static bool repair(uint8_t* data, uint32_t size, uint32_t crc) {
	for (size_t r = 0; r < sizeof(repairs) / sizeof(repairs[0]); r++) {
		if (repairs[r].fixedCrc != crc || arqCrc32(data, size) != repairs[r].crc) {
			continue;
		}
		for (size_t w = 0; w < sizeof(repairs[r].words) / sizeof(repairs[r].words[0]); w++) {
			uint32_t const at = repairs[r].words[w].offset, to = repairs[r].words[w].to;
			if (at + 4 <= size) {
				data[at] = (uint8_t) to;
				data[at + 1] = (uint8_t) (to >> 8);
				data[at + 2] = (uint8_t) (to >> 16);
				data[at + 3] = (uint8_t) (to >> 24);
			}
		}
		return arqCrc32(data, size) == crc;
	}
	return false;
}

static int zipFind(struct Zip* z, uint32_t crc, uint32_t name, uint32_t size, bool* byNameOnly) {
	if (!z->open) {
		return -1;
	}
	mz_uint const count = mz_zip_reader_get_num_files(&z->zip);
	int named = -1;
	for (mz_uint i = 0; i < count; i++) {
		mz_zip_archive_file_stat st;
		if (!mz_zip_reader_file_stat(&z->zip, i, &st) || st.m_is_directory || st.m_uncomp_size != size) {
			continue;
		}
		if (st.m_crc32 == crc) {
			*byNameOnly = false;
			return (int) i;
		}
		const char* slash = strrchr(st.m_filename, '/');
		const char* base = slash ? slash + 1 : st.m_filename;
		if (named < 0 && nameCrc(base, strlen(base)) == name) {
			named = (int) i;
		}
	}
	*byNameOnly = named >= 0;
	return named;
}

// The zip in folder whose name (without .zip, any case) has this CRC, written to path.
static bool findZip(const char* folder, uint32_t crc, char* path, size_t size) {
	DIR* d = opendir(folder);
	if (!d) {
		return false;
	}
	bool found = false;
	struct dirent* e;
	while (!found && (e = readdir(d))) {
		size_t n = strlen(e->d_name);
		if (n > 4 && !strcasecmp(e->d_name + n - 4, ".zip") && nameCrc(e->d_name, n - 4) == crc) {
			snprintf(path, size, "%s/%s", folder, e->d_name);
			found = true;
		}
	}
	closedir(d);
	return found;
}

// ---- Loading

// A file's bytes spread over its region, `group` at a time with `skip` passed over after each.
static void spread(struct MdlRegionData* r, const struct MdlStep* s, const uint8_t* data) {
	uint32_t at = s->offset;
	uint32_t const group = s->group ? s->group : 1;
	for (uint32_t i = 0; i < s->length; i += group) {
		for (uint32_t j = 0; j < group && i + j < s->length; j++) {
			uint32_t const from = i + ((s->flags & MDL_ROM_SWAP) ? group - 1 - j : j);
			if (at + j < r->size && from < s->length) {
				r->data[at + j] = data[from];
			}
		}
		at += group + s->skip;
	}
}

void mdlGameFree(struct MdlGame* g) {
	for (int i = 0; i < MDL_REGIONS; i++) {
		free(g->region[i].data);
	}
	memset(g, 0, sizeof(*g));
}

bool mdlGameLoad(struct MdlGame* g, const char* path) {
	memset(g, 0, sizeof(*g));
	g->set = mdlSetByName(path);
	if (!g->set) {
		snprintf(g->problem, sizeof(g->problem), "this zip's name isn't one of the Model 1 sets arqMDL knows (it knows them by their MAME 0.289 names)");
		return false;
	}
	// The set's zip, its parent's, and the zip of the board whose files are being loaded.
	enum { ZIPS = 3 };
	struct Zip zip[ZIPS];
	memset(zip, 0, sizeof(zip));
	if (!zipOpen(&zip[0], path)) {
		snprintf(g->problem, sizeof(g->problem), "the zip couldn't be read");
		return false;
	}
	char folder[4096], other[4096 + 256];
	snprintf(folder, sizeof(folder), "%s", path);
	char* slash = strrchr(folder, '/');
	if (slash) {
		*slash = 0;
	} else {
		snprintf(folder, sizeof(folder), ".");
	}
	if (g->set->parent && findZip(folder, g->set->parent, other, sizeof(other))) {
		zipOpen(&zip[1], other);
	}
	const char* device = NULL;  // the board whose files are being loaded, if one's are
	char missingDevices[64] = "";
	int missing = 0;
	char missingList[256] = "";
	uint8_t* buffer = NULL;
	size_t bufferSize = 0;
	struct MdlRegionData* region = NULL;
	uint32_t fileSize = 0;  // the size of the last file loaded, which a reload loads again
	for (unsigned i = 0; i < g->set->count; i++) {
		const struct MdlStep* s = &mdlSteps[g->set->first + i];
		if (s->op == MDL_STEP_ZIP) {
			zipClose(&zip[2]);
			device = mdlDeviceZips[s->region];
			if (findZip(folder, s->name, other, sizeof(other))) {
				zipOpen(&zip[2], other);
			}
			continue;
		}
		if (s->op == MDL_STEP_REGION) {
			region = &g->region[s->region];
			free(region->data);
			region->data = malloc(s->length ? s->length : 1);
			region->size = s->length;
			if (!region->data) {
				snprintf(g->problem, sizeof(g->problem), "out of memory");
				missing = -1;
				break;
			}
			memset(region->data, s->flags, s->length);
			continue;
		}
		if (s->op == MDL_STEP_KEY) {
			g->key5881 = s->crc;
			continue;
		}
		if (s->op == MDL_STEP_COPY) {
			struct MdlRegionData const* from = &g->region[s->name];
			if (!region || !from->data || s->crc + s->length > from->size || s->offset + s->length > region->size) {
				snprintf(g->problem, sizeof(g->problem), "the set's table copies outside a region");
				missing = -1;
				break;
			}
			memmove(region->data + s->offset, from->data + s->crc, s->length);
			continue;
		}
		if (s->flags & MDL_ROM_NODUMP) {
			continue;
		}
		// A reload can take only the file's start, so the file is found by its own size, not the step's.
		if (!(s->flags & MDL_ROM_RELOAD)) {
			fileSize = s->length;
		}
		if (s->length > fileSize) {
			snprintf(g->problem, sizeof(g->problem), "the set's table reloads more of a file than there is");
			missing = -1;
			break;
		}
		int found = -1, in = 0;
		bool byNameOnly = false;
		// By CRC in either zip first; by name only if no zip has the CRC.
		for (int z = 0; z < ZIPS && found < 0; z++) {
			int const at = zipFind(&zip[z], s->crc, s->name, fileSize, &byNameOnly);
			if (at >= 0 && !byNameOnly) {
				found = at;
				in = z;
			}
		}
		for (int z = 0; z < ZIPS && found < 0; z++) {
			int const at = zipFind(&zip[z], s->crc, s->name, fileSize, &byNameOnly);
			if (at >= 0) {
				found = at;
				in = z;
				g->renamed += !(s->flags & MDL_ROM_RELOAD);
			}
		}
		if (found < 0) {
			if (device && !zip[2].open && !strstr(missingDevices, device) && strlen(missingDevices) + strlen(device) < sizeof(missingDevices) - 8) {
				strcat(missingDevices, *missingDevices ? ", " : "");
				strcat(missingDevices, device);
				strcat(missingDevices, ".zip");
			}
			missing++;
			char one[32];
			snprintf(one, sizeof(one), "%s%08x (%u KB)", missing > 1 ? ", " : "", s->crc, fileSize / 1024);
			if (strlen(missingList) + strlen(one) < sizeof(missingList) - 4) {
				strcat(missingList, one);
			}
			continue;
		}
		if (bufferSize < fileSize) {
			free(buffer);
			buffer = malloc(fileSize);
			bufferSize = buffer ? fileSize : 0;
		}
		if (!buffer || !zipExtract(&zip[in], found, buffer, fileSize)) {
			snprintf(g->problem, sizeof(g->problem), "a file in the zip couldn't be unpacked");
			missing = -1;
			break;
		}
		if ((s->flags & MDL_ROM_BADDUMP) && !(s->flags & MDL_ROM_RELOAD)) {
			g->badDumps++;
		}
		if (byNameOnly && !(s->flags & MDL_ROM_RELOAD) && repair(buffer, fileSize, s->crc)) {
			g->renamed--;  // now the file MAME 0.289 has
		}
		spread(region, s, buffer);
	}
	free(buffer);
	bool const parentFound = zip[1].open;
	for (int z = 0; z < ZIPS; z++) {
		zipClose(&zip[z]);
	}
	if (missing) {
		if (missing > 0) {
			snprintf(g->problem, sizeof(g->problem), "%d of the set's files %s missing (by CRC: %s)%s%s%s", missing, missing == 1 ? "is" : "are",
				missingList, g->set->parent && !parentFound ? "; its parent's zip wasn't found beside it" : "",
				*missingDevices ? "; the I/O board's BIOS is in a zip of its own, not found beside it: " : "", missingDevices);
		}
		struct MdlGame keep = *g;
		mdlGameFree(g);
		g->set = keep.set;
		memcpy(g->problem, keep.problem, sizeof(g->problem));
		return false;
	}
	if (g->renamed) {
		snprintf(g->problem, sizeof(g->problem), "%d file%s found by name, with a CRC other than MAME 0.289's", g->renamed, g->renamed == 1 ? "" : "s");
	}
	return true;
}
