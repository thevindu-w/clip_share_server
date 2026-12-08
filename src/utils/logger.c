/*
 * utils/logger.c - logging utilities
 * Copyright (C) 2026 H. Thevindu J. Wijesekera
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program. If not, see <https://www.gnu.org/licenses/>.
 */

#include <globals.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <utils/logger.h>
#include <utils/utils.h>
#if defined(__linux__) || defined(__APPLE__)
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#elif defined(_WIN32)
#include <synchapi.h>
#include <windows.h>
#endif

#ifdef _WIN32
static SRWLOCK srwLock = SRWLOCK_INIT;
#endif

static inline void _write_log(FILE *f, const char *text) {
    char delimiter[] = "0000000000000000";
    for (int i = 0; i <= 5 && strstr(text, delimiter); i++) {
        if (i == 5) {
            return;
        }
#if RAND_MAX > 0xFFFFU
        snprintf(delimiter, sizeof(delimiter), "%08llX%08llX", ((unsigned)rand()) & 0xFFFFFFFFULL,
                 ((unsigned)rand()) & 0xFFFFFFFFULL);
#else
        snprintf(delimiter, sizeof(delimiter), "%04lX%04lX%04lX%04lX", ((unsigned)rand()) & 0xFFFFUL,
                 ((unsigned)rand()) & 0xFFFFUL, ((unsigned)rand()) & 0xFFFFUL, ((unsigned)rand()) & 0xFFFFUL);
#endif
    }
    fprintf(f, "BEGIN_ITEM:%s\n", delimiter);
    fputs(text, f);
    fprintf(f, "\nEND_ITEM:%s\n", delimiter);
}

static inline int _rename_large_file(void) {
    FILE *f = fopen(configuration.text_history_file, "a+");
    if (!f) {
        return EXIT_FAILURE;
    }
    int64_t sz = get_file_size(f);
    fclose(f);
    if (sz < 0) {
        return EXIT_FAILURE;
    }
    if (sz < 2000000L) {
        return EXIT_SUCCESS;
    }
    char path[2048];
    if (snprintf_check(path, sizeof(path), "%s.1", configuration.text_history_file)) {
        return EXIT_FAILURE;
    }
    if (rename_file(configuration.text_history_file, path)) {
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}

void log_text(const char *text) {
    if (!text || !configuration.text_history_file) {
        return;
    }

#if defined(__linux__) || defined(__APPLE__)
    int fd = open("/tmp/clipshare.log.lock", O_CREAT | O_RDONLY | O_NOFOLLOW, 0666);
    if (fd == -1 || flock(fd, LOCK_EX)) {
        close(fd);
        error("Failed to aquire log file lock");
        return;
    }
#elif defined(_WIN32)
    AcquireSRWLockExclusive(&srwLock);
#endif

    if (_rename_large_file() != EXIT_SUCCESS) {
        error("Failed to check log file size");
        return;
    }

    FILE *f = fopen(configuration.text_history_file, "a");
    if (!f) {
        error("Openning log file failed");
        return;
    }
    _write_log(f, text);
    fclose(f);

#if defined(__linux__) || defined(__APPLE__)
    flock(fd, LOCK_UN);
    close(fd);
#elif defined(_WIN32)
    ReleaseSRWLockExclusive(&srwLock);
#endif
}
