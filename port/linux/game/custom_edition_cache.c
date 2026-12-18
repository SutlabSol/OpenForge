/*
CUSTOM_EDITION_CACHE.C

Halo Custom Edition caches in the native builds' cache file loader
(custom_edition_cache.h). The loader runs only Xbox caches of this build;
without this unit it rejects a Custom Edition cache as "an old version".
OpenSauce caches are refused (cache_file_formats.c), and ".yelo" files are
never looked for.

With the game.custom_edition setting on (the platform then reserves the
Custom Edition tag cache, port/linux/src/xbox_memory.c), a Custom Edition
map is loaded instead: it is read in place rather than copied to the cache
partition, and its tags go to 0x40440000 through cache_file_formats.c, which
also converts what only needs their bytes changed. custom_edition_bitmaps.c
and custom_edition_geometry.c convert the rest with the game's own
functions.
Every read the game makes of the map (structure BSPs, bitmap pixels, sound
samples) is served from the map, bitmaps.map or sounds.map according to
where its offset falls in their combined offset space.
*/

/* ---------- headers */

#include "cseries.h"
#include "errors.h"
#include "tag_files/files.h"
#include "tag_files/tag_files.h"
#include "cache/cache_files.h"
#include "bitmaps/bitmap_group.h"
#include "bitmaps/bitmaps.h"
#include "sound/sound_definitions.h"
#include "scenario/scenario_definitions.h"
#include "cache_file_formats.h"
#include "custom_edition_cache.h"
#include "map_loading.h"
#include "modern_shadows.h"
#include "tag_schema.h"
#include "map_share.h"
#include "ocem_format.h"
#include "ocem_codecs.h"
#include "ocem_cache.h"
#include "ocem_pbr.h"
#include "ocem_profile.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xtl.h>

/* ---------- constants */

#define MAP_FILE_EXTENSION ".map"
#define OCEM_FILE_EXTENSION ".ocem"
#define OCEMU_FILE_EXTENSION ".ocemu"
/* as the cache file loader's own map paths */
#define MAP_PATH_SIZE 256
/* where a cache header keeps the file's length (cache_files.c) */
#define CACHE_FILE_HEADER_FILE_LENGTH_OFFSET 0x08

/* (the validator has room for the tag cache's tags) */
typedef char verify_custom_edition_tag_cache_bytes[
	CUSTOM_EDITION_TAG_CACHE_BYTES <= TAG_VALIDATE_MAXIMUM_TAG_CACHE_SIZE ? 1 : -1];

/* the combined offset space: the map, the Ogg Vorbis sounds decoded at load
(custom_edition_sounds.c) after 0x30000000, bitmaps.map, sounds.map,
OCEM OTEX virtual pages starting at COMBINED_OCEM_TEX_BASE (0x70000000), and
OCEM v2 virtual BSP_META starting at COMBINED_OCEM_BSP_BASE (0x78000000) */
#define COMBINED_DECODED_OFFSET 0x30000000UL
#define COMBINED_BITMAPS_OFFSET 0x40000000UL
#define COMBINED_SOUNDS_OFFSET 0x60000000UL
#define COMBINED_OCEM_TEX_BASE 0x70000000UL
#define COMBINED_OFFSET_LIMIT 0x80000000UL

static char const *const map_file_extensions[] =
{
	OCEMU_FILE_EXTENSION,
	OCEM_FILE_EXTENSION,
	MAP_FILE_EXTENSION,
};

/* The renderer write-protects the memory it has made textures of and learns
of changes to it from the faults writes take (port/linux/src/memory_watch.c);
the kernel fails a read into such memory instead of faulting. Reads for the
game therefore land here first and are copied, as the platform's own file
layer does (port/linux/src/xbox_files.c, read_at). */
#define READ_STAGING_BYTES 0x10000

/* ---------- structures */

struct ocem_texture_binding
{
	uint32_t page_id;
	uint16_t target_width;
	uint16_t target_height;
	uint16_t mipmap_count;
	uint16_t reserved;
	uint32_t pixels_size;
};

struct custom_edition_file
{
	FILE *stream;
	uint8_t *memory_buffer;
	uint32_t memory_size;
	uint8_t *ocem_tag_meta;
	uint32_t ocem_tag_meta_offset;
	uint32_t ocem_tag_meta_size;
	struct cache_file_source source;
};

struct custom_edition_cache_globals
{
	boolean tags_loaded;
	enum cache_file_format loaded_format;
	uint16_t ocem_min_profile;
	/* the loaded map's file (custom_edition_cache_loaded_path), while it
	is open */
	char map_path[MAP_PATH_SIZE];
	/* the Halo PC behaviours the loaded map relies on (enum
	custom_edition_behaviour, flags) */
	uint32_t behaviours;
	/* the tag cache and the bytes of it the loaded tags use */
	uint8_t *tag_cache;
	uint32_t loaded_bytes;
	/* the tag cache the map's structure BSPs load to the top of, and the
	length of its cache data */
	uint32_t tag_cache_bytes;
	uint32_t file_length;
	struct custom_edition_file map;
	struct custom_edition_file resource_files[NUMBER_OF_RESOURCE_MAP_TYPES];
	struct resource_map resource_map_storage[NUMBER_OF_RESOURCE_MAP_TYPES];
	struct resource_map *resource_maps[NUMBER_OF_RESOURCE_MAP_TYPES];
	struct ocem_texture_binding *ocem_tex_bindings;
	uint32_t ocem_tex_count;
	uint32_t ocem_tex_capacity;
	byte read_staging[READ_STAGING_BYTES];
};

/* ---------- globals */

static struct custom_edition_cache_globals custom_edition_cache_globals;

/* ---------- private code */

/* (port_config.c) */
int config_boolean(char const *name);

/* why Custom Edition maps cannot run at all, when a cache's own checks
found nothing wrong: no tag cache to load them into */
static char const *custom_edition_unavailable_reason(
	void)
{
#ifdef HALO_64BIT
	return "Custom Edition maps are not supported on the 64-bit builds yet";
#else
	return config_boolean("game.custom_edition") ?
		"the Custom Edition tag cache could not be reserved at startup (the log's first lines say why)" :
		"Custom Edition maps are turned off (game.custom_edition)";
#endif
}

static int custom_edition_stream_read64(
	FILE *stream,
	uint64_t offset,
	uint32_t size,
	void *buffer)
{
	if (size == 0)
	{
		return 1;
	}
	if (!stream)
	{
		return 0;
	}
	if (ocem_stream_seek64(stream, (int64_t)offset, SEEK_SET) != 0)
	{
		return 0;
	}
	return fread(buffer, 1, size, stream) == size;
}

static int custom_edition_file_read(
	void *context,
	uint64_t offset,
	uint32_t size,
	void *buffer)
{
	return custom_edition_stream_read64((FILE *)context, offset, size, buffer);
}

static int custom_edition_memory_read(
	void *context,
	uint64_t offset,
	uint32_t size,
	void *buffer)
{
	struct custom_edition_file const *file = context;

	if (size == 0)
	{
		return 1;
	}
	if (!file || !file->memory_buffer || offset > (uint64_t)file->memory_size ||
		(uint64_t)size > (uint64_t)file->memory_size - offset)
	{
		return 0;
	}
	memcpy(buffer, file->memory_buffer + (size_t)offset, size);
	return 1;
}

static int custom_edition_ocem_read(
	void *context,
	uint64_t offset,
	uint32_t size,
	void *buffer)
{
	struct custom_edition_file const *file = context;

	if (size == 0)
	{
		return 1;
	}
	if (!file)
	{
		return 0;
	}
	if (file->ocem_tag_meta && file->ocem_tag_meta_size > 0 &&
		offset >= (uint64_t)file->ocem_tag_meta_offset &&
		(uint64_t)size <= (uint64_t)file->ocem_tag_meta_size &&
		offset - (uint64_t)file->ocem_tag_meta_offset <= (uint64_t)file->ocem_tag_meta_size - size)
	{
		memcpy(buffer, file->ocem_tag_meta + (size_t)(offset - (uint64_t)file->ocem_tag_meta_offset), size);
		return 1;
	}
	if (offset >= (uint64_t)COMBINED_OCEM_BSP_BASE &&
		offset < (uint64_t)COMBINED_OFFSET_LIMIT &&
		ocem_active_bsp_meta_read((uint32_t)offset, size, buffer))
	{
		return 1;
	}
	return custom_edition_stream_read64(file->stream, offset, size, buffer);
}

static boolean custom_edition_file_open_mode(
	struct custom_edition_file *file,
	char const *path,
	boolean full_open)
{
	uint64_t size = 0;
	uint8_t header[CACHE_FILE_HEADER_BYTES];
	int is_chimera = 0;
	int is_ocem = 0;
	int64_t end_pos;

	memset(file, 0, sizeof(*file));
	file->stream = fopen(path, "rb");
	if (!file->stream)
	{
		return FALSE;
	}
	if (ocem_stream_seek64(file->stream, 0, SEEK_END) != 0 ||
		(end_pos = ocem_stream_tell64(file->stream)) < 0 ||
		ocem_stream_seek64(file->stream, 0, SEEK_SET) != 0)
	{
		fclose(file->stream);
		file->stream = NULL;
		return FALSE;
	}
	size = (uint64_t)end_pos;
	if (size >= CACHE_FILE_HEADER_BYTES &&
		custom_edition_stream_read64(file->stream, 0ULL, CACHE_FILE_HEADER_BYTES, header))
	{
		is_ocem = ocem_probe_header(header, size, NULL, &is_chimera) > 0;
	}
	if (is_chimera)
	{
		if (full_open)
		{
			fclose(file->stream);
			file->stream = NULL;
			if (!ocem_chimera_decompress_file(path, &file->memory_buffer, &file->memory_size))
			{
				return FALSE;
			}
			file->source.context = file;
			file->source.read = custom_edition_memory_read;
			file->source.size = (uint64_t)file->memory_size;
			return TRUE;
		}
		else
		{
			uint8_t *hdr_copy = (uint8_t *)ocem_alloc(CACHE_FILE_HEADER_BYTES);
			if (!hdr_copy)
			{
				fclose(file->stream);
				file->stream = NULL;
				return FALSE;
			}
			memcpy(hdr_copy, header, CACHE_FILE_HEADER_BYTES);
			hdr_copy[0x04] = 0x61;
			hdr_copy[0x05] = 0x02;
			hdr_copy[0x06] = 0x00;
			hdr_copy[0x07] = 0x00;
			hdr_copy[0x0C] = 0;
			hdr_copy[0x0D] = 0;
			hdr_copy[0x0E] = 0;
			hdr_copy[0x0F] = 0;
			fclose(file->stream);
			file->stream = NULL;
			file->memory_buffer = hdr_copy;
			file->memory_size = CACHE_FILE_HEADER_BYTES;
			file->source.context = file;
			file->source.read = custom_edition_memory_read;
			file->source.size = CACHE_FILE_HEADER_BYTES;
			return TRUE;
		}
	}
	if (is_ocem && full_open)
	{
		struct ocem_container container;

		if (ocem_container_open(path, &container))
		{
			struct ocem_chunk_descriptor const *tag_desc = ocem_container_find_chunk(
				&container, OCEM_CHUNK_TAG_META, 0);
			if (tag_desc)
			{
				uint8_t *tag_buf = NULL;
				uint32_t tag_bytes = 0;

				if (ocem_container_read_chunk(&container, tag_desc, &tag_buf, &tag_bytes))
				{
					file->ocem_tag_meta = tag_buf;
					file->ocem_tag_meta_offset = ocem_le32(header + 0x10U);
					file->ocem_tag_meta_size = tag_bytes;
					file->source.context = file;
					file->source.read = custom_edition_ocem_read;
					file->source.size = size;
					ocem_container_close(&container);
					return TRUE;
				}
			}
			ocem_container_close(&container);
		}
	}
	file->source.context = file->stream;
	file->source.read = custom_edition_file_read;
	file->source.size = size;

	return TRUE;
}

