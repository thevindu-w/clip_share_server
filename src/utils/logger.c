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
#if defined(__linux__) || defined(__APPLE__)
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

void log_text(const char *text) {
    if (!text || !configuration.text_history_file) {
        return;
    }

    FILE *f = fopen(configuration.text_history_file, "a");
    if (!f) {
#ifdef DEBUG_MODE
        fprintf(stderr, "Openning log file failed\n");
#endif
        return;
    }
#if defined(__linux__) || defined(__APPLE__)
    if (flock(fileno(f), LOCK_EX)) {
        fclose(f);
        return;
    }
#elif defined(_WIN32)
    AcquireSRWLockExclusive(&srwLock);
#endif

    _write_log(f, text);

#if defined(__linux__) || defined(__APPLE__)
    flock(fileno(f), LOCK_UN);
#elif defined(_WIN32)
    ReleaseSRWLockExclusive(&srwLock);
#endif
    fclose(f);
}
