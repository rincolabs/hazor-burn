/*
  eeprom.c - replacement for the avr library of the same name to provide
  replacement functionality - write to "EEPROM.dat" in working directory

  Part of Grbl Simulator

  Copyright (c) 2012 Jens Geisler
  Copyright (c) 2014 Adam Shelly

  2020 - modified for grblHAL by Terje Io

  Grbl is free software: you can redistribute it and/or modify
  it under the terms of the GNU General Public License as published by
  the Free Software Foundation, either version 3 of the License, or
  (at your option) any later version.

  Grbl is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
  GNU General Public License for more details.

  You should have received a copy of the GNU General Public License
  along with Grbl.  If not, see <http://www.gnu.org/licenses/>.
*/

#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdbool.h>

#include "simulator.h"

#define MAX_EEPROM_SIZE 4096   // 4KB EEPROM

static char eeprom_file[512]; // an app-data path, not a working-directory name

void set_eeprom_name (char *name)
{
    snprintf(eeprom_file, sizeof(eeprom_file), "%s", name);
}

static FILE *eeprom_create_empty_file (void)
{
    int i;
    FILE* fp = fopen(eeprom_file, "w+b");

    if (fp) {
        for(i = 0; i < MAX_EEPROM_SIZE; i++)
            fputc(0xFF, fp);

        fseek(fp, 0, SEEK_SET);
    }

    return fp;
}

static FILE* EEPROM_FP = NULL;
static int eeprom_unavailable = 0;

static FILE *eeprom_fp (void)
{
    // The latch covers a path that cannot be opened at all, so a job does not
    // retry fopen() once per settings byte. A close is not a failure.
    if (!EEPROM_FP && !eeprom_unavailable) {
        if (!(EEPROM_FP = fopen(eeprom_file, "r+b")))
            EEPROM_FP = eeprom_create_empty_file();
        if (!EEPROM_FP)
            eeprom_unavailable = 1;
    }

    return EEPROM_FP;
}

void eeprom_close (void)
{
    // NOTE: may run from the exit handler while the grbl thread never got as
    // far as opening the file - do not open (or close) it on its behalf here.
    if (EEPROM_FP) {
        fclose(EEPROM_FP);
        EEPROM_FP = NULL;
    }
    // The firmware restarts inside one Hazor process: the next boot has to be
    // able to reopen this, and nvs_buffer_init() reads it before anything else.
    eeprom_unavailable = 0;
}

uint8_t eeprom_get_char(uint32_t addr )
{
    FILE* fp = eeprom_fp();

    if (!fp || fseek(fp, addr, SEEK_SET))
        return 0; //no such address

    return fgetc(fp);
}

void eeprom_put_char(uint32_t addr, uint8_t new_value )
{
    FILE* fp = eeprom_fp();

    if (!fp || fseek(fp, addr, SEEK_SET))
        return; //no such address

    fputc(new_value, fp);
    fflush(fp);
}

// end of file