/* Only the initial checksum reads run on the thread drawing the screen.
The file's usual reader is also used by asynchronous resource requests. */
static int custom_edition_loading_read(
	void *context,
	uint64_t offset,
	uint32_t size,
	void *buffer)
{
	map_loading_pulse();
	return custom_edition_file_read(context, offset, size, buffer);
}

static boolean custom_edition_file_open(
	struct custom_edition_file *file,
	char const *path)
{
	return custom_edition_file_open_mode(file, path, FALSE);
}

static boolean custom_edition_file_open_full(
	struct custom_edition_file *file,
	char const *path)
{
	return custom_edition_file_open_mode(file, path, TRUE);
}

static void custom_edition_file_close(
	struct custom_edition_file *file)
{
	if (file->stream)
	{
		fclose(file->stream);
		file->stream = NULL;
	}
	if (file->memory_buffer)
	{
		ocem_free(file->memory_buffer);
		file->memory_buffer = NULL;
		file->memory_size = 0;
	}
	if (file->ocem_tag_meta)
	{
		ocem_free(file->ocem_tag_meta);
		file->ocem_tag_meta = NULL;
		file->ocem_tag_meta_offset = 0;
		file->ocem_tag_meta_size = 0;
	}

	return;
}

static boolean file_path_exists(
	char const *path)
{
	struct file_reference reference;

	return file_exists(file_reference_create_from_path(&reference, path, FALSE));
}

/* whether a Halo Custom Edition install is set (paths.custom_edition), the
platform's h:\ (port/linux/src/xbox_files.c) */
boolean custom_edition_install_present(
	void)
{
	extern char const *platform_custom_edition_root(void);

	return platform_custom_edition_root()[0] != 0;
}

/* the maps folders looked in, in order: the game's custom_maps, then the
Custom Edition install's */
static char const *maps_folder(
	short index)
{
	return index == 0 ? CUSTOM_EDITION_MAP_DIRECTORY : CUSTOM_EDITION_INSTALL_MAP_DIRECTORY;
}
#define NUMBER_OF_MAPS_FOLDERS 2

/* whether <folder><name><extension>, made in path, exists */
static boolean maps_folder_has(
	char const *folder,
	char const *name,
	char const *extension,
	char *path)
{
	/* (the install's only when there is one: an Xbox drive of the save
	folder is made when first looked in, port/linux/src/xbox_files.c) */
	if (strlen(folder) + strlen(name) + strlen(extension) >= MAP_PATH_SIZE ||
		(folder == maps_folder(1) && !custom_edition_install_present()))
	{
		return FALSE;
	}
	sprintf(path, "%s%s%s", folder, name, extension);

	return file_path_exists(path);
}

/* The custom_maps folder's one map named <name>_<hash>.map, for a name
without the hash its file has: its file name (without the extension) in
`hashed` (MAP_PATH_SIZE characters). A download beside another version of
its name is named so (map_share.c), and a build of before named every map so
(map_share_map_found gives the names back); FALSE if there are more. */
static boolean maps_folder_hashed_name(
	char const *name,
	char *hashed)
{
	char pattern[MAP_PATH_SIZE];
	WIN32_FIND_DATAA data;
	HANDLE find;
	short count = 0;
	short ext_index;

	if (map_share_name_hashed(name) ||
		strlen(CUSTOM_EDITION_MAP_DIRECTORY) + strlen(name) + 1 + MAP_SHARE_NAME_DIGITS + 6 >= MAP_PATH_SIZE)
	{
		return FALSE;
	}
	for (ext_index = 0; ext_index < (short)NUMBEROF(map_file_extensions) && count <= 1; ext_index++)
	{
		char const *ext = map_file_extensions[ext_index];
		size_t ext_len = strlen(ext);

		sprintf(pattern, "%s%s_*%s", CUSTOM_EDITION_MAP_DIRECTORY, name, ext);
		find = FindFirstFileA(pattern, &data);
		if (find == INVALID_HANDLE_VALUE)
			continue;
		do
		{
			char found[sizeof(data.cFileName) + 1];
			size_t length;

			memcpy(found, data.cFileName, sizeof(data.cFileName));
			found[sizeof(data.cFileName)] = 0;
			length = strlen(found);
			if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || length <= ext_len)
				continue;
			found[length - ext_len] = 0;
			/* (the name and a hash: not a longer name that starts the same) */
			if (!map_share_name_hashed(found) || (size_t)map_share_name_base_length(found) != strlen(name) ||
				_strnicmp(found, name, strlen(name)))
			{
				continue;
			}
			if (count++)
				break;
			strcpy(hashed, found);
		} while (FindNextFileA(find, &data));
		CloseHandle(find);
	}

	return count == 1;
}

/* the file the map `map_name` names (a level name or a file name),
whatever version a network game is on (custom_edition_map_file_named) */
static boolean custom_edition_map_named(
	char const *map_name,
	char *path)
{
	char const *name = tag_name_strip_path(map_name);
	char hashed[MAP_PATH_SIZE];
	short folder;
	short ext_index;

	for (folder = 0; folder < NUMBER_OF_MAPS_FOLDERS; folder++)
	{
		for (ext_index = 0; ext_index < (short)NUMBEROF(map_file_extensions); ext_index++)
		{
			if (maps_folder_has(maps_folder(folder), name, map_file_extensions[ext_index], path))
			{
				return TRUE;
			}
		}
	}
	if (maps_folder_hashed_name(name, hashed))
	{
		for (ext_index = 0; ext_index < (short)NUMBEROF(map_file_extensions); ext_index++)
		{
			if (maps_folder_has(maps_folder(0), hashed, map_file_extensions[ext_index], path))
			{
				return TRUE;
			}
		}
	}
	/* (a level name of a build of before, the map named for its hash: the
	map given its name back, if the hash is still its) */
	if (map_share_name_hashed(name) && strlen(name) < MAP_PATH_SIZE)
	{
		char base[MAP_PATH_SIZE];
		char digits[MAP_SHARE_NAME_DIGITS + 1];
		byte hash[MAP_SHARE_HASH_BYTES];
		short length = map_share_name_base_length(name);

		memcpy(base, name, (size_t)length);
		base[length] = 0;
		for (ext_index = 0; ext_index < (short)NUMBEROF(map_file_extensions); ext_index++)
		{
			if (maps_folder_has(maps_folder(0), base, map_file_extensions[ext_index], path) &&
				map_share_map_hash(path, hash))
			{
				map_share_hash_digits(hash, digits);
				if (!strcmp(name + length + 1, digits))
					return TRUE;
			}
		}
	}

	return FALSE;
}

/* the file of a network game's map of its version, as last looked for: the
game asks for the map's file many times a frame, so it is looked for again
a second later, or once the maps have changed (custom_edition_map_paths_forget) */
static struct
{
	char name[MAP_PATH_SIZE];
	unsigned long version;
	boolean found;
	char path[MAP_PATH_SIZE];
	unsigned long looked_at;
} custom_edition_version_lookup;

void custom_edition_map_paths_forget(
	void)
{
	custom_edition_version_lookup.looked_at = 0;
}

/* the file that holds the map `map_name` names (a level name or a file
name): in a network game on that map, the file of its version, and none
if this machine has none (a download's, or another version's, is not
loaded in its place); else custom_edition_map_named's */
static boolean custom_edition_map_path(
	char const *map_name,
	char *path)
{
	unsigned long version;

	if (map_share_game_map_version(map_name, &version) && version)
	{
		char const *name = tag_name_strip_path(map_name);
		unsigned long now = GetTickCount() | 1;

		if (custom_edition_version_lookup.looked_at && now - custom_edition_version_lookup.looked_at < 1000 &&
			custom_edition_version_lookup.version == version && !csstrcasecmp(custom_edition_version_lookup.name, name))
		{
			if (custom_edition_version_lookup.found)
				strcpy(path, custom_edition_version_lookup.path);
			return custom_edition_version_lookup.found;
		}
		if (strlen(name) >= MAP_PATH_SIZE)
			return FALSE;
		custom_edition_version_lookup.found = custom_edition_map_find_version(map_name, version, path);
		strcpy(custom_edition_version_lookup.name, name);
		strcpy(custom_edition_version_lookup.path, custom_edition_version_lookup.found ? path : "");
		custom_edition_version_lookup.version = version;
		custom_edition_version_lookup.looked_at = now;
		return custom_edition_version_lookup.found;
	}

	return custom_edition_map_named(map_name, path);
}

/* A cache's resource map of `type`, bitmaps.map and so on, in the first maps
folder that has it; the game's when none does, for the message. */
static boolean custom_edition_resource_map_path(
	enum resource_map_type type,
	char *path)
{
	char const *name = resource_map_type_describe(type);
	short folder;

	for (folder = 0; folder < NUMBER_OF_MAPS_FOLDERS; folder++)
	{
		if (maps_folder_has(maps_folder(folder), name, MAP_FILE_EXTENSION, path))
		{
			return TRUE;
		}
	}
	sprintf(path, "%s%s%s", maps_folder(0), name, MAP_FILE_EXTENSION);

	return TRUE;
}

/* the locale resource map custom_edition_locale_open opened */
static struct
{
	boolean open;
	struct custom_edition_file file;
	struct resource_map map;
} custom_edition_locale;

/* a unicode string list tag: its strings' block (count, address and
definition), each element a tag_data of the string's UTF-16 characters
(size, then the address 12 bytes in) */
#define STRING_LIST_HEADER_BYTES 12
#define STRING_LIST_ELEMENT_BYTES 20
#define STRING_LIST_ELEMENT_ADDRESS_OFFSET 12
#define STRING_LIST_MAXIMUM_COUNT 32767

