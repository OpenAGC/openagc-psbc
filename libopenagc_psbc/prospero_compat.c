/* SPDX-License-Identifier: MIT */
#include "util/memstream.h"

#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct OpenAgcMemstream {
    FILE *file;
    char **buffer_out;
    size_t *size_out;
    struct OpenAgcMemstream *next;
} OpenAgcMemstream;

static pthread_mutex_t memstream_mutex = PTHREAD_MUTEX_INITIALIZER;
static OpenAgcMemstream *memstreams;

static OpenAgcMemstream *find_memstream(FILE *file)
{
    OpenAgcMemstream *entry;
    for (entry = memstreams; entry; entry = entry->next) {
        if (entry->file == file)
            return entry;
    }
    return NULL;
}

static int snapshot_memstream(OpenAgcMemstream *entry)
{
    long position;
    long size;
    char *buffer;
    if (fflush(entry->file) != 0)
        return -1;
    position = ftell(entry->file);
    if (position < 0 || fseek(entry->file, 0, SEEK_END) != 0)
        return -1;
    size = ftell(entry->file);
    if (size < 0 || fseek(entry->file, 0, SEEK_SET) != 0)
        return -1;
    buffer = realloc(*entry->buffer_out, (size_t)size + 1u);
    if (!buffer)
        return -1;
    *entry->buffer_out = buffer;
    if (size != 0 && fread(buffer, 1u, (size_t)size, entry->file) !=
            (size_t)size)
        return -1;
    buffer[size] = '\0';
    *entry->size_out = (size_t)size;
    return fseek(entry->file, position, SEEK_SET);
}

bool u_memstream_open(struct u_memstream *mem, char **buffer, size_t *size)
{
    if (!mem || !buffer || !size)
        return false;
    FILE *file = tmpfile();
    if (!file)
        return false;
    OpenAgcMemstream *entry = calloc(1u, sizeof(*entry));
    if (!entry) {
        fclose(file);
        return false;
    }
    *buffer = NULL;
    *size = 0u;
    entry->file = file;
    entry->buffer_out = buffer;
    entry->size_out = size;
    pthread_mutex_lock(&memstream_mutex);
    entry->next = memstreams;
    memstreams = entry;
    pthread_mutex_unlock(&memstream_mutex);
    mem->f = file;
    return true;
}

int u_memstream_flush(struct u_memstream *mem)
{
    int result = -1;
    if (!mem || !mem->f)
        return -1;
    pthread_mutex_lock(&memstream_mutex);
    OpenAgcMemstream *entry = find_memstream(mem->f);
    if (entry)
        result = snapshot_memstream(entry);
    pthread_mutex_unlock(&memstream_mutex);
    return result;
}

void u_memstream_close(struct u_memstream *mem)
{
    if (!mem || !mem->f)
        return;
    pthread_mutex_lock(&memstream_mutex);
    OpenAgcMemstream **link = &memstreams;
    while (*link && (*link)->file != mem->f)
        link = &(*link)->next;
    OpenAgcMemstream *entry = *link;
    if (entry) {
        (void)snapshot_memstream(entry);
        *link = entry->next;
    }
    pthread_mutex_unlock(&memstream_mutex);
    fclose(mem->f);
    free(entry);
    mem->f = NULL;
}
