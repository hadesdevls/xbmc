/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */
/* Hades: the GPU programs that libplacebo makes, kept in a file from one session to the next. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE 1 /* mkostemps() */
#endif
#include "dvbridge_cache.h"
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

struct dvbridge_shader_cache {
    pl_cache cache;
    char *path;
    size_t max_bytes;
    int loaded;
    /* What the file holds (nothing: 0, 0, 0): pl_cache_signature() (the keys xored), the number of
     * entries and their bytes. The three, since keys that are xored can come to the same. */
    struct state {
        uint64_t signature;
        int entries;
        size_t bytes;
    } on_disk;
};

static struct state state_of(pl_cache cache)
{
    return (struct state){pl_cache_signature(cache), pl_cache_objects(cache), pl_cache_size(cache)};
}

static bool same_state(struct state a, struct state b)
{
    return a.signature == b.signature && a.entries == b.entries && a.bytes == b.bytes;
}

/* The format of pl_cache_save(), libplacebo's src/cache.c (CACHE_VERSION 1): a header of 16
 * bytes ("pl_cache", the version, the number of entries), then for each entry its key, size and
 * checksum (three 64-bit values) and its bytes, padded to 4. Host byte order. */
#define FILE_MAGIC "pl_cache"
#define FILE_VERSION 1
#define HEADER_BYTES 16
#define ENTRY_BYTES 24

static uint32_t read_u32(const unsigned char *p)
{
    uint32_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static uint64_t read_u64(const unsigned char *p)
{
    uint64_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

/* Whether the bytes are a whole file of that format, every entry within it and of at most
 * max_bytes. libplacebo allocates the size an entry says before it reads it: a size that the
 * file does not hold must not reach it. */
static bool well_formed(const unsigned char *data, size_t length, size_t max_bytes)
{
    if (length < HEADER_BYTES || memcmp(data, FILE_MAGIC, 8) != 0 ||
        read_u32(data + 8) != FILE_VERSION)
        return false;
    const uint32_t entries = read_u32(data + 12);
    size_t at = HEADER_BYTES;
    for (uint32_t i = 0; i < entries; ++i) {
        if (length - at < ENTRY_BYTES)
            return false;
        const uint64_t key = read_u64(data + at);
        const uint64_t size = read_u64(data + at + 8);
        at += ENTRY_BYTES;
        if (!key || !size || size > max_bytes || size > length - at)
            return false;
        const uint64_t padded = (size + 3) & ~(uint64_t)3;
        if (padded > length - at)
            return false;
        at += (size_t)padded;
    }
    return at == length;
}

/* What is read of a file: what the cache may hold and the headers of its entries, at most. The
 * programs are some kilobytes each, so their headers, 24 bytes and the padding, are well within half
 * of that again and 64 KiB. */
static size_t most_to_read(size_t max_bytes)
{
    return max_bytes + max_bytes / 2 + 65536;
}

/* The file that fd is open on, whole: exactly the length that fstat() told, then its end. A file that
 * grows or shrinks meanwhile is not whole. */
static bool read_whole(int fd, unsigned char *data, size_t length)
{
    size_t got = 0;
    for (;;) {
        const ssize_t n = read(fd, data + got, length + 1 - got);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0)
            return false;
        if (n == 0)
            return got == length;
        got += (size_t)n;
        if (got > length)
            return false;
    }
}

static bool write_whole(int fd, const unsigned char *data, size_t length)
{
    while (length) {
        const ssize_t n = write(fd, data, length);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return false;
        data += n;
        length -= (size_t)n;
    }
    return true;
}

struct dvbridge_shader_cache *dvbridge_shader_cache_open(const char *path, size_t max_bytes, pl_log log)
{
    struct dvbridge_shader_cache *c = calloc(1, sizeof(*c));
    if (!c)
        return NULL;
    if (max_bytes > DVBRIDGE_SHADER_CACHE_MOST)
        max_bytes = DVBRIDGE_SHADER_CACHE_MOST;
    c->path = strdup(path ? path : "");
    c->max_bytes = max_bytes;
    /* Hades: no object of more than a quarter of it: libplacebo keeps its tables in the cache too
     * (the gamut table of the mapping to a display, 24 MiB at the bridge's size), and one that
     * large took the room of the programs (the oldest objects make room) and was written to the
     * file with them; a second one, for another source or display, would push the first out
     * again in every video. Such a table is made again for each video instead. */
    c->cache = pl_cache_create(pl_cache_params(.log = log, .max_total_size = max_bytes,
                                               .max_object_size = max_bytes / 4));
    if (!c->path || !c->cache) {
        dvbridge_shader_cache_close(c);
        return NULL;
    }
    if (!c->path[0])
        return c;
    /* No link is followed, and nothing that is not a regular file is read: a FIFO would block the
     * read (and its opening, without O_NONBLOCK), a device would not end. Such a thing, or a link, is
     * not a file that this writes, and it is deleted, as a file that does not hold is. */
    const int fd = open(c->path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK | O_NOCTTY);
    if (fd < 0) {
        if (errno == ELOOP)
            remove(c->path);
        return c;
    }
    struct stat st;
    bool taken = false, keep = false;
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size >= 0 &&
        (uint64_t)st.st_size <= most_to_read(max_bytes)) {
        const size_t length = (size_t)st.st_size;
        unsigned char *data = malloc(length + 1);
        /* (no memory: nothing is taken, and the file is not to blame) */
        keep = !data;
        if (data && read_whole(fd, data, length) && well_formed(data, length, max_bytes)) {
            const int loaded = pl_cache_load(c->cache, data, length);
            c->loaded = loaded > 0 ? loaded : 0;
            /* (what was not taken, with a checksum that does not match, makes the file differ from
             * the cache: it is written anew without it the next time) */
            if (c->loaded == (int)read_u32(data + 12))
                c->on_disk = state_of(c->cache);
            else
                c->on_disk = (struct state){0, -1, 0};
            taken = true;
        }
        free(data);
    }
    close(fd);
    /* not a file that this writes, or not whole: it is written anew */
    if (!taken && !keep)
        remove(c->path);
    return c;
}