boolean custom_edition_locale_open(
	void)
{
	char path[MAP_PATH_SIZE];
	short folder;

	custom_edition_locale_close();
	for (folder = 0; folder < NUMBER_OF_MAPS_FOLDERS; folder++)
	{
		if (maps_folder_has(maps_folder(folder), resource_map_type_describe(_resource_map_locale), MAP_FILE_EXTENSION, path))
		{
			break;
		}
	}
	if (folder == NUMBER_OF_MAPS_FOLDERS || !custom_edition_file_open(&custom_edition_locale.file, path))
	{
		return FALSE;
	}
	if (resource_map_open(&custom_edition_locale.file.source, _resource_map_locale, &custom_edition_locale.map) !=
		_cache_file_status_ok)
	{
		error(_error_silent, "custom edition: '%s' is not a locale resource map", path);
		custom_edition_file_close(&custom_edition_locale.file);
		return FALSE;
	}
	custom_edition_locale.open = TRUE;

	return TRUE;
}

void custom_edition_locale_close(
	void)
{
	if (custom_edition_locale.open)
	{
		resource_map_close(&custom_edition_locale.map);
		custom_edition_file_close(&custom_edition_locale.file);
		custom_edition_locale.open = FALSE;
	}

	return;
}

struct custom_edition_string_list *custom_edition_locale_strings(
	char const *name)
{
	struct resource_map const *map = &custom_edition_locale.map;
	struct resource_map_item const *item = NULL;
	struct custom_edition_string_list *list = NULL;
	byte *tag;
	int32_t count, index;
	uint32_t address, text_bytes = 0;
	unsigned short *characters;

	for (index = 0; custom_edition_locale.open && index < map->item_count && !item; index++)
	{
		if (!csstrcasecmp(map->items[index].name, name))
		{
			item = &map->items[index];
		}
	}
	if (!item || item->size < STRING_LIST_HEADER_BYTES || !(tag = malloc(item->size)))
	{
		return NULL;
	}
	if (!custom_edition_locale.file.source.read(custom_edition_locale.file.source.context, item->data_offset, item->size, tag))
	{
		goto done;
	}
	/* (the tag's addresses count from its start; every string lies within
	it, so together they are no longer than it) */
	memcpy(&count, tag, sizeof(count));
	memcpy(&address, tag + sizeof(count), sizeof(address));
	if (count <= 0 || count > STRING_LIST_MAXIMUM_COUNT || address > item->size ||
		(uint32_t)count > (item->size - address) / STRING_LIST_ELEMENT_BYTES)
	{
		goto done;
	}
	for (index = 0; index < count; index++)
	{
		byte const *element = tag + address + (uint32_t)index * STRING_LIST_ELEMENT_BYTES;
		int32_t size;
		uint32_t data;

		memcpy(&size, element, sizeof(size));
		memcpy(&data, element + STRING_LIST_ELEMENT_ADDRESS_OFFSET, sizeof(data));
		if (size < 0 || (size & 1) || data > item->size || (uint32_t)size > item->size - data ||
			(uint32_t)size > item->size - text_bytes)
		{
			goto done;
		}
		text_bytes += (uint32_t)size;
	}
	/* one block: the list, its strings' addresses and lengths, then their
	characters, each terminated */
	list = malloc(sizeof(*list) + (size_t)count * (sizeof(*list->strings) + sizeof(*list->lengths)) +
		(size_t)text_bytes + (size_t)count * sizeof(unsigned short));
	if (!list)
	{
		goto done;
	}
	list->count = count;
	list->strings = (unsigned short const **)(list + 1);
	list->lengths = (long *)(list->strings + count);
	characters = (unsigned short *)(list->lengths + count);
	for (index = 0; index < count; index++)
	{
		byte const *element = tag + address + (uint32_t)index * STRING_LIST_ELEMENT_BYTES;
		int32_t size;
		uint32_t data;
		long length;

		memcpy(&size, element, sizeof(size));
		memcpy(&data, element + STRING_LIST_ELEMENT_ADDRESS_OFFSET, sizeof(data));
		memcpy(characters, tag + data, (size_t)size);
		length = size / 2;
		if (!length || characters[length - 1])
		{
			characters[length++] = 0;
		}
		list->strings[index] = characters;
		list->lengths[index] = length;
		characters += length;
	}

done:
	free(tag);

	return list;
}

static void custom_edition_cache_files_close(
	void)
{
	struct custom_edition_cache_globals *globals = &custom_edition_cache_globals;
	short type;

	for (type = _resource_map_bitmaps; type < NUMBER_OF_RESOURCE_MAP_TYPES; type++)
	{
		if (globals->resource_maps[type])
		{
			resource_map_close(globals->resource_maps[type]);
			globals->resource_maps[type] = NULL;
		}
		custom_edition_file_close(&globals->resource_files[type]);
	}
	custom_edition_file_close(&globals->map);
	if (globals->ocem_tex_bindings)
	{
		ocem_free(globals->ocem_tex_bindings);
		globals->ocem_tex_bindings = NULL;
	}
	globals->ocem_tex_count = 0;
	globals->ocem_tex_capacity = 0;
	globals->map_path[0] = 0;

	return;
}

/* Converts the loaded map's models for this build from its model data,
which is read for the purpose and let go. */
static boolean custom_edition_cache_models_convert(
	uint8_t *tag_cache,
	struct custom_edition_load_report const *report)
{
	struct custom_edition_file const *map = &custom_edition_cache_globals.map;
	byte *model_data = malloc(report->model_data_bytes + 1);
	boolean success = FALSE;

	if (!model_data)
	{
		error(_error_silent, "custom edition: out of memory for 0x%lX bytes of model data", (unsigned long)report->model_data_bytes);
	}
	else if (!map->source.read(map->source.context, report->model_data_offset, report->model_data_bytes, model_data))
	{
		error(_error_silent, "custom edition: cannot read the model data");
	}
	else
	{
		success = custom_edition_models_convert(
			tag_cache,
			report->tag_data_bytes + report->resource_tag_bytes,
			report,
			model_data);
	}
	/* (the game's free, debug_free, does not take NULL) */
	if (model_data)
		free(model_data);

	return success;
}

/* the Halo PC behaviours this build follows (cache_file_formats.c and
hud_draw.c) */
#define FOLLOWED_BEHAVIOURS ( \
	1U << _custom_edition_behaviour_gearbox_multitexture_blend_modes | \
	1U << _custom_edition_behaviour_invert_detail_after_reflection | \
	1U << _custom_edition_behaviour_hud_number_scale | \
	1U << _custom_edition_behaviour_disable_bitmap_hud_scale_flags | \
	1U << _custom_edition_behaviour_block_multitexture_overlays)

/* logs each Halo PC behaviour the map relies on, and whether this build
follows it */
static void custom_edition_behaviours_log(
	uint32_t behaviours)
{
	short behaviour;

	for (behaviour = 0; behaviour < NUMBER_OF_CUSTOM_EDITION_BEHAVIOURS; behaviour++)
	{
		if (!((behaviours >> behaviour) & 1))
			continue;
		if (behaviour == _custom_edition_behaviour_gearbox_meters ||
			behaviour == _custom_edition_behaviour_old_widescreen_fix)
		{
			error(_error_silent,
				"custom edition: relies on Halo PC's %s (Chimera's map list), partially supported (HUD tint/warning placement)",
				custom_edition_behaviour_name(behaviour));
			continue;
		}
		error(
			_error_silent,
			(FOLLOWED_BEHAVIOURS >> behaviour) & 1 ?
				"custom edition: relies on Halo PC's %s (Chimera's map list), which this build follows" :
				"custom edition: relies on Halo PC's %s (Chimera's map list), which this build does not do yet",
			custom_edition_behaviour_name(behaviour));
	}

	return;
}

/* The tags custom_edition_cache_load loaded and custom_edition_cache_convert
converted, checked as an Xbox map's are before the game reads them
(port/linux/game/tag_validate.c): their pixels and samples in the files of
the combined offset space, and the sounds decoded at load. */
static boolean custom_edition_cache_tags_validate(
	uint8_t *tag_cache,
	struct custom_edition_load_report const *report)
{
	struct custom_edition_cache_globals *globals = &custom_edition_cache_globals;
	struct tag_validate_file_range ranges[MAXIMUM_TAG_VALIDATE_FILE_RANGES];
	short range_count = 0;

	ranges[range_count].offset = 0;
	ranges[range_count++].size = report->identity.format == _cache_file_format_ocem_cache ?
		(long)MIN((uint64_t)COMBINED_DECODED_OFFSET, (uint64_t)report->identity.file_length) :
		(long)report->identity.file_length;
	ranges[range_count].offset = COMBINED_DECODED_OFFSET;
	ranges[range_count++].size = custom_edition_sounds_decoded_bytes();
	if (globals->resource_files[_resource_map_bitmaps].stream)
	{
		ranges[range_count].offset = COMBINED_BITMAPS_OFFSET;
		ranges[range_count++].size = globals->resource_files[_resource_map_bitmaps].source.size;
	}
	if (globals->resource_files[_resource_map_sounds].stream)
	{
		ranges[range_count].offset = COMBINED_SOUNDS_OFFSET;
		ranges[range_count++].size = globals->resource_files[_resource_map_sounds].source.size;
	}
	if (globals->ocem_tex_count > 0U)
	{
		ranges[range_count].offset = COMBINED_OCEM_TEX_BASE;
		ranges[range_count++].size = COMBINED_OCEM_BSP_BASE - COMBINED_OCEM_TEX_BASE;
	}
	tag_validate_set_ocemu_limits(custom_edition_cache_is_ocemu());
	if (!tag_validate_custom_edition_tags(
		tag_cache,
		(long)(report->tag_data_bytes + report->resource_tag_bytes),
		report->tag_cache_bytes,
		ranges,
		range_count,
		report->identity.name))
	{
		tag_validate_set_ocemu_limits(FALSE);
		return FALSE;
	}
	tag_validate_set_ocemu_limits(FALSE);
	if (tag_validate_corrections())
	{
		error(_error_silent, "custom edition: the map's tags needed %ld corrections (above)",
			tag_validate_corrections());
	}

	return TRUE;
}

static void custom_edition_sound_progress(long done, long total)
{
	map_loading_conversion(.15f + .4f * ((float)done / total));
}

static void custom_edition_tag_progress(int32_t done, int32_t total)
{
	map_loading_conversion(.55f + .2f * ((float)done / total));
}

static uint32_t ocem_floor_log2_u32(uint32_t v)
{
	uint32_t r = 0;

	while (v > 1U)
	{
		v >>= 1;
		r++;
	}
	return r;
}

static int ocem_is_power_of_two_u32(uint32_t v)
{
	return v > 0U && (v & (v - 1U)) == 0U;
}

static uint32_t ocem_bgra_mip_chain_bytes(uint32_t w, uint32_t h, uint16_t mipmap_count)
{
	uint64_t total = 0;
	uint16_t m;

	for (m = 0; m <= mipmap_count; m++)
	{
		uint32_t mw = w >> m;
		uint32_t mh = h >> m;
		if (mw == 0U) mw = 1U;
		if (mh == 0U) mh = 1U;
		total += (uint64_t)mw * (uint64_t)mh * 4ULL;
	}
	return total <= 0x7FFFFFFFULL ? (uint32_t)total : 0U;
}

static int custom_edition_ocem_alloc_texture_binding(
	struct custom_edition_cache_globals *globals,
	uint32_t page_id,
	uint16_t target_width,
	uint16_t target_height,
	uint16_t mipmap_count,
	uint32_t pixels_size,
	uint32_t *out_virtual_offset)
{
	uint32_t idx;

	if (!globals || !out_virtual_offset)
		return 0;
	if (globals->ocem_tex_count >= (COMBINED_OCEM_BSP_BASE - COMBINED_OCEM_TEX_BASE))
		return 0;
	if (globals->ocem_tex_count == globals->ocem_tex_capacity)
	{
		uint32_t new_cap = globals->ocem_tex_capacity ? globals->ocem_tex_capacity * 2U : 256U;
		struct ocem_texture_binding *grown = (struct ocem_texture_binding *)ocem_alloc(
			(size_t)new_cap * sizeof(*grown));
		if (!grown)
			return 0;
		if (globals->ocem_tex_bindings && globals->ocem_tex_count > 0U)
			memcpy(grown, globals->ocem_tex_bindings, (size_t)globals->ocem_tex_count * sizeof(*grown));
		if (globals->ocem_tex_bindings)
			ocem_free(globals->ocem_tex_bindings);
		globals->ocem_tex_bindings = grown;
		globals->ocem_tex_capacity = new_cap;
	}
	idx = globals->ocem_tex_count++;
	globals->ocem_tex_bindings[idx].page_id = page_id;
	globals->ocem_tex_bindings[idx].target_width = target_width;
	globals->ocem_tex_bindings[idx].target_height = target_height;
	globals->ocem_tex_bindings[idx].mipmap_count = mipmap_count;
	globals->ocem_tex_bindings[idx].reserved = 0;
	globals->ocem_tex_bindings[idx].pixels_size = pixels_size;
	*out_virtual_offset = COMBINED_OCEM_TEX_BASE + idx;
	return 1;
}

static int custom_edition_ocem_verify_dedup_hash(
	struct custom_edition_file const *res_file,
	struct ocem_stock_dedup_entry const *entry)
{
	int has_hash = 0;
	uint32_t i;
	uint8_t *buf;
	uint8_t digest[32];

	for (i = 0; i < 24U; i++)
	{
		if (entry->blake2b_24[i] != 0U)
		{
			has_hash = 1;
			break;
		}
	}
	if (!has_hash)
		return 1;
	if (entry->stock_size == 0U || entry->stock_size > 0x10000000U)
		return 0;
	buf = (uint8_t *)ocem_alloc((size_t)entry->stock_size);
	if (!buf)
		return 0;
	if (!res_file->source.read(res_file->source.context, (uint64_t)entry->stock_offset, entry->stock_size, buf))
	{
		ocem_free(buf);
		return 0;
	}
	ocem_blake2b_256(buf, (size_t)entry->stock_size, digest);
	ocem_free(buf);
	return memcmp(digest, entry->blake2b_24, 24) == 0 ? 1 : 0;
}

static boolean custom_edition_ocem_prepare_resources(
	uint8_t *tag_cache,
	uint32_t loaded_bytes)
{
	struct custom_edition_cache_globals *globals = &custom_edition_cache_globals;
	struct bitmap_group *group;
	struct sound_definition *sound;
	int32_t tag_index;
	int max_tex;
	uint32_t otex_count = 0;
	uint32_t dedup_bmp_count = 0;
	uint32_t dedup_snd_count = 0;

	if (!ocem_active_is_open())
		return TRUE;

	max_tex = ocem_config_max_texture_size();
	globals->ocem_tex_count = 0;

	tag_index = NONE;
	while ((group = (struct bitmap_group *)custom_edition_cache_tag_next(
		tag_cache, loaded_bytes, BITMAP_GROUP_TAG, sizeof(*group), &tag_index)) != NULL)
	{
		long bitmap_index;

		for (bitmap_index = 0; bitmap_index < group->bitmaps.count; bitmap_index++)
		{
			struct bitmap_data *bitmap = (struct bitmap_data *)custom_edition_cache_block_element(
				tag_cache, loaded_bytes, &group->bitmaps, bitmap_index, sizeof(*bitmap));

			if (!bitmap)
				continue;

			if ((bitmap->flags & (1U << OCEM_BITMAP_FLAG_TEXTURE_PAGE_BIT)) != 0U)
			{
				uint32_t page_id = (uint32_t)bitmap->pixels_offset;
				uint32_t w;
				uint32_t h;
				uint32_t max_dim;
				uint16_t mips;
				uint32_t px_bytes;
				uint32_t virt_off = 0;

				if (!ocem_active_has_texture_page(page_id))
				{
					error(_error_silent, "ocem: missing texture page %lu for '%s'[%ld]",
						(unsigned long)page_id,
						custom_edition_cache_tag_name(tag_cache, loaded_bytes, tag_index),
						bitmap_index);
					return FALSE;
				}
				if (bitmap->width <= 0 || bitmap->height <= 0)
				{
					error(_error_silent, "ocem: invalid OTEX dimensions %dx%d for '%s'[%ld]",
						bitmap->width, bitmap->height,
						custom_edition_cache_tag_name(tag_cache, loaded_bytes, tag_index),
						bitmap_index);
					return FALSE;
				}

				w = (uint32_t)bitmap->width;
				h = (uint32_t)bitmap->height;
				mips = (uint16_t)(bitmap->mipmap_count > 0 ? bitmap->mipmap_count : 0);
				if (max_tex > 0)
				{
					while ((w > (uint32_t)max_tex || h > (uint32_t)max_tex) && w >= 8U && h >= 8U)
					{
						w >>= 1;
						h >>= 1;
						if (mips > 0U)
							mips--;
					}
				}
				max_dim = w > h ? w : h;
				if (!ocem_is_power_of_two_u32(w) || !ocem_is_power_of_two_u32(h))
				{
					mips = 0U;
				}
				else
				{
					uint16_t max_mips = (uint16_t)ocem_floor_log2_u32(max_dim);
					if (mips > max_mips)
						mips = max_mips;
				}

				px_bytes = ocem_bgra_mip_chain_bytes(w, h, mips);
				if (px_bytes == 0U ||
					!custom_edition_ocem_alloc_texture_binding(
						globals, page_id, (uint16_t)w, (uint16_t)h, mips, px_bytes, &virt_off))
				{
					error(_error_silent, "ocem: failed to bind OTEX page %lu for '%s'",
						(unsigned long)page_id,
						custom_edition_cache_tag_name(tag_cache, loaded_bytes, tag_index));
					return FALSE;
				}

				if (bitmap->signature == 0UL)
					bitmap->signature = BITMAP_GROUP_TAG;
				bitmap->width = (short)w;
				bitmap->height = (short)h;
				bitmap->depth = 1;
				bitmap->type = 0; /* _bitmap_type_2d */
				bitmap->format = 11; /* _bitmap_format_a8r8g8b8 */
				bitmap->mipmap_count = (short)mips;
				bitmap->flags &= (unsigned short)~((1U << 1) | (1U << 2) | (1U << 3) |
					(1U << 8) | (1U << OCEM_BITMAP_FLAG_TEXTURE_PAGE_BIT) |
					(1U << OCEM_BITMAP_FLAG_STOCK_DEDUP_BIT) | (1U << 15));
				if (ocem_is_power_of_two_u32(w) && ocem_is_power_of_two_u32(h))
				{
					bitmap->flags |= (1U << 0);
					bitmap->flags &= (unsigned short)~(1U << 4);
				}
				else
				{
					bitmap->flags |= (1U << 4);
					bitmap->flags &= (unsigned short)~(1U << 0);
				}
				bitmap->pixels_offset = (long)virt_off;
				bitmap->pixels_size = (long)px_bytes;
				otex_count++;
			}
			else if ((bitmap->flags & (1U << OCEM_BITMAP_FLAG_STOCK_DEDUP_BIT)) != 0U)
			{
				struct ocem_stock_dedup_entry dedup;
				struct custom_edition_file const *res_file = NULL;

				if (!ocem_active_lookup_dedup_sub(
						(uint32_t)tag_index, (uint16_t)_resource_map_bitmaps, (uint16_t)bitmap_index, &dedup))
				{
					error(_error_silent, "ocem: missing stock_dedup bitmap record for '%s'[%ld] (tag %ld)",
						custom_edition_cache_tag_name(tag_cache, loaded_bytes, tag_index),
						bitmap_index, (long)tag_index);
					return FALSE;
				}
				if (globals->resource_files[_resource_map_bitmaps].stream)
				{
					res_file = &globals->resource_files[_resource_map_bitmaps];
				}
				if (!res_file ||
					(uint64_t)dedup.stock_offset > res_file->source.size ||
					(uint64_t)dedup.stock_size > res_file->source.size - (uint64_t)dedup.stock_offset ||
					bitmap->pixels_size < 0 ||
					(bitmap->pixels_size > 0 && dedup.stock_size < (uint32_t)bitmap->pixels_size) ||
					!custom_edition_ocem_verify_dedup_hash(res_file, &dedup))
				{
					error(_error_silent, "ocem: stock_dedup bitmap verification failed for '%s'[%ld]",
						custom_edition_cache_tag_name(tag_cache, loaded_bytes, tag_index),
						bitmap_index);
					return FALSE;
				}
				bitmap->pixels_offset = (long)dedup.stock_offset;
				bitmap->pixels_size = (long)dedup.stock_size;
				bitmap->flags &= (unsigned short)~((1U << OCEM_BITMAP_FLAG_STOCK_DEDUP_BIT) | (1U << 15));
				bitmap->flags |= (1U << 8); /* BITMAP_DATA_IN_RESOURCE_MAP_BIT */
				dedup_bmp_count++;
			}
		}
	}

	tag_index = NONE;
	while ((sound = (struct sound_definition *)custom_edition_cache_tag_next(
		tag_cache, loaded_bytes, SOUND_DEFINITION_TAG, sizeof(*sound), &tag_index)) != NULL)
	{
		long range_index;
		uint16_t flat_perm_index = 0;

		for (range_index = 0; range_index < sound->pitch_ranges.count; range_index++)
		{
			struct sound_pitch_range *range = (struct sound_pitch_range *)custom_edition_cache_block_element(
				tag_cache, loaded_bytes, &sound->pitch_ranges, range_index, sizeof(*range));
			long perm_index;

			if (!range)
				continue;
			for (perm_index = 0; perm_index < range->permutations.count; perm_index++)
			{
				struct sound_permutation *perm = (struct sound_permutation *)custom_edition_cache_block_element(
					tag_cache, loaded_bytes, &range->permutations, perm_index, sizeof(*perm));

				if (perm && (perm->samples.pad & (1UL << OCEM_SOUND_FLAG_STOCK_DEDUP_BIT)) != 0UL)
				{
					struct ocem_stock_dedup_entry dedup;
					struct custom_edition_file const *res_file = NULL;

					if (!ocem_active_lookup_dedup_sub(
							(uint32_t)tag_index, (uint16_t)_resource_map_sounds, flat_perm_index, &dedup))
					{
						error(_error_silent, "ocem: missing stock_dedup sound record for '%s'[%u] (tag %ld)",
							custom_edition_cache_tag_name(tag_cache, loaded_bytes, tag_index),
							(unsigned)flat_perm_index, (long)tag_index);
						return FALSE;
					}
					if (globals->resource_files[_resource_map_sounds].stream)
					{
						res_file = &globals->resource_files[_resource_map_sounds];
					}
					if (!res_file ||
						(uint64_t)dedup.stock_offset > res_file->source.size ||
						(uint64_t)dedup.stock_size > res_file->source.size - (uint64_t)dedup.stock_offset ||
						!custom_edition_ocem_verify_dedup_hash(res_file, &dedup))
					{
						error(_error_silent, "ocem: stock_dedup sound verification failed for '%s'[%u]",
							custom_edition_cache_tag_name(tag_cache, loaded_bytes, tag_index),
							(unsigned)flat_perm_index);
						return FALSE;
					}
					perm->samples.file_offset = (long)dedup.stock_offset;
					perm->samples.size = (long)dedup.stock_size;
					perm->samples.pad &= ~((1UL << OCEM_SOUND_FLAG_STOCK_DEDUP_BIT) | (1UL << 31));
					perm->samples.pad |= (1UL << 0); /* SOUND_SAMPLES_IN_RESOURCE_MAP_BIT */
					dedup_snd_count++;
				}
				flat_perm_index++;
			}
		}
	}

	if (otex_count || dedup_bmp_count || dedup_snd_count)
	{
		error(_error_silent, "ocem: prepared %lu OTEX texture pages and %lu/%lu stock_dedup bitmaps/sounds",
			(unsigned long)otex_count,
			(unsigned long)dedup_bmp_count,
			(unsigned long)dedup_snd_count);
	}
	return TRUE;
}