void dvbridge_shader_cache_close(struct dvbridge_shader_cache *c)
{
    if (!c)
        return;
    pl_cache_destroy(&c->cache);
    free(c->path);
    free(c);
}

pl_cache dvbridge_shader_cache_get(const struct dvbridge_shader_cache *c)
{
    return c ? c->cache : NULL;
}

int dvbridge_shader_cache_loaded(const struct dvbridge_shader_cache *c)
{
    return c ? c->loaded : 0;
}

void dvbridge_shader_cache_size(const struct dvbridge_shader_cache *c, int *entries, size_t *bytes)
{
    if (entries)
        *entries = c ? pl_cache_objects(c->cache) : 0;
    if (bytes)
        *bytes = c ? pl_cache_size(c->cache) : 0;
}

int dvbridge_shader_cache_save(struct dvbridge_shader_cache *c)
{
    if (!c || !c->path[0])
        return -1;
    const struct state now = state_of(c->cache);
    if (same_state(now, c->on_disk))
        return 0;
    /* What would be written, then written: the cache is not changed meanwhile by this thread,
     * and a change by another one makes the sizes differ, which is tried again next time */
    const size_t length = pl_cache_save(c->cache, NULL, 0);
    unsigned char *data = length ? malloc(length) : NULL;
    if (!data || pl_cache_save(c->cache, data, length) != length) {
        free(data);
        return -1;
    }
    /* Into a file of its own beside it, which takes its name when whole. mkostemps() makes that file
     * with a name that nothing has (O_EXCL: it follows no link that is there, and a name that a write
     * that did not end left is not taken) and for its owner only. The name ends in ".tmp": what is
     * left of a write that did not end is deleted with that when the folder is opened. Not synced: a
     * file that a power cut leaves cut is not whole, and is not taken. */
    const size_t name = strlen(c->path) + sizeof(".XXXXXX.tmp");
    char *temporary = malloc(name);
    if (!temporary) {
        free(data);
        return -1;
    }
    snprintf(temporary, name, "%s.XXXXXX.tmp", c->path);
    const int fd = mkostemps(temporary, 4, O_CLOEXEC);
    if (fd < 0) {
        free(temporary);
        free(data);
        return -1;
    }
    bool written = write_whole(fd, data, length);
    written = close(fd) == 0 && written;
    free(data);
    if (written && rename(temporary, c->path) == 0) {
        free(temporary);
        c->on_disk = now;
        return 1;
    }
    unlink(temporary);
    free(temporary);
    return -1;
}