static void custom_edition_ocem_bind_pbr_shaders(
	uint8_t *tag_cache,
	uint32_t loaded_bytes)
{
	struct ocem_tag_ext_table const *tbl;
	void const **shader_ptrs;
	struct ocem_ext_shader_pbr *pbrs;
	uint32_t pbr_count = 0U;
	uint32_t i;

	ocem_pbr_dispose();
	if (!ocem_active_is_open())
		return;
	tbl = ocem_active_tag_ext_table();
	if (!tbl || tbl->record_count == 0U)
		return;

	shader_ptrs = (void const **)ocem_alloc((size_t)tbl->record_count * sizeof(void const *));
	pbrs = (struct ocem_ext_shader_pbr *)ocem_alloc((size_t)tbl->record_count * sizeof(*pbrs));
	if (!shader_ptrs || !pbrs)
	{
		if (shader_ptrs) ocem_free((void *)shader_ptrs);
		if (pbrs) ocem_free(pbrs);
		return;
	}
	memset((void *)shader_ptrs, 0, (size_t)tbl->record_count * sizeof(void const *));
	memset(pbrs, 0, (size_t)tbl->record_count * sizeof(*pbrs));

	for (i = 0U; i < tbl->record_count; i++)
	{
		struct ocem_tag_ext_record_view const *rec = &tbl->records[i];
		void *shader_ptr;
		if (rec->ext_type != OCEM_EXT_TYPE_SHADER_PBR)
			continue;
		if (!ocem_tag_ext_read_shader_pbr(tbl, rec, &pbrs[pbr_count]))
			continue;
		shader_ptr = custom_edition_cache_shader_at_index(tag_cache, loaded_bytes, rec->tag_index);
		if (!shader_ptr)
			continue;
		shader_ptrs[pbr_count] = shader_ptr;
		pbr_count++;
	}

	if (pbr_count > 0U)
	{
		ocem_pbr_bind_table(shader_ptrs, pbrs, pbr_count);
		error(_error_silent, "ocem: bound %lu SHADER_PBR extensions", (unsigned long)pbr_count);
	}
	ocem_free((void *)shader_ptrs);
	ocem_free(pbrs);
}

/* Makes the tags custom_edition_cache_load loaded into `tag_cache` this
build's: their resource offsets combined, their bytes converted, then
checked as an Xbox map's tags are; then their bitmaps checked, their
scripts given this build's functions and their models converted, all from
tags the checks passed. */
static boolean custom_edition_cache_tags_convert(
	uint8_t *tag_cache,
	struct custom_edition_load_report const *report)
{
	uint32_t loaded_bytes = report->tag_data_bytes + report->resource_tag_bytes;
	struct custom_edition_conversion_report conversion;
	enum cache_file_status status;
	long regrouped;

	/* (first: what follows selects tags by group, and a protected map's tag
	table has them scrambled; the references to them keep the real ones) */
	regrouped = tag_validate_custom_edition_infer_groups(
		tag_cache,
		(long)loaded_bytes,
		report->tag_cache_bytes,
		report->identity.name);
	if (regrouped)
	{
		error(
			_error_silent,
			"custom edition: %ld tags had their group (scrambled by map protection) taken from the references to them",
			regrouped);
	}
	
	if (!custom_edition_ocem_prepare_resources(tag_cache, loaded_bytes))
	{
		return FALSE;
	}
	custom_edition_cache_combine_resource_offsets(
		tag_cache,
		loaded_bytes,
		COMBINED_BITMAPS_OFFSET,
		COMBINED_SOUNDS_OFFSET);
	/* (before the conversion, which silences sounds this build cannot play) */
	custom_edition_sounds_decode(tag_cache, loaded_bytes, report->tag_count, (long)COMBINED_DECODED_OFFSET,
		COMBINED_BITMAPS_OFFSET - COMBINED_DECODED_OFFSET, custom_edition_sound_progress);
	map_loading_conversion(.55f);
	status = custom_edition_cache_convert(tag_cache, loaded_bytes, report->identity.name, &conversion, custom_edition_tag_progress);
	if (status != _cache_file_status_ok)
	{
		error(
			_error_silent,
			"custom edition: cannot convert '%s': %s",
			custom_edition_cache_tag_name(tag_cache, loaded_bytes, conversion.problem_tag_index),
			cache_file_status_describe(status));
		return FALSE;
	}
	error(
		_error_silent,
		"custom edition: %ld shaders renumbered, %ld transparent chicago extended shaders made transparent chicago shaders, %ld bitmaps prepared",
		(long)conversion.shaders_retyped,
		(long)conversion.chicago_extended_shaders,
		(long)conversion.bitmaps_prepared);
	custom_edition_cache_globals.behaviours = conversion.behaviours;
	custom_edition_behaviours_log(conversion.behaviours);
	if (conversion.shaders_mistyped)
	{
		error(_error_silent, "custom edition: %ld shaders whose type was not their group's were given their group's",
			(long)conversion.shaders_mistyped);
	}
	if (conversion.bitmaps_made_linear)
	{
		error(_error_silent, "custom edition: %ld bitmaps of sides only Halo PC draws are drawn linear (their first level)",
			(long)conversion.bitmaps_made_linear);
	}
	if (conversion.node_links_cut)
	{
		error(_error_silent, "custom edition: %ld model and animation node links that looped or pointed past the nodes were cut",
			(long)conversion.node_links_cut);
	}
	if (conversion.animation_overlays_disabled)
	{
		error(
			_error_silent,
			"custom edition: %ld animation overlays named animations their graphs do not have and were disabled",
			(long)conversion.animation_overlays_disabled);
	}
	if (conversion.sounds_undecodable)
	{
		error(
			_error_silent,
			"custom edition: %ld sounds use a compression this build cannot decode (Custom Edition's Ogg Vorbis) and will not play",
			(long)conversion.sounds_undecodable);
	}
	if (conversion.hud_placements_rescaled)
	{
		error(
			_error_silent,
			"custom edition: %ld HUD elements drawn from Halo PC's double resolution bitmaps were given half their scale",
			(long)conversion.hud_placements_rescaled);
	}
	if (conversion.effects_made_deterministic)
	{
		error(_error_silent, "custom edition: %ld effects Halo PC marks deterministic were marked so for this build",
			(long)conversion.effects_made_deterministic);
	}
	if (conversion.score_hint_converted)
	{
		error(_error_silent, "custom edition: the multiplayer score hint names the BACK button where Halo PC names a key");
	}

	map_loading_conversion(.75f);
	if (!custom_edition_cache_tags_validate(tag_cache, report)) return FALSE;
	map_loading_conversion(.85f);
	if (!custom_edition_bitmaps_verify(tag_cache, loaded_bytes) ||
		!custom_edition_reordered_bitmaps_find(tag_cache, loaded_bytes, custom_edition_cache_globals.behaviours) ||
		!custom_edition_scripts_convert(tag_cache, loaded_bytes)) return FALSE;
	map_loading_conversion(.92f);
	if (!custom_edition_cache_models_convert(tag_cache, report))
		return FALSE;
	custom_edition_ocem_bind_pbr_shaders(tag_cache, loaded_bytes);
	return TRUE;
}

/* Whether Custom Edition maps may run (game.custom_edition) and the map
`map_name` names is a Custom Edition cache, whose header is then described
in `identity`. */
static boolean custom_edition_cache_identify(
	char const *map_name,
	struct cache_file_identity *identity)
{
	char path[MAP_PATH_SIZE];
	struct custom_edition_file file;
	boolean identified = FALSE;

	if (!halo_custom_edition_tag_cache() ||
		!custom_edition_map_path(map_name, path) ||
		!custom_edition_file_open(&file, path))
	{
		return FALSE;
	}
	if (cache_file_identify(&file.source, identity) == _cache_file_status_ok &&
		(identity->format == _cache_file_format_custom_edition_cache ||
		identity->format == _cache_file_format_ocem_cache))
	{
		identified = TRUE;
	}
	custom_edition_file_close(&file);

	return identified;
}

static void custom_edition_cache_report_log(
	struct custom_edition_load_report const *report)
{
	error(
		_error_silent,
		"custom edition: %ld tags, 0x%lX bytes of tag data and 0x%lX of tags from resource maps (bitmaps %ld, sounds %ld, loc %ld)",
		(long)report->tag_count,
		(unsigned long)report->tag_data_bytes,
		(unsigned long)report->resource_tag_bytes,
		(long)report->resource_tag_counts[_resource_map_bitmaps],
		(long)report->resource_tag_counts[_resource_map_sounds],
		(long)report->resource_tag_counts[_resource_map_locale]);
	error(
		_error_silent,
		"custom edition: %ld structure BSPs (%ld materials), %ld bitmap and %ld sound ranges checked, %ld pointers relocated, checksum %s",
		(long)report->structure_bsp_count,
		(long)report->structure_bsp_materials_checked,
		(long)report->bitmap_data_ranges_checked,
		(long)report->sound_sample_ranges_checked,
		(long)report->relocated_pointer_count,
		TEST_FLAG(report->warnings, _custom_edition_warning_checksum_mismatch_bit) ? "mismatched" : "matched");
	if (report->scenario_regrouped)
		error(_error_silent, "custom edition: the scenario tag had another group (map protection) and was given the scenario's");

	return;
}

/* ---------- public code */

boolean custom_edition_cache_refuse(
	void const *header,
	char const *build,
	char const *path)
{
	struct custom_edition_file file;
	struct cache_file_identity identity;
	enum cache_file_status status = _cache_file_status_read_failed;
	char map_path[MAP_PATH_SIZE];

	enum cache_file_format header_format = cache_file_header_format(header);

	if (header_format != _cache_file_format_custom_edition_cache &&
		header_format != _cache_file_format_ocem_cache)
	{
		return FALSE;
	}
	/* (why the Custom Edition loader passed it by: what its checks found, or
	why it cannot run any when they found nothing. It reaches the Xbox loader
	from the game's own maps folder, by `path`, a file's or a scenario's) */
	snprintf(map_path, sizeof(map_path), "%s%s%s", cache_files_map_directory(), tag_name_strip_path(path),
		MAP_FILE_EXTENSION);
	if (custom_edition_file_open(&file, path) || custom_edition_file_open(&file, map_path))
	{
		status = cache_file_identify(&file.source, &identity);
		custom_edition_file_close(&file);
	}
	error(
		_error_silent,
		"'%.96s' is a Halo Custom Edition cache (build %.31s) this build cannot run: %s (docs/custom_edition_caches.md)",
		path,
		build,
		status != _cache_file_status_ok ? cache_file_status_describe(status) :
		halo_custom_edition_tag_cache() ? "Custom Edition maps are played from the custom_maps folder" :
		custom_edition_unavailable_reason());

	return TRUE;
}

boolean custom_edition_level_name(
	char const *level_name)
{
	return level_name &&
		!_strnicmp(level_name, CUSTOM_EDITION_LEVEL_NAME_PREFIX, csstrlen(CUSTOM_EDITION_LEVEL_NAME_PREFIX));
}

boolean custom_edition_map_file_path(
	char const *map_name,
	char *path)
{
	return custom_edition_map_path(map_name, path);
}

boolean custom_edition_map_file_named(
	char const *map_name,
	char *path)
{
	return custom_edition_map_named(map_name, path);
}

boolean custom_edition_map_find_version(
	char const *level_name,
	unsigned long version,
	char *path)
{
	char const *name = tag_name_strip_path(level_name);
	char pattern[MAP_PATH_SIZE];
	char digits[MAP_SHARE_NAME_DIGITS + 1];
	WIN32_FIND_DATAA data;
	HANDLE find;
	unsigned long found_version;
	boolean found = FALSE;
	short folder;
	short ext_index;

	for (folder = 0; folder < NUMBER_OF_MAPS_FOLDERS; folder++)
	{
		for (ext_index = 0; ext_index < (short)NUMBEROF(map_file_extensions); ext_index++)
		{
			if (maps_folder_has(maps_folder(folder), name, map_file_extensions[ext_index], path) &&
				map_share_map_version(path, &found_version) && found_version == version)
			{
				return TRUE;
			}
		}
	}
	/* (custom_maps' other versions of the name: the one whose name ends in
	the version's digits, if its hash is that) */
	if (strlen(maps_folder(0)) + strlen(name) + 1 + MAP_SHARE_NAME_DIGITS + 6 >= MAP_PATH_SIZE)
		return FALSE;
	sprintf(digits, "%08lx", version);
	for (ext_index = 0; ext_index < (short)NUMBEROF(map_file_extensions) && !found; ext_index++)
	{
		char const *ext = map_file_extensions[ext_index];
		size_t ext_len = strlen(ext);

		sprintf(pattern, "%s%s_*%s", maps_folder(0), name, ext);
		find = FindFirstFileA(pattern, &data);
		if (find == INVALID_HANDLE_VALUE)
			continue;
		do
		{
			char file_name[sizeof(data.cFileName) + 1];
			size_t length;

			memcpy(file_name, data.cFileName, sizeof(data.cFileName));
			file_name[sizeof(data.cFileName)] = 0;
			length = strlen(file_name);
			if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || length <= ext_len)
				continue;
			file_name[length - ext_len] = 0;
			/* (version 1 is also a hash's of digits 00000000: map_share_hash_version) */
			if (!map_share_name_hashed(file_name) || (size_t)map_share_name_base_length(file_name) != strlen(name) ||
				_strnicmp(file_name, name, strlen(name)) || (version != 1 && strcmp(file_name + strlen(name) + 1, digits)))
			{
				continue;
			}
			sprintf(path, "%s%s%s", maps_folder(0), file_name, ext);
			found = map_share_map_version(path, &found_version) && found_version == version;
		} while (!found && FindNextFileA(find, &data));
		CloseHandle(find);
	}

	return found;
}

boolean custom_edition_resource_map_file_path(
	short type,
	char *path)
{
	short folder;

	if (type <= _resource_map_none || type >= NUMBER_OF_RESOURCE_MAP_TYPES)
		return FALSE;
	for (folder = 0; folder < NUMBER_OF_MAPS_FOLDERS; folder++)
	{
		if (maps_folder_has(maps_folder(folder), resource_map_type_describe((enum resource_map_type)type),
			MAP_FILE_EXTENSION, path))
		{
			return TRUE;
		}
	}
	return FALSE;
}

unsigned long custom_edition_map_resource_maps_needed(
	char const *level_name)
{
	char path[MAP_PATH_SIZE];
	struct custom_edition_file file;
	uint32_t types = 0;

	if (custom_edition_map_path(level_name, path) && custom_edition_file_open_full(&file, path))
	{
		if (cache_file_resource_maps_needed(&file.source, &types) != _cache_file_status_ok)
			types = 0;
		custom_edition_file_close(&file);
	}
	return types;
}

char const *custom_edition_cache_loaded_path(
	void)
{
	return (custom_edition_cache_globals.map.stream || custom_edition_cache_globals.map.memory_buffer) ?
		custom_edition_cache_globals.map_path : NULL;
}

boolean custom_edition_map_file_present(
	char const *map_name)
{
	char path[MAP_PATH_SIZE];

	return custom_edition_map_path(map_name, path);
}

unsigned long custom_edition_map_version(
	char const *level_name)
{
	char path[MAP_PATH_SIZE];
	unsigned long version = 0;

	if (map_share_level_name_version(level_name, &version))
		return version;
	if (!custom_edition_map_path(level_name, path) || !map_share_map_version(path, &version))
		return 0;

	return version;
}

boolean custom_edition_cache_present(
	char const *level_name,
	unsigned long version,
	char *message,
	long message_size)
{
	char const *name = tag_name_strip_path(level_name);
	char path[MAP_PATH_SIZE];
	struct custom_edition_file file;
	struct cache_file_identity identity;
	enum cache_file_status status = _cache_file_status_read_failed;
	uint32_t needed = 0;
	short folder;
	short type;

	/* (another version's tags are not the host's: the objects the host sends
	would be other things here) */
	if (version ? !custom_edition_map_find_version(level_name, version, path) :
		!custom_edition_map_path(level_name, path))
	{
		if (version && custom_edition_map_named(level_name, path))
		{
			error(_error_silent, "custom edition: '%s' is another version of the host's map (the host's %08lx)", path,
				version);
			snprintf(message, message_size,
				"Your %.64s.map is a different version from the host's. Copy the host's into custom_maps.", name);
			return FALSE;
		}
		snprintf(message, message_size, "You don't have the map %.*s.map. If you have it, copy it into custom_maps.",
			(int)MIN(64, map_share_name_base_length(name)), name);
		return FALSE;
	}
	if (!halo_custom_edition_tag_cache())
	{
		error(_error_silent, "custom edition: the map '%s' cannot be played: %s", level_name,
			custom_edition_unavailable_reason());
		snprintf(message, message_size, "The map %.64s can't be played: Custom Edition maps can't run (see debug.txt).",
			name);
		return FALSE;
	}
	if (custom_edition_file_open_full(&file, path))
	{
		status = cache_file_identify(&file.source, &identity);
		/* (the resource maps the map's tags are read from: those its tag
		index says it holds tags in) */
		if (status == _cache_file_status_ok &&
			(identity.format == _cache_file_format_custom_edition_cache ||
			identity.format == _cache_file_format_ocem_cache) &&
			cache_file_resource_maps_needed(&file.source, &needed) != _cache_file_status_ok)
		{
			needed = (1u << _resource_map_bitmaps) | (1u << _resource_map_sounds) | (1u << _resource_map_locale);
		}
		custom_edition_file_close(&file);
	}
	if (status != _cache_file_status_ok ||
		(identity.format != _cache_file_format_custom_edition_cache &&
		identity.format != _cache_file_format_ocem_cache))
	{
		error(_error_silent, "custom edition: '%s' cannot be played: %s", path,
			status != _cache_file_status_ok ? cache_file_status_describe(status) :
			"it is not a Halo Custom Edition cache");
		snprintf(message, message_size, "Your %.64s.map can't be played (debug.txt says why).", name);
		return FALSE;
	}
	for (type = _resource_map_bitmaps; type < NUMBER_OF_RESOURCE_MAP_TYPES; type++)
	{
		char const *resource_name = resource_map_type_describe((enum resource_map_type)type);
		char resource_path[MAP_PATH_SIZE];

		if (!(needed & (1u << type)))
			continue;
		for (folder = 0; folder < NUMBER_OF_MAPS_FOLDERS; folder++)
		{
			if (maps_folder_has(maps_folder(folder), resource_name, MAP_FILE_EXTENSION, resource_path))
				break;
		}
		if (folder == NUMBER_OF_MAPS_FOLDERS)
		{
			error(_error_silent, "custom edition: the map '%s' needs %s.map, which no maps folder has", level_name,
				resource_name);
			snprintf(message, message_size,
				"The map %.64s needs Custom Edition's %s.map in custom_maps.", name, resource_name);
			return FALSE;
		}
	}

	return TRUE;
}

boolean custom_edition_cache_playable(
	char const *level_name)
{
	struct cache_file_identity identity;

	return custom_edition_level_name(level_name) && custom_edition_cache_identify(level_name, &identity);
}

boolean custom_edition_cache_campaign(
	char const *map_name)
{
	struct cache_file_identity identity;

	return custom_edition_cache_identify(map_name, &identity) &&
		identity.scenario_type == _scenario_type_solo;
}

boolean custom_edition_cache_multiplayer(
	char const *map_name)
{
	struct cache_file_identity identity;

	return custom_edition_cache_identify(map_name, &identity) &&
		identity.scenario_type == _scenario_type_multiplayer;
}

struct cache_file_tag_header *custom_edition_cache_tags_load(
	char const *map_name,
	void *header)
{
	struct custom_edition_cache_globals *globals = &custom_edition_cache_globals;
	uint8_t *tag_cache = halo_custom_edition_tag_cache();
	struct custom_edition_load_report report;
	struct cache_file_source source;
	struct cache_file_identity identity;
	char path[MAP_PATH_SIZE];
	enum cache_file_status status;
	uint32_t required_tag_cache;
	uint64_t max_file_size;
	short type;

	assert(!globals->tags_loaded);
	map_loading_begin(FALSE, modern_shadows_requested_mode());
	if (!tag_cache)
	{
		error(_error_silent, "custom edition: cannot load the map '%s': %s", map_name,
			custom_edition_unavailable_reason());
		return NULL;
	}
	if (!custom_edition_map_path(map_name, path) || !custom_edition_file_open_full(&globals->map, path))
	{
		error(_error_silent, "custom edition: cannot open the map '%s' (it is looked for in the custom_maps folder)",
			map_name);
		return NULL;
	}
	strcpy(globals->map_path, path);
	status = cache_file_identify(&globals->map.source, &identity);
	max_file_size = identity.format == _cache_file_format_ocem_cache ?
		(identity.ocem_min_profile ? (uint64_t)OCEM_CACHE_FILE_MAX_BYTES : (uint64_t)OCEM_UNIVERSAL_FILE_MAX_BYTES) :
		(uint64_t)COMBINED_DECODED_OFFSET;
	if (status != _cache_file_status_ok ||
		(identity.format != _cache_file_format_custom_edition_cache &&
		identity.format != _cache_file_format_ocem_cache) ||
		identity.file_size > max_file_size ||
		!globals->map.source.read(globals->map.source.context, 0, CACHE_FILE_HEADER_BYTES, header))
	{
		error(_error_silent, "custom edition: '%s' is not a loadable cache (%s)", path, cache_file_status_describe(status));
		custom_edition_cache_files_close();
		return NULL;
	}
	/* (the length the loader went by: the whole file's where Invader left 0) */
	{
		uint32_t file_length = identity.file_length;

		memcpy((byte *)header + CACHE_FILE_HEADER_FILE_LENGTH_OFFSET, &file_length, sizeof(file_length));
	}
	error(_error_silent, "custom edition: loading '%s' (build %s)", path, identity.build);

	for (type = _resource_map_bitmaps; type < NUMBER_OF_RESOURCE_MAP_TYPES; type++)
	{
		char resource_path[MAP_PATH_SIZE];

		if (!custom_edition_resource_map_path((enum resource_map_type)type, resource_path) ||
			!custom_edition_file_open(&globals->resource_files[type], resource_path))
		{
			error(_error_silent, "custom edition: no resource map '%s'", resource_path);
			continue;
		}
		status = resource_map_open(
			&globals->resource_files[type].source,
			(enum resource_map_type)type,
			&globals->resource_map_storage[type]);
		if (status != _cache_file_status_ok)
		{
			error(_error_silent, "custom edition: resource map '%s': %s", resource_path, cache_file_status_describe(status));
			continue;
		}
		globals->resource_maps[type] = &globals->resource_map_storage[type];
	}

	/* the combined offset space serves bitmaps.map and sounds.map after the
	map itself, without reaching COMBINED_OCEM_BSP_BASE (0x78000000) */
	if ((globals->resource_files[_resource_map_bitmaps].stream &&
		globals->resource_files[_resource_map_bitmaps].source.size > COMBINED_SOUNDS_OFFSET - COMBINED_BITMAPS_OFFSET) ||
		(globals->resource_files[_resource_map_sounds].stream &&
		globals->resource_files[_resource_map_sounds].source.size > COMBINED_OCEM_TEX_BASE - COMBINED_SOUNDS_OFFSET))
	{
		error(_error_silent, "custom edition: a resource map is too large for this loader");
		custom_edition_cache_files_close();
		return NULL;
	}

	required_tag_cache = identity.format == _cache_file_format_ocem_cache ?
		(identity.ocem_min_profile ? (uint32_t)OCEM_TAG_CACHE_BYTES : (uint32_t)OCEM_UNIVERSAL_TAG_CACHE_BYTES) :
		(uint32_t)STOCK_CUSTOM_EDITION_TAG_CACHE_BYTES;
	if ((unsigned long)required_tag_cache > halo_custom_edition_tag_cache_capacity() ||
		!halo_custom_edition_tag_cache_commit(required_tag_cache))
	{
		error(_error_silent, "custom edition: cannot commit 0x%lX bytes of tag cache (capacity 0x%lX)",
			(unsigned long)required_tag_cache, halo_custom_edition_tag_cache_capacity());
		custom_edition_cache_files_close();
		return NULL;
	}
	globals->loaded_format = identity.format;
	globals->ocem_min_profile = identity.ocem_min_profile;
	if (identity.format == _cache_file_format_ocem_cache && !ocem_active_open_for_map(path))
	{
		error(_error_silent, "custom edition: cannot open OCEM container '%s'", path);
		halo_custom_edition_tag_cache_decommit();
		custom_edition_cache_files_close();
		globals->loaded_format = _cache_file_format_unrecognized;
		globals->ocem_min_profile = 0;
		return NULL;
	}

	source = globals->map.source;
	source.read = custom_edition_loading_read;
	status = custom_edition_cache_load(
		&source,
		globals->resource_maps,
		tag_cache,
		required_tag_cache,
		&report);
	if (status != _cache_file_status_ok)
	{
		error(
			_error_silent,
			"custom edition: cannot load '%s': %s (tag %ld, 0x%08lX)",
			path,
			cache_file_status_describe(status),
			(long)report.problem_tag_index,
			(unsigned long)report.problem_location);
		ocem_active_close();
		halo_custom_edition_tag_cache_decommit();
		custom_edition_cache_files_close();
		globals->loaded_format = _cache_file_format_unrecognized;
		globals->ocem_min_profile = 0;
		return NULL;
	}
	custom_edition_cache_report_log(&report);
	map_loading_conversion(.15f);
	if (!custom_edition_cache_tags_convert(tag_cache, &report))
	{
		error(_error_silent, "custom edition: cannot run '%s'", path);
		ocem_active_close();
		custom_edition_sounds_dispose();
		custom_edition_models_dispose();
		custom_edition_bitmaps_dispose();
		halo_custom_edition_tag_cache_decommit();
		custom_edition_cache_files_close();
		globals->loaded_format = _cache_file_format_unrecognized;
		globals->ocem_min_profile = 0;
		return NULL;
	}
	globals->tag_cache = tag_cache;
	globals->loaded_bytes = report.tag_data_bytes + report.resource_tag_bytes;
	globals->tag_cache_bytes = report.tag_cache_bytes;
	globals->file_length = report.identity.file_length;
	globals->tags_loaded = TRUE;

	return (struct cache_file_tag_header *)tag_cache;
}

boolean custom_edition_cache_stock_tag(
	long tag_index)
{
	struct custom_edition_cache_globals *globals = &custom_edition_cache_globals;

	return globals->tags_loaded && tag_index != NONE &&
		custom_edition_cache_tag_in_resource_map(globals->tag_cache, globals->loaded_bytes,
			(int32_t)DATUM_INDEX_TO_ABSOLUTE_INDEX(tag_index));
}

boolean custom_edition_structure_bsp_reference_valid(
	struct scenario_structure_bsp_reference const *reference)
{
	struct custom_edition_cache_globals *globals = &custom_edition_cache_globals;
	unsigned long address = (unsigned long)reference->base_address;
	unsigned long top = CUSTOM_EDITION_TAG_CACHE_ADDRESS + globals->tag_cache_bytes;
	boolean ocem_virtual_bsp =
		globals->loaded_format == _cache_file_format_ocem_cache &&
		(unsigned long)reference->file_offset >= COMBINED_OCEM_BSP_BASE &&
		(unsigned long)reference->file_offset < COMBINED_OFFSET_LIMIT;

	/* (in the map's cache data, read to the top of its tag cache, above its
	tags, as its loader found them) */
	if (!globals->tags_loaded ||
		reference->file_size < 0x18 ||
		(ocem_virtual_bsp
			? ((unsigned long)reference->file_size > COMBINED_OFFSET_LIMIT - (unsigned long)reference->file_offset)
			: (reference->file_offset < CACHE_FILE_HEADER_BYTES ||
				(unsigned long)reference->file_offset > globals->file_length ||
				(unsigned long)reference->file_size > globals->file_length - (unsigned long)reference->file_offset)) ||
		address < CUSTOM_EDITION_TAG_CACHE_ADDRESS + globals->loaded_bytes ||
		address > top ||
		(unsigned long)reference->file_size > top - address)
	{
		error(_error_silent, "custom edition: a structure bsp's %08lx bytes at %08lx would load to %08lx, outside its tag cache",
			(unsigned long)reference->file_size, (unsigned long)reference->file_offset, address);
		return FALSE;
	}

	return TRUE;
}

boolean custom_edition_cache_tags_loaded(
	void)
{
	return custom_edition_cache_globals.tags_loaded;
}

boolean custom_edition_cache_is_ocem(
	void)
{
	return custom_edition_cache_globals.loaded_format == _cache_file_format_ocem_cache;
}

boolean custom_edition_cache_is_ocemu(
	void)
{
	return custom_edition_cache_is_ocem() &&
		custom_edition_cache_globals.ocem_min_profile >= OCEM_FILE_PROFILE_PC_UNLIMITED;
}

boolean custom_edition_cache_contains(
	void const *address,
	long size)
{
	struct custom_edition_cache_globals const *globals = &custom_edition_cache_globals;
	uintptr_t start = (uintptr_t)globals->tag_cache;
	uintptr_t ptr = (uintptr_t)address;

	if (!globals->tags_loaded || !globals->tag_cache || !address || size < 0)
	{
		return FALSE;
	}
	return ptr >= start && ptr - start <= (uintptr_t)globals->loaded_bytes &&
		(uintptr_t)size <= (uintptr_t)globals->loaded_bytes - (ptr - start);
}

boolean custom_edition_cache_relies_on(
	short behaviour)
{
	return custom_edition_cache_globals.tags_loaded &&
		behaviour >= 0 && behaviour < NUMBER_OF_CUSTOM_EDITION_BEHAVIOURS &&
		((custom_edition_cache_globals.behaviours >> behaviour) & 1);
}

void custom_edition_cache_tags_unload(
	void)
{
	/* the structure BSP goes first, as scenario_structure_bsp_unload would
	have released it */
	custom_edition_structure_bsp_unload();
	ocem_active_close();
	custom_edition_sounds_dispose();
	custom_edition_models_dispose();
	custom_edition_bitmaps_dispose();
	custom_edition_cache_files_close();
	halo_custom_edition_tag_cache_decommit();
	tag_validate_set_ocemu_limits(FALSE);
	custom_edition_cache_globals.tags_loaded = FALSE;
	custom_edition_cache_globals.loaded_format = _cache_file_format_unrecognized;
	custom_edition_cache_globals.ocem_min_profile = 0;
	custom_edition_cache_globals.behaviours = 0;
	custom_edition_cache_globals.tag_cache = NULL;
	custom_edition_cache_globals.loaded_bytes = 0;

	return;
}

struct resource_map const *custom_edition_cache_bitmap_resources(void)
{
	return custom_edition_cache_tags_loaded() ?
		custom_edition_cache_globals.resource_maps[_resource_map_bitmaps] : NULL;
}

static uint8_t *ocem_downsample_bgra_2x(
	uint8_t const *src,
	uint32_t sw,
	uint32_t sh,
	uint32_t *out_dw,
	uint32_t *out_dh)
{
	uint32_t dw = sw > 1U ? (sw >> 1) : 1U;
	uint32_t dh = sh > 1U ? (sh >> 1) : 1U;
	uint8_t *dst = (uint8_t *)ocem_alloc((size_t)dw * (size_t)dh * 4U);
	uint32_t y;

	if (!dst)
		return NULL;
	for (y = 0; y < dh; y++)
	{
		uint32_t y0 = (y * 2U < sh) ? (y * 2U) : (sh - 1U);
		uint32_t y1 = (y0 + 1U < sh) ? (y0 + 1U) : y0;
		uint32_t x;

		for (x = 0; x < dw; x++)
		{
			uint32_t x0 = (x * 2U < sw) ? (x * 2U) : (sw - 1U);
			uint32_t x1 = (x0 + 1U < sw) ? (x0 + 1U) : x0;
			uint8_t const *p00 = src + ((size_t)y0 * sw + x0) * 4U;
			uint8_t const *p10 = src + ((size_t)y0 * sw + x1) * 4U;
			uint8_t const *p01 = src + ((size_t)y1 * sw + x0) * 4U;
			uint8_t const *p11 = src + ((size_t)y1 * sw + x1) * 4U;
			uint8_t *dp = dst + ((size_t)y * dw + x) * 4U;
			int c;

			for (c = 0; c < 4; c++)
				dp[c] = (uint8_t)(((uint32_t)p00[c] + p10[c] + p01[c] + p11[c] + 2U) >> 2);
		}
	}
	*out_dw = dw;
	*out_dh = dh;
	return dst;
}

static uint8_t *ocem_resample_bgra_nearest(
	uint8_t const *src,
	uint32_t sw,
	uint32_t sh,
	uint32_t dw,
	uint32_t dh)
{
	uint8_t *dst = (uint8_t *)ocem_alloc((size_t)dw * (size_t)dh * 4U);
	uint32_t y;

	if (!dst)
		return NULL;
	for (y = 0; y < dh; y++)
	{
		uint32_t sy = (uint32_t)(((uint64_t)y * sh) / dh);
		uint32_t x;

		if (sy >= sh) sy = sh - 1U;
		for (x = 0; x < dw; x++)
		{
			uint32_t sx = (uint32_t)(((uint64_t)x * sw) / dw);
			uint8_t const *sp;
			uint8_t *dp;

			if (sx >= sw) sx = sw - 1U;
			sp = src + ((size_t)sy * sw + sx) * 4U;
			dp = dst + ((size_t)y * dw + x) * 4U;
			dp[0] = sp[0];
			dp[1] = sp[1];
			dp[2] = sp[2];
			dp[3] = sp[3];
		}
	}
	return dst;
}

static void custom_edition_ocem_read_texture_page(
	struct custom_edition_cache_globals *globals,
	long tag_index,
	uint32_t virtual_offset,
	long size,
	void *buffer)
{
	uint32_t idx = virtual_offset - COMBINED_OCEM_TEX_BASE;
	struct ocem_texture_binding const *b;
	uint8_t *src_bgra = NULL;
	uint32_t src_w = 0;
	uint32_t src_h = 0;
	uint8_t *cur = NULL;
	uint32_t cw = 0;
	uint32_t ch = 0;
	long write_pos = 0;
	uint16_t m;

	if (size <= 0 || !buffer)
		return;
	if (!globals || idx >= globals->ocem_tex_count)
	{
		csmemset(buffer, 0, size);
		return;
	}
	b = &globals->ocem_tex_bindings[idx];
	if (!ocem_active_decode_texture_page_bgra(b->page_id, &src_bgra, &src_w, &src_h) || !src_bgra)
	{
		error(_error_silent, "ocem: failed to decode OTEX page %lu", (unsigned long)b->page_id);
		csmemset(buffer, 0, size);
		return;
	}

	cur = (uint8_t *)ocem_alloc((size_t)src_w * (size_t)src_h * 4U);
	if (!cur)
	{
		ocem_free(src_bgra);
		csmemset(buffer, 0, size);
		return;
	}
	memcpy(cur, src_bgra, (size_t)src_w * (size_t)src_h * 4U);
	ocem_free(src_bgra);
	cw = src_w;
	ch = src_h;

	while (cw >= (uint32_t)b->target_width * 2U && ch >= (uint32_t)b->target_height * 2U)
	{
		uint32_t nw = 0;
		uint32_t nh = 0;
		uint8_t *next = ocem_downsample_bgra_2x(cur, cw, ch, &nw, &nh);
		ocem_free(cur);
		if (!next)
		{
			csmemset(buffer, 0, size);
			return;
		}
		cur = next;
		cw = nw;
		ch = nh;
	}
	if (cw != (uint32_t)b->target_width || ch != (uint32_t)b->target_height)
	{
		uint8_t *res = ocem_resample_bgra_nearest(cur, cw, ch, b->target_width, b->target_height);
		ocem_free(cur);
		if (!res)
		{
			csmemset(buffer, 0, size);
			return;
		}
		cur = res;
		cw = b->target_width;
		ch = b->target_height;
	}

	for (m = 0; m <= b->mipmap_count && write_pos < size; m++)
	{
		long mip_bytes = (long)((size_t)cw * (size_t)ch * 4U);
		long copy_bytes = MIN(mip_bytes, size - write_pos);
		csmemcpy((byte *)buffer + write_pos, cur, copy_bytes);
		write_pos += copy_bytes;
		if (m < b->mipmap_count && write_pos < size)
		{
			uint32_t nw = 0;
			uint32_t nh = 0;
			uint8_t *next = ocem_downsample_bgra_2x(cur, cw, ch, &nw, &nh);
			ocem_free(cur);
			cur = next;
			if (!cur)
				break;
			cw = nw;
			ch = nh;
		}
	}
	if (cur)
		ocem_free(cur);
	if (write_pos < size)
		csmemset((byte *)buffer + write_pos, 0, size - write_pos);

	if (tag_index != NONE)
	{
		custom_edition_bitmap_pixels_arrived(
			globals->tag_cache, globals->loaded_bytes, tag_index, (long)virtual_offset, buffer);
	}
}

unsigned long custom_edition_ocem_tex_base(
	void)
{
	return COMBINED_OCEM_TEX_BASE;
}

void custom_edition_cache_read(
	long tag_index,
	long offset,
	long size,
	void *buffer)
{
	struct custom_edition_cache_globals *globals = &custom_edition_cache_globals;
	struct custom_edition_file *file;
	unsigned long file_offset;
	long read_bytes;
	boolean read;

	if ((unsigned long)offset >= COMBINED_OCEM_TEX_BASE &&
		(unsigned long)offset < COMBINED_OCEM_BSP_BASE)
	{
		custom_edition_ocem_read_texture_page(globals, tag_index, (uint32_t)offset, size, buffer);
		return;
	}

	if ((unsigned long)offset >= COMBINED_OCEM_BSP_BASE &&
		(unsigned long)offset < COMBINED_OFFSET_LIMIT)
	{
		if (size < 0 || !ocem_active_bsp_meta_read((uint32_t)offset, (uint32_t)size, buffer))
		{
			error(_error_silent, "ocem: bsp_meta miss at 0x%08lX (0x%lX bytes)", (unsigned long)offset, (unsigned long)size);
			if (size > 0)
			{
				csmemset(buffer, 0, size);
			}
		}
		return;
	}
	if ((unsigned long)offset >= COMBINED_SOUNDS_OFFSET)
	{
		file = &globals->resource_files[_resource_map_sounds];
		file_offset = (unsigned long)offset - COMBINED_SOUNDS_OFFSET;
	}
	else if ((unsigned long)offset >= COMBINED_BITMAPS_OFFSET)
	{
		file = &globals->resource_files[_resource_map_bitmaps];
		file_offset = (unsigned long)offset - COMBINED_BITMAPS_OFFSET;
	}
	else if ((unsigned long)offset >= COMBINED_DECODED_OFFSET)
	{
		if (!custom_edition_sounds_read((long)((unsigned long)offset - COMBINED_DECODED_OFFSET), size, buffer))
			csmemset(buffer, 0, size);
		return;
	}
	else
	{
		file = &globals->map;
		file_offset = (unsigned long)offset;
	}

	/* the game reads its map from its main thread only (scenario and
	structure BSP loading, the texture and sound caches), so the streams and
	the staging buffer need no lock */
	read = (file->stream || file->memory_buffer) && size >= 0;
	for (read_bytes = 0; read && read_bytes < size; read_bytes += READ_STAGING_BYTES)
	{
		long chunk_bytes = MIN(size - read_bytes, READ_STAGING_BYTES);

		read = file->source.read(file->source.context, file_offset + read_bytes, (uint32_t)chunk_bytes, globals->read_staging);
		if (read)
		{
			csmemcpy((byte *)buffer + read_bytes, globals->read_staging, chunk_bytes);
		}
	}
	if (!read)
	{
		/* the loader checked every range the tags give, so this is an I/O
		failure: the reader gets zeros rather than whatever was there */
		error(_error_silent, "custom edition: cannot read 0x%lX bytes at 0x%08lX", (unsigned long)size, (unsigned long)offset);
		if (size > 0)
		{
			csmemset(buffer, 0, size);
		}
	}
	else if (tag_index != NONE)
	{
		custom_edition_bitmap_pixels_arrived(globals->tag_cache, globals->loaded_bytes, tag_index, offset, buffer);
	}

	return;
}
